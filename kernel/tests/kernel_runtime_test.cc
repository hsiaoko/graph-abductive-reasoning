// KernelRuntime 的端到端行为测试。
//
// 这是第一个把 Graph / 枚举 / CertificateStore / Ledger / K2 串起来跑的测试。
// 重点覆盖 K2 的六条检查，因为它们是防「不推理直接猜答案」的唯一防线，
// 而且每条都能被一个看起来正常的 Solution 单独绕过。
#include <cstdio>
#include <string>
#include <vector>

#include "rsi/kernel/certificate.h"
#include "rsi/kernel/graph.h"
#include "rsi/kernel/kernel_runtime.h"
#include "rsi/kernel/ledger.h"

namespace {

namespace k = rsi::kernel;

int g_failures = 0;

void Expect(bool ok, const char* what) {
  if (ok) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s\n", what);
    ++g_failures;
  }
}

k::SymbolTable g_sym;
k::SymbolId S(const char* n) { return g_sym.Intern(n); }

// 确定性的假 guidance 通道，避免测试打网络。
class FakeGuidance final : public k::GuidanceChannel {
 public:
  k::GuidanceResponse Send(const k::GuidanceRequest& request) override {
    ++calls;
    k::GuidanceResponse r;
    if (fail_next) {
      r.ok = false;
      r.error = "injected failure";
      return r;
    }
    r.ok = true;
    if (request.kind ==
        k::GuidanceRequest::Kind::kProposeTemplate) {
      k::Rule rule;
      // 故意声称 kTrusted：Kernel 必须把它降级成 kProposed。
      rule.reading = k::Reading::kTrusted;
      rule.template_id = "from_llm";
      r.proposed_rules.push_back(rule);
    }
    return r;
  }
  int calls = 0;
  bool fail_next = false;
};

struct World {
  k::Graph graph;
  // 掩码集，默认空。叶前提改用 EdgeFactId 生成，且必须是图中真实存在的边。
  std::vector<std::string> masked;
  std::string ef_stake_01, ef_disc_12;
  std::vector<k::VertexId> controls = {5};
  k::SymbolId person, org, fin, stake, discloses, amount;

  World() {
    person = S("PERSON");
    org = S("ORG");
    fin = S("FIN_METRIC");
    stake = S("has_stake_in");
    discloses = S("discloses");
    amount = S("amount");
    graph.AddVertex(person);  // 0
    graph.AddVertex(org);     // 1
    graph.AddVertex(fin);     // 2
    graph.AddVertex(person);  // 3
    graph.AddVertex(org);     // 4
    graph.AddVertex(fin);     // 5
    graph.AddEdge(0, 1, stake);
    graph.AddEdge(1, 2, discloses);
    graph.AddEdge(1, 5, discloses);
    graph.AddEdge(3, 1, stake);
    graph.DeclareAttribute(amount, k::AttributeKind::kNumeric);
    graph.SetAttribute(2, amount, 100.0);
    std::string err;
    Expect(graph.Finalize(&err), "World 图 Finalize 成功");
    graph.set_graph_version(S("v0"));
    ef_stake_01 = k::EdgeFactId(0, stake, 1);
    ef_disc_12 = k::EdgeFactId(1, discloses, 2);
  }

  k::Budget MakeBudget() const {
    k::Budget b;
    for (std::size_t i = 0; i < k::kCostComponentCount; ++i) {
      b.limit[i] = 1000.0;
    }
    b.min_charge_epsilon = 1.0;
    b.finalization_reserve_ratio = 0.1;
    return b;
  }
};

// 两跳链模式：x0 --stake--> x1 --discloses--> x2，根 x0。
k::Motif ChainMotif(const World& w) {
  k::Motif m;
  m.rule.pattern.query_vars = {S("x0"), S("x1"), S("x2")};
  m.rule.pattern.var_types = {w.person, w.org, w.fin};
  m.rule.pattern.root_var = 0;
  m.rule.reading = k::Reading::kProposed;
  m.rule.template_id = "chain";
  k::Atom a1;
  a1.body = k::EdgePredicate{0, 1, w.stake};
  k::Atom a2;
  a2.body = k::EdgePredicate{1, 2, w.discloses};
  m.rule.pattern.antecedent = {a1, a2};
  m.theta.entries.emplace_back(0, 0);  // 根绑定到顶点 0
  m.goal_condition = S("discloses");
  return m;
}

}  // namespace

int main() {
  std::printf("KernelRuntime\n");
  World w;
  k::CertificateStore store(w.graph, w.masked, w.graph.graph_version());
  k::Ledger ledger(w.MakeBudget());
  FakeGuidance guidance;

  k::KernelRuntime::Deps deps;
  deps.graph = &w.graph;
  deps.symbols = &g_sym;
  deps.certificates = &store;
  deps.ledger = &ledger;
  deps.visible_controls = w.controls;
  deps.guidance = &guidance;
  deps.trusted_rules_empty = true;
  k::KernelRuntime rt(deps);

  // --- SchemaView --------------------------------------------------------
  {
    const k::SchemaView& schema = rt.schema();
    Expect(schema.vertex_count() == 6, "vertex_count 来自 Graph");
    Expect(schema.edge_count() == 4, "edge_count 来自 Graph");
    Expect(!schema.vertex_types().empty(), "vertex_types 非空");
    Expect(schema.vertex_types().size() == 3, "三种顶点标签（去重后）");
    Expect(schema.edge_types().size() == 2, "两种边标签（去重后）");
    Expect(schema.ml_inventory().empty(),
           "本版无 ML 注册表，inventory 为空而不是造假条目");
    Expect(schema.symbol_name(w.person) == "PERSON", "symbol_name 往返");
  }

  // --- Ground ------------------------------------------------------------
  const k::Motif motif = ChainMotif(w);
  std::string first_app_id;
  {
    const auto grounded = rt.Ground(motif);
    Expect(grounded.ok, "rooted motif 可 Ground");
    Expect(grounded.applications.size() == 2,
           "根绑定到 0 时有 2 个应用（x2 ∈ {2,5}）");
    Expect(grounded.matching_exhaustive, "小图上匹配穷尽");
    Expect(grounded.applications[0].state == k::ApplicationState::kLocallyChecked,
           "边原子全成立 → locally checked");
    Expect(!grounded.applications[0].application_id.empty(), "应用有 id");
    first_app_id = grounded.applications[0].application_id;
  }
  {
    k::Motif unrooted = ChainMotif(w);
    unrooted.theta.entries.clear();  // 根未绑定
    const auto r = rt.Ground(unrooted);
    Expect(!r.ok && !r.reason.empty(),
           "根未绑定的 motif 被拒并给出原因（Ground 需要 rooted motif）");
  }
  {
    k::Motif with_ml = ChainMotif(w);
    k::Atom ml;
    ml.body = k::MlPredicate{0, 1, S("sim"), S("v1")};
    with_ml.rule.pattern.antecedent.push_back(ml);
    const auto r = rt.Ground(with_ml);
    Expect(!r.ok, "含 ML 谓词的 motif 被拒（本版无注册表），不是静默当成 false");
  }
  Expect(rt.state().ground_calls() == 3, "ground_calls 由 Kernel 计数");

  // --- 有界 Ground（§15.22）：cap 让枚举提前停、单次扣费有界 ----------------
  //
  // 用独立的干净 runtime，避免污染上面 rt 的 ground_calls 计数。这条能力是
  // 多跳延伸不爆预算的前提：Solver 把 cap 压到 ≤ 剩余 kGraphOp 预算，枚举到
  // 上限即 Abort，graph_op 扣费就不会烧穿预算（无界 Ground 在高度数顶点上
  // 一次能枚举 ~100000、把整案预算一次烧光，见 §15.21/§15.22）。
  {
    k::Ledger lg_full(w.MakeBudget());
    k::CertificateStore st_full(w.graph, w.masked, w.graph.graph_version());
    auto d_full = deps;
    d_full.ledger = &lg_full;
    d_full.certificates = &st_full;
    k::KernelRuntime rt_full(d_full);

    const auto gfull = rt_full.Ground(motif);   // 无界
    Expect(gfull.ok && gfull.matching_exhaustive &&
               gfull.applications.size() == 2,
           "前提：无界 Ground 穷尽、2 应用");
    const double full_exp = rt_full.max_single_ground_graph_op();
    Expect(full_exp >= 2.0,
           "完整枚举的 expansions ≥ 2（夹具足够大到能测截断）");

    const auto g0 = rt_full.Ground(motif, /*max_expansions=*/0);
    Expect(g0.ok && g0.matching_exhaustive && g0.applications.size() == 2,
           "Ground(motif, 0) 等价无界（cap=0 = 用 Kernel 默认上限）");

    // cap=1 < 完整枚举所需 → 提前停、不穷尽、单次扣费 ≤ cap。
    k::Ledger lg_cap(w.MakeBudget());
    k::CertificateStore st_cap(w.graph, w.masked, w.graph.graph_version());
    auto d_cap = deps;
    d_cap.ledger = &lg_cap;
    d_cap.certificates = &st_cap;
    k::KernelRuntime rt_cap(d_cap);
    const auto gc = rt_cap.Ground(motif, /*max_expansions=*/1);
    Expect(gc.ok, "有界 Ground 仍 ok（截断不是错误，是部分结果）");
    Expect(!gc.matching_exhaustive,
           "cap=1 < 完整枚举 → matching_exhaustive=false（Solver 须知道不完整）");
    Expect(rt_cap.max_single_ground_graph_op() <= 1.0,
           "有界 Ground 单次枚举 ≤ cap=1（扣费有界 → 不会烧穿预算）");
    Expect(gc.applications.size() <= gfull.applications.size(),
           "有界结果的应用数不超过无界版");
  }

  // --- Certify -----------------------------------------------------------
  k::CertificateRef cert;
  {
    k::CertifyRequest req;
    req.application_id = first_app_id;
    req.motif = motif;
    const auto grounded = rt.Ground(motif);
    req.grounding = grounded.applications[0].binding;
    req.target_anchor = 0;
    req.leaf_premises = {w.ef_stake_01, w.ef_disc_12};
    const auto r = rt.Certify(req);
    Expect(r.ok && r.state == k::ApplicationState::kCertified,
           "叶前提齐备 → certified");
    cert = r.certificate;
  }
  {
    k::CertifyRequest req;
    req.application_id = "凭空造的id";
    req.motif = motif;
    req.target_anchor = 0;
    const auto r = rt.Certify(req);
    Expect(!r.ok, "未经 Ground 登记的 application_id 被拒");
  }

  // --- Assemble ----------------------------------------------------------
  k::Chain chain;
  {
    chain.target_anchor = 0;
    chain.steps = {cert};
    chain.retained_motifs = {motif};
    const auto r = rt.Assemble(chain);
    Expect(r.ok && r.state == k::ApplicationState::kCertified, "合法链组装通过");

    k::Chain bad = chain;
    bad.target_anchor = 3;
    const auto r2 = rt.Assemble(bad);
    Expect(!r2.ok && !r2.reason.empty(), "target_anchor 不一致的链被拒");
  }

  // --- Finalize：K2 六条 -------------------------------------------------
  {
    // 合规答案：text 恰好等于唯一一条 claim 的文本
    k::Solution sol;
    sol.certified_chains = {chain};
    sol.answer.text = "robbins has stake in csco which discloses apjc revenue";
    k::Answer::Claim claim;
    claim.claim_text = sol.answer.text;
    claim.text_begin = 0;
    claim.text_end = sol.answer.text.size();
    claim.certificate = cert;
    claim.reading = k::Reading::kProposed;
    sol.answer.claims = {claim};
    const auto r = rt.Finalize(sol);
    Expect(r.contract_satisfied, "合规答案通过 K2 全部六条");
    Expect(r.text_coverage == 1.0, "文本覆盖率 1.0");
    Expect(r.violations.empty(), "无违规项");
  }
  {
    // 洞 1：零 claim + 自由文本
    k::Solution sol;
    sol.certified_chains = {chain};
    sol.answer.text = "this revenue surge was caused by executive stewardship";
    const auto r = rt.Finalize(sol);
    Expect(!r.contract_satisfied, "零 claim 的自由文本被 K2 挡住");
    Expect(!r.claims_cover_text && r.text_coverage == 0.0,
           "覆盖率 0 被如实报告");
  }
  {
    // 洞 2：claim 有证书但 text 里另有未登记内容
    k::Solution sol;
    sol.certified_chains = {chain};
    sol.answer.text = "abcdUNBACKED";
    k::Answer::Claim claim;
    claim.claim_text = "abcd";
    claim.text_begin = 0;
    claim.text_end = 4;
    claim.certificate = cert;
    claim.reading = k::Reading::kProposed;
    sol.answer.claims = {claim};
    const auto r = rt.Finalize(sol);
    Expect(!r.contract_satisfied && !r.claims_cover_text,
           "text 里夹带未登记内容被挡住");
  }
  {
    // 洞 3：Σ_tr 为空却声称 kTrusted 读法
    k::Solution sol;
    sol.certified_chains = {chain};
    sol.answer.text = "abcd";
    k::Answer::Claim claim;
    claim.claim_text = "abcd";
    claim.text_begin = 0;
    claim.text_end = 4;
    claim.certificate = cert;
    claim.reading = k::Reading::kTrusted;  // 升级读法
    sol.answer.claims = {claim};
    const auto r = rt.Finalize(sol);
    Expect(!r.contract_satisfied && !r.readings_preserved,
           "Σ_tr 为空时声称 kTrusted 读法被挡住");
  }
  {
    // 洞 4：有 certified rival 却声称机制唯一
    k::Solution sol;
    sol.certified_chains = {chain};
    sol.answer.text = "abcd";
    k::Answer::Claim claim;
    claim.claim_text = "abcd";
    claim.text_begin = 0;
    claim.text_end = 4;
    claim.certificate = cert;
    claim.reading = k::Reading::kProposed;
    sol.answer.claims = {claim};
    sol.answer.claims_unique_mechanism = true;
    k::AdjudicationEntry rival;
    rival.kind = k::ObjectionKind::kRival;
    rival.state = k::ApplicationState::kCertified;
    sol.adjudication = {rival};
    const auto r = rt.Finalize(sol);
    Expect(!r.contract_satisfied && !r.rival_uniqueness_respected,
           "有 certified rival 却声称唯一被挡住");
  }
  {
    // 洞 5：有 unresolved 却声称完全认证
    k::Solution sol;
    sol.certified_chains = {chain};
    sol.answer.text = "abcd";
    k::Answer::Claim claim;
    claim.claim_text = "abcd";
    claim.text_begin = 0;
    claim.text_end = 4;
    claim.certificate = cert;
    claim.reading = k::Reading::kProposed;
    sol.answer.claims = {claim};
    sol.answer.claims_full_certification = true;
    k::AdjudicationEntry pending;
    pending.kind = k::ObjectionKind::kPremise;
    pending.state = k::ApplicationState::kUnresolved;
    sol.adjudication = {pending};
    const auto r = rt.Finalize(sol);
    Expect(!r.contract_satisfied && !r.unresolved_acknowledged,
           "有 unresolved 却声称完全认证被挡住");
  }
  {
    // 洞 6：引用不存在的证书
    k::Solution sol;
    sol.answer.text = "abcd";
    k::Answer::Claim claim;
    claim.claim_text = "abcd";
    claim.text_begin = 0;
    claim.text_end = 4;
    claim.certificate = k::CertificateRef{987654};
    claim.reading = k::Reading::kProposed;
    sol.answer.claims = {claim};
    const auto r = rt.Finalize(sol);
    Expect(!r.contract_satisfied && !r.claims_backed_by_certificates,
           "断言引用不存在的证书被挡住");
  }

  // --- Check -------------------------------------------------------------
  {
    k::Objection obj;
    obj.kind = k::ObjectionKind::kPremise;
    // 断言「3--stake-->1 存在」，图里确实存在 → objection 成立
    k::Atom a;
    a.body = k::EdgePredicate{0, 1, w.stake};
    obj.assertion = {a};
    obj.binding.entries = {{0, 3}, {1, 1}};
    const auto r = rt.Check(obj);
    Expect(r.ok && r.witness.verdict == k::WitnessVerdict::kValidated,
           "断言全部成立 → objection validated");
    Expect(r.decision == k::Decision::kReject, "validated → Reject");

    k::Objection obj2 = obj;
    obj2.binding.entries = {{0, 4}, {1, 1}};  // 4--stake-->1 不存在
    const auto r2 = rt.Check(obj2);
    Expect(r2.ok && r2.witness.verdict == k::WitnessVerdict::kRefuted,
           "断言不成立 → objection refuted，候选完好");
    Expect(r2.decision == k::Decision::kAccept, "refuted → Accept");

    k::Objection obj3;
    obj3.kind = k::ObjectionKind::kControl;
    const auto r3 = rt.Check(obj3);
    Expect(r3.ok && r3.witness.verdict == k::WitnessVerdict::kUnavailable,
           "kControl 尚未实现 → kUnavailable，不是 kRefuted");
    Expect(r3.decision == k::Decision::kPending,
           "未实现的 objection 给 Pending，不让候选白拿一次成功防御");
  }

  // --- RequestGuidance ---------------------------------------------------
  {
    k::GuidanceRequest req;
    req.kind = k::GuidanceRequest::Kind::kProposeTemplate;
    const auto r = rt.RequestGuidance(req);
    Expect(r.ok && !r.used_fallback, "有通道时不走 fallback");
    Expect(guidance.calls == 1, "通道被调用一次");
    Expect(r.proposed_rules.size() == 1 &&
               r.proposed_rules[0].reading == k::Reading::kProposed,
           "LLM 声称的 kTrusted 被 Kernel 强制降级为 kProposed");
    Expect(r.proposed_rules[0].source == "llm", "来源被标记为 llm");
    Expect(ledger.spent(k::CostComponent::kModelCall) == 1.0,
           "model call 被计入预算 B");

    guidance.fail_next = true;
    const auto r2 = rt.RequestGuidance(req);
    Expect(r2.used_fallback, "通道失败时退化到 canonical fallback，不抛错");
    Expect(rt.state().guidance_fallbacks() == 1, "fallback 由 Kernel 计数");
    Expect(rt.state().guidance_rejected() == 1, "rejected 由 Kernel 计数");
    guidance.fail_next = false;
  }
  {
    // 无通道时全部走 fallback
    k::KernelRuntime::Deps no_guidance = deps;
    no_guidance.guidance = nullptr;
    k::KernelRuntime rt2(no_guidance);
    k::GuidanceRequest req;
    const auto r = rt2.RequestGuidance(req);
    Expect(r.ok && r.used_fallback, "无通道 → canonical fallback，系统仍能跑");
  }

  // --- Invalidate 计费 ---------------------------------------------------
  {
    const double before = ledger.spent(k::CostComponent::kInvalidation);
    rt.Invalidate(w.ef_stake_01);
    const double after = ledger.spent(k::CostComponent::kInvalidation);
    Expect(after > before, "失效传播被计费（否则成本可以藏在这个动作里）");
    Expect(rt.last_invalidated() > 0, "last_invalidated 报告撤销数");
    Expect(rt.state().invalidated_count() > 0, "StateView 反映撤销数");
  }

  // --- 撤销后 K2 的重放检查必须失败 -------------------------------------
  {
    k::Solution sol;
    sol.certified_chains = {chain};
    sol.answer.text = "abcd";
    k::Answer::Claim claim;
    claim.claim_text = "abcd";
    claim.text_begin = 0;
    claim.text_end = 4;
    claim.certificate = cert;
    claim.reading = k::Reading::kProposed;
    sol.answer.claims = {claim};
    const auto r = rt.Finalize(sol);
    Expect(!r.contract_satisfied,
           "证书被撤销后，引用它的答案不再通过 K2");
    Expect(!r.claims_backed_by_certificates, "撤销使 claim 失去证书支撑");
  }

  // --- 计费接线 ----------------------------------------------------------
  {
    // 每个操作前后取账本差值，验证计费确实发生且落在正确的分量上。
    World w2;
    k::CertificateStore store2(w2.graph, w2.masked, w2.graph.graph_version());
    k::Budget b = w2.MakeBudget();
    for (std::size_t i = 0; i < k::kCostComponentCount; ++i) b.limit[i] = 1e9;
    k::Ledger big(b);
    k::KernelRuntime::Deps d2 = deps;
    d2.graph = &w2.graph;
    d2.certificates = &store2;
    d2.ledger = &big;
    d2.guidance = nullptr;
    k::KernelRuntime rt2(d2);

    const k::Motif m = ChainMotif(w2);
    const double g0 = big.spent(k::CostComponent::kGraphOp);
    const double p0 = big.spent(k::CostComponent::kPredicateEval);
    const auto grounded = rt2.Ground(m);
    Expect(grounded.ok, "计费测试的前提：Ground 成功");
    Expect(big.spent(k::CostComponent::kGraphOp) > g0,
           "Ground 对 kGraphOp 计费（此前完全免费，是最贵的操作）");

    // Check 的边原子计入 kGraphOp
    k::Objection obj;
    obj.kind = k::ObjectionKind::kPremise;
    k::Atom ea;
    ea.body = k::EdgePredicate{0, 1, w2.stake};
    obj.assertion = {ea};
    obj.binding.entries = {{0, 0}, {1, 1}};
    const double g1 = big.spent(k::CostComponent::kGraphOp);
    const double p1 = big.spent(k::CostComponent::kPredicateEval);
    (void)rt2.Check(obj);
    Expect(big.spent(k::CostComponent::kGraphOp) > g1,
           "Check 的边原子计入 kGraphOp");
    Expect(big.spent(k::CostComponent::kPredicateEval) == p1,
           "边原子不计入 kPredicateEval（分量归因不混）");

    // Check 的属性原子计入 kPredicateEval 而不是 kGraphOp
    k::Objection obj2;
    obj2.kind = k::ObjectionKind::kPremise;
    k::Atom aa;
    aa.body = k::AttributeCompare{1, w2.amount, k::CompareOp::kGt, "50"};
    obj2.assertion = {aa};
    obj2.binding.entries = {{1, 2}};
    const double g2 = big.spent(k::CostComponent::kGraphOp);
    const double p2 = big.spent(k::CostComponent::kPredicateEval);
    (void)rt2.Check(obj2);
    Expect(big.spent(k::CostComponent::kPredicateEval) > p2,
           "Check 的属性原子计入 kPredicateEval");
    Expect(big.spent(k::CostComponent::kGraphOp) == g2,
           "属性原子不计入 kGraphOp");

    // Certify 计入 kPredicateEval
    k::CertifyRequest req;
    req.application_id = grounded.applications[0].application_id;
    req.motif = m;
    req.grounding = grounded.applications[0].binding;
    req.target_anchor = 0;
    req.leaf_premises = {w.ef_stake_01, w.ef_disc_12};
    const double p3 = big.spent(k::CostComponent::kPredicateEval);
    const auto certified = rt2.Certify(req);
    Expect(certified.ok, "计费测试的前提：Certify 成功");
    Expect(big.spent(k::CostComponent::kPredicateEval) > p3,
           "Certify 对谓词求值计费");

    // Assemble 按闭包节点数计入 kCertificate
    k::Chain ch;
    ch.target_anchor = 0;
    ch.steps = {certified.certificate};
    ch.retained_motifs = {m};
    const double c0 = big.spent(k::CostComponent::kCertificate);
    const auto assembled = rt2.Assemble(ch);
    Expect(assembled.ok, "计费测试的前提：Assemble 成功");
    Expect(big.spent(k::CostComponent::kCertificate) > c0,
           "Assemble 按闭包节点数对 kCertificate 计费");

    // Finalize 从**预留**扣，不动搜索预算
    const double search_before = big.spent(k::CostComponent::kCertificate);
    const double reserve_before =
        big.reserved_remaining(k::CostComponent::kCertificate);
    k::Solution sol;
    sol.certified_chains = {ch};
    sol.answer.text = "abcd";
    k::Answer::Claim claim;
    claim.claim_text = "abcd";
    claim.text_begin = 0;
    claim.text_end = 4;
    claim.certificate = certified.certificate;
    claim.reading = k::Reading::kProposed;
    sol.answer.claims = {claim};
    (void)rt2.Finalize(sol);
    Expect(big.reserved_remaining(k::CostComponent::kCertificate) <
               reserve_before,
           "Finalize 从预留 B_s 扣费");
    Expect(big.spent(k::CostComponent::kCertificate) == search_before,
           "Finalize 不动搜索预算（否则定稿会与搜索抢额度）");
    (void)p0;
  }

  // --- 终止性：预算耗尽后昂贵操作失败，Finalize 仍可用 -------------------
  {
    // 这是论文终止性论证的可执行形式。
    // 只记账不拦截的话「看门狗会中断 Solver」只是一句说法：
    // Solver 可以继续调用 Kernel，Kernel 继续干活并把费用记在已为 0 的账上。
    World w3;
    k::CertificateStore store3(w3.graph, w3.masked, w3.graph.graph_version());
    k::Budget tiny = w3.MakeBudget();
    // 只把 kGraphOp 卡小，其余分量给足。
    //
    // 若把所有分量都卡到 limit=10（预留仅 1.0），而 ε=1.0，那么 Finalize
    // 对 kCertificate 收一次就把该分量的预留耗尽，
    // finalization_exhausted() 按「任一分量耗尽」判定就返回真。
    // 那不是 bug，是预算给得太小；测终止性只需要搜索预算耗尽，
    // 不需要把预留也一起饿死。
    for (std::size_t i = 0; i < k::kCostComponentCount; ++i) {
      tiny.limit[i] = 100000.0;
    }
    tiny.limit[static_cast<std::size_t>(k::CostComponent::kGraphOp)] = 10.0;
    tiny.min_charge_epsilon = 1.0;
    k::Ledger small(tiny);
    k::KernelRuntime::Deps d3 = deps;
    d3.graph = &w3.graph;
    d3.certificates = &store3;
    d3.ledger = &small;
    d3.guidance = nullptr;
    k::KernelRuntime rt3(d3);

    const k::Motif m = ChainMotif(w3);
    // 反复 Ground 直到预算耗尽。ε > 0 保证有限步内必然耗尽。
    int rounds = 0;
    while (rounds < 1000) {
      const auto r = rt3.Ground(m);
      if (!r.ok) break;
      ++rounds;
    }
    Expect(rounds < 1000, "有限轮内 Ground 开始失败（预算拦截生效）");
    Expect(small.search_budget_exhausted(), "搜索预算确已耗尽");

    const auto g = rt3.Ground(m);
    Expect(!g.ok && g.reason.find("预算") != std::string::npos,
           "耗尽后 Ground 被拦并说明原因");

    k::Objection obj;
    obj.kind = k::ObjectionKind::kPremise;
    k::Atom ea;
    ea.body = k::EdgePredicate{0, 1, w3.stake};
    obj.assertion = {ea};
    obj.binding.entries = {{0, 0}, {1, 1}};
    const auto ck = rt3.Check(obj);
    Expect(!ck.ok, "耗尽后 Check 被拦");

    k::CertifyRequest req;
    req.application_id = "任意";
    const auto cf = rt3.Certify(req);
    Expect(!cf.ok, "耗尽后 Certify 被拦");

    k::Chain ch;
    ch.target_anchor = 0;
    const auto as = rt3.Assemble(ch);
    Expect(!as.ok, "耗尽后 Assemble 被拦");

    // Finalize 必须仍然可用，否则一个正常跑完搜索的 Solver 交不出答案，
    // 而它会看起来像「K2 失败」，实际是预算被搜索吃光了。
    //
    // 断言要落在 Finalize 的**实际结果**上。这里曾经写过
    // `violations.empty() || contract_satisfied || !contract_satisfied`，
    // 那是 A || !A 的恒真式，永远通过，等于没有断言。
    k::Solution sol;
    sol.answer.text = "";
    const auto fin = rt3.Finalize(sol);
    Expect(!small.finalization_exhausted(), "预留预算仍有余量");
    // 空 text 且零 claim：覆盖率 1.0（无可覆盖内容），
    // 六条检查都应通过，因此 contract_satisfied 必须为真。
    Expect(fin.contract_satisfied,
           "耗尽后 Finalize 仍能执行并给出判定（不被预算拦截）");
    Expect(fin.text_coverage == 1.0, "空 text 的覆盖率为 1.0");
    Expect(fin.violations.empty(), "空答案无违规项");

    // 反向：耗尽后 Finalize 仍能挡住不合规的答案，
    // 说明它不是「预算不足就一律放行」。
    k::Solution bad;
    bad.answer.text = "无证书支撑的自由叙述";
    const auto fin2 = rt3.Finalize(bad);
    Expect(!fin2.contract_satisfied && !fin2.claims_cover_text,
           "耗尽后 Finalize 仍然挡住零 claim 的自由文本");
  }

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
