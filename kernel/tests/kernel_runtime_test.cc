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
  std::vector<std::string> evidence = {"stake(0,1)", "discloses(1,2)"};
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
  k::CertificateStore store(w.graph, w.evidence, w.graph.graph_version());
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

  // --- Certify -----------------------------------------------------------
  k::CertificateRef cert;
  {
    k::CertifyRequest req;
    req.application_id = first_app_id;
    req.motif = motif;
    const auto grounded = rt.Ground(motif);
    req.grounding = grounded.applications[0].binding;
    req.target_anchor = 0;
    req.leaf_premises = {"stake(0,1)", "discloses(1,2)"};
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
    rt.Invalidate("stake(0,1)");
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

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
