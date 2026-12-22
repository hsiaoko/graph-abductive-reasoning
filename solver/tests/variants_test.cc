// G1 变体族的行为测试。
//
// 重点是那些「策略旋钮看起来生效了、其实没生效」的形态。最有代表性的是
// beam_cap：只在 grounding 层面截断的话，Ground 已经把全部匹配枚举完、
// kGraphOp 的钱照付，实测 all / beam4 / beam1 / dedup 四个变体的
// spent_graph_op 逐字相同（都是 98974），beam 宽度这个轴几乎不动成本。
// 于是「窄 beam 省预算、够得到更多 anchor」这个真实权衡根本不存在，
// 而预算不咬住时 entity_coverage 对链数单调不减，G1 会「保证通过」——
// V_b 大只是因为多吐链就多覆盖，不是因为策略空间有坡度。
//
// 因此本文件不只断言链数，还断言 Ground 调用数与账本消耗。
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "rsi/kernel/certificate.h"
#include "rsi/kernel/graph.h"
#include "rsi/kernel/kernel_runtime.h"
#include "rsi/kernel/ledger.h"
#include "rsi/solver/variants.h"

namespace {

namespace k = rsi::kernel;

int g_failures = 0;
int g_checks = 0;

void Expect(bool ok, const char* what) {
  ++g_checks;
  if (ok) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s\n", what);
    ++g_failures;
  }
}

void ExpectEq(std::size_t got, std::size_t want, const char* what) {
  ++g_checks;
  if (got == want) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s（得到 %zu，期望 %zu）\n", what, got, want);
    ++g_failures;
  }
}

k::SymbolTable g_sym;
k::SymbolId S(const char* n) { return g_sym.Intern(n); }

// 0(P) --stake----> 1(O) --discloses--> 2(F)
// 3(P) --stake----> 1(O)
// 4(P) --stake----> 1(O)
// 0(P) --works_for-> 1(O)
// 3(P) --works_for-> 1(O)
//
// 目标事实是 e(1, discloses, 2)，anchor = 2（golden 路径的末节点，
// 与 FinReflectKG 实测形态一致：anchor 是 goal condition 的**宾语**）。
// 于是 stake 有 3 个 grounding、works_for 有 2 个，
// 各变体在这个图上给出可区分的链数：
//   all              5 条（3 + 2）
//   beam4            4 条（3 + 1，第 5 个被截断）
//   beam1            1 条
//   dedup            1 条（5 条链的 head 三元组完全相同）
//   first_template   3 条（只用 stake）
//   no_guidance      0 条
struct World {
  k::Graph graph;
  k::SymbolId person, org, fin, stake, works_for, discloses;
  std::string ef_disc_12;

  World() {
    person = S("PERSON");
    org = S("ORG");
    fin = S("FIN_METRIC");
    stake = S("has_stake_in");
    works_for = S("works_for");
    discloses = S("discloses");
    graph.AddVertex(person);  // 0
    graph.AddVertex(org);     // 1
    graph.AddVertex(fin);     // 2
    graph.AddVertex(person);  // 3
    graph.AddVertex(person);  // 4
    graph.AddEdge(0, 1, stake);
    graph.AddEdge(3, 1, stake);
    graph.AddEdge(4, 1, stake);
    graph.AddEdge(1, 2, discloses);
    graph.AddEdge(0, 1, works_for);
    graph.AddEdge(3, 1, works_for);
    std::string err;
    Expect(graph.Finalize(&err), "World 图 Finalize 成功");
    graph.set_graph_version(S("variants-test"));
    ef_disc_12 = k::EdgeFactId(1, discloses, 2);
  }

  // 一跳规则：goal(x0,x1) ← rel(x2,x0)。类型全通配（kInvalidSymbol），
  // 与 G1 实际用的离线模板一致——给 x2 硬编类型是拿猜测当约束。
  k::Rule OneHop(k::SymbolId rel, const char* tid) const {
    k::Rule r;
    r.template_id = tid;
    r.pattern.query_vars = {S("x0"), S("x1"), S("x2")};
    r.pattern.var_types = {k::kInvalidSymbol, k::kInvalidSymbol,
                           k::kInvalidSymbol};
    r.pattern.root_var = 0;
    k::Atom a;
    a.body = k::EdgePredicate{2, 0, rel};
    r.pattern.antecedent = {a};
    r.head.body = k::EdgePredicate{0, 1, discloses};
    r.reading = k::Reading::kProposed;
    return r;
  }

  std::vector<k::Rule> TwoRules() const {
    return {OneHop(stake, "t_stake"), OneHop(works_for, "t_works_for")};
  }

  k::Budget Budget(double limit) const {
    k::Budget b;
    for (std::size_t i = 0; i < k::kCostComponentCount; ++i) {
      b.limit[i] = limit;
    }
    b.min_charge_epsilon = 1.0;
    b.finalization_reserve_ratio = 0.1;
    return b;
  }

  k::Observation Observation() const {
    k::Observation obs;
    obs.anchors = {2};
    obs.goal_condition = discloses;
    // 目标事实本身。PolicySolver 从它读出 head 的完整绑定，
    // 否则 anchor=2 会被绑到 head 的主语位（x0），
    // 而 x0 实际是顶点 1，类型也对不上，Ground 会产出 0 个应用。
    obs.facts = {ef_disc_12};
    return obs;
  }
};

class StubGuidance final : public k::GuidanceChannel {
 public:
  explicit StubGuidance(std::vector<k::Rule> rules) : rules_(std::move(rules)) {}
  k::GuidanceResponse Send(const k::GuidanceRequest&) override {
    ++calls;
    k::GuidanceResponse r;
    r.ok = true;
    r.proposed_rules = rules_;
    return r;
  }
  std::vector<k::Rule> rules_;
  int calls = 0;
};

// 跑一个变体，返回它的 Solution、Trace 与账本消耗。
struct Outcome {
  k::Solution solution;
  rsi::solver::PolicySolver::Trace trace;
  double graph_op = 0.0;
  double certificate = 0.0;
  bool contract_ok = false;
};

Outcome Run(const World& w, const std::string& variant,
            const std::vector<k::Rule>& rules, double budget_limit,
            int* guidance_calls) {
  StubGuidance guidance(rules);
  k::CertificateStore store(w.graph, /*masked_facts=*/{},
                            w.graph.graph_version());
  k::Ledger ledger(w.Budget(budget_limit));
  k::KernelRuntime::Deps deps;
  deps.graph = &w.graph;
  deps.symbols = &g_sym;
  deps.certificates = &store;
  deps.ledger = &ledger;
  deps.guidance = &guidance;
  deps.trusted_rules_empty = true;
  k::KernelRuntime api(deps);

  auto solver = rsi::solver::CreateVariant(variant);
  Outcome out;
  if (solver == nullptr) return out;
  // PolicySolver 的 trace 要在 Run 之后读，且 solver 的生命周期得覆盖它。
  auto* policy = dynamic_cast<rsi::solver::PolicySolver*>(solver.get());
  out.solution = solver->Run(api, w.Observation());
  if (policy != nullptr) out.trace = policy->trace();
  out.graph_op = ledger.spent(k::CostComponent::kGraphOp);
  out.certificate = ledger.spent(k::CostComponent::kCertificate);
  out.contract_ok = policy != nullptr && policy->trace().finalized_ok;
  if (guidance_calls != nullptr) *guidance_calls = guidance.calls;
  return out;
}

std::size_t Chains(const Outcome& o) { return o.solution.certified_chains.size(); }

}  // namespace

int main() {
  std::printf("SolverVariants\n");
  const World w;
  const std::vector<k::Rule> rules = w.TwoRules();
  // 预算给足，先测「不咬住时各变体的行为差异」；
  // 咬住时的差异在下面单独一组测。
  const double loose = 100000.0;

  // --- 注册表 ------------------------------------------------------------
  {
    const auto names = rsi::solver::VariantNames();
    ExpectEq(names.size(), 7, "G1 变体集有 7 个");
    Expect(rsi::solver::CreateVariant("all") != nullptr, "CreateVariant(\"all\") 命中");
    Expect(rsi::solver::CreateVariant("no_guidance") != nullptr,
           "CreateVariant(\"no_guidance\") 命中");
    // 猜错名字必须失败，不能退回某个默认变体：
    // 否则「跑了 beam1」会静默变成「跑了 all」，报告里看不出区别。
    Expect(rsi::solver::CreateVariant("nope") == nullptr,
           "未知变体名返回 nullptr，不做猜测式 fallback");
    Expect(rsi::solver::CreateVariant("") == nullptr, "空名字返回 nullptr");
    // "v0" 可创建但**不在 G1 变体集里**：它与 "all" 策略相同，
    // 把两个行为一致的变体同时放进 V_b 会凭空稀释变体间方差。
    Expect(rsi::solver::CreateVariant("v0") != nullptr,
           "\"v0\" 仍可创建（driver 向后兼容）");
    bool v0_in_g1 = false;
    for (const std::string& n : names) {
      if (n == "v0") v0_in_g1 = true;
    }
    Expect(!v0_in_g1, "\"v0\" 不在 G1 变体集里（与 all 同策略，会稀释 V_b）");

    // identity 必须能区分变体：provenance 与缓存 key 都按 solver_version 索引，
    // 若两个变体同版本，第 n+1 代会命中第 n 代的 LLM 响应缓存。
    const auto a = rsi::solver::CreateVariant("all");
    const auto b = rsi::solver::CreateVariant("beam1");
    Expect(a->identity().solver_version != b->identity().solver_version,
           "不同变体的 solver_version 不同");
  }

  // --- 各变体在宽松预算下的链数 ------------------------------------------
  {
    int gc = -1;
    const Outcome all = Run(w, "all", rules, loose, &gc);
    ExpectEq(Chains(all), 5, "all：3 个 stake + 2 个 works_for = 5 条链");
    ExpectEq(all.trace.ground_calls, 2, "all：两条模板各 Ground 一次");
    ExpectEq(all.trace.templates_used, 2, "all：用了全部 2 条模板");
    ExpectEq(all.trace.head_bound_from_facts, 2,
             "all：两次 Ground 的 head 绑定都来自 Observation::facts");
    Expect(all.contract_ok, "all：Finalize 通过 K2");
    ExpectEq(static_cast<std::size_t>(gc), 1, "all：guidance 通道被调用一次");

    const Outcome beam4 = Run(w, "beam4", rules, loose, nullptr);
    ExpectEq(Chains(beam4), 4, "beam4：第 5 个 grounding 被截断");
    ExpectEq(beam4.trace.chains_dropped_by_beam, 1,
             "beam4：被 beam 丢掉的链数为 1");
    ExpectEq(beam4.trace.ground_calls, 2,
             "beam4：截断发生在第二条模板**内部**，故两条都 Ground 过");

    const Outcome beam1 = Run(w, "beam1", rules, loose, nullptr);
    ExpectEq(Chains(beam1), 1, "beam1：每个 anchor 只留 1 条链");
    ExpectEq(beam1.trace.chains_dropped_by_beam, 2,
             "beam1：stake 的另 2 个 grounding 被丢");
    // **这条是本文件最重要的断言**：beam 满了要跳出模板循环，
    // 于是第二条模板根本不 Ground。若只在 grounding 层面截断，
    // ground_calls 会是 2、graph_op 与 all 逐字相同，
    // beam 轴就动不了主导成本，预算也就咬不住。
    ExpectEq(beam1.trace.ground_calls, 1,
             "beam1：beam 满后跳出模板循环，第二条模板不再 Ground");
    Expect(beam1.graph_op < all.graph_op,
           "beam1 的 kGraphOp 消耗严格小于 all（beam 真的省了钱）");

    const Outcome dedup = Run(w, "dedup", rules, loose, nullptr);
    ExpectEq(Chains(dedup), 1,
             "dedup：5 条链的 head 三元组相同，去重后只剩 1 条");
    ExpectEq(dedup.trace.chains_dropped_by_dedup, 4, "dedup：丢掉 4 条重复");
    // 去重不省 Ground：它是在拿到 grounding 之后才判重的。
    // 这正是 dedup 与 beam1 的区别——实测两者质量相同（cov 0.639 / f1 0.492）
    // 但成本差 33 倍，差别全在这里。
    ExpectEq(dedup.trace.ground_calls, 2,
             "dedup：仍然 Ground 两条模板（去重发生在 grounding 之后）");
    Expect(dedup.graph_op > beam1.graph_op,
           "dedup 的 kGraphOp 严格大于 beam1（事后过滤 vs 根本不探索）");

    const Outcome first = Run(w, "first_template", rules, loose, nullptr);
    ExpectEq(first.trace.templates_used, 1, "first_template：只用 1 条模板");
    ExpectEq(first.trace.templates_proposed, 2,
             "first_template：通道仍返回 2 条（截断发生在 Solver 侧）");
    ExpectEq(Chains(first), 3, "first_template：stake 的 3 个 grounding");
    ExpectEq(first.trace.ground_calls, 1, "first_template：只 Ground 一次");

    const Outcome first3 = Run(w, "first3_templates", rules, loose, nullptr);
    ExpectEq(first3.trace.templates_used, 2,
             "first3_templates：只有 2 条可用时不因 max=3 而报错");
    ExpectEq(Chains(first3), 5, "first3_templates：等价于 all");
  }

  // --- no_guidance：G3 的负对照 -----------------------------------------
  {
    int gc = -1;
    const Outcome none = Run(w, "no_guidance", rules, loose, &gc);
    // 必须**连请求都不发**：发了再丢掉会照旧扣 kModelCall 预算，
    // 于是负对照的成本非零，与「根本没提议」在账本上不可区分。
    ExpectEq(static_cast<std::size_t>(gc), 0,
             "no_guidance：完全不发 RequestGuidance");
    ExpectEq(none.trace.guidance_calls, 0, "no_guidance：trace 里 guidance 调用为 0");
    ExpectEq(none.trace.templates_proposed, 0, "no_guidance：模板数为 0");
    ExpectEq(Chains(none), 0, "no_guidance：0 条链");
    Expect(none.solution.answer.text.empty(), "no_guidance：答案文本为空");
    // 空答案仍必须走完 Finalize：否则「无模板可用」与「崩在中途」
    // 在输出上不可区分。
    Expect(none.contract_ok, "no_guidance：空答案仍通过 K2（不是崩溃）");
    Expect(none.trace.finalized_ok, "no_guidance：trace 记录已定稿");
  }

  // --- 预算咬住时的行为 --------------------------------------------------
  {
    // limit = 4.0 → 搜索预算 = 4.0 × (1 − 0.1) = 3.6。
    // 本图上 Ground(stake) 花 3.0、Ground(works_for) 花 2.0，
    // 所以 3.6 只够一次 Ground：这个额度对「探索型」变体是咬得住的。
    const double tight = 4.0;
    const Outcome all = Run(w, "all", rules, tight, nullptr);
    const Outcome beam1 = Run(w, "beam1", rules, tight, nullptr);
    const Outcome dedup = Run(w, "dedup", rules, tight, nullptr);

    Expect(Chains(all) < 5, "预算咬住时 all 拿不到全部 5 条链");
    Expect(all.graph_op <= tight * 0.9 + 1e-9,
           "all 的 kGraphOp 不超过搜索预算（limit × (1 − B_s 比例)）");

    // 这里曾断言「beam1 的 graph_op 严格小于 all」，那是**错的**：
    // 预算把 all 也砍到只做一次 Ground，两者的 graph_op 都是 3.0，相等。
    // 真正的不变量是「谁会耗尽预算」——
    // beam1 在 beam 满时停止探索，是唯一不耗尽的；
    // all 与 dedup 都要把模板跑完，于是耗尽。
    // 这条才是「预算绑定后 beam 宽度成为真实权衡」的可执行形式：
    // 省下来的预算不是拿去多吐链，而是留给后面的 anchor。
    Expect(beam1.graph_op < all.graph_op + 1e-9 && Chains(beam1) == 1,
           "紧预算下 beam1 仍只留 1 条链，且消耗不超过 all");
    Expect(Chains(all) > Chains(beam1),
           "紧预算下 all 用同样的图操作换到了更多链（2 > 1）");
  }

  // --- 宽松预算下 beam 省钱这一点必须可测 --------------------------------
  {
    // 单独一组，因为上面那组在紧预算下两者相等，测不出差异。
    // 这一组是「beam 满 → 跳出模板循环 → 少一次 Ground」的成本后果。
    const Outcome all = Run(w, "all", rules, loose, nullptr);
    const Outcome beam1 = Run(w, "beam1", rules, loose, nullptr);
    const Outcome dedup = Run(w, "dedup", rules, loose, nullptr);
    Expect(all.graph_op > beam1.graph_op,
           "宽松预算下 all 的图操作严格多于 beam1");
    Expect(dedup.graph_op == all.graph_op,
           "dedup 的图操作与 all 相同（它事后过滤，不省探索）");
    Expect(dedup.certificate < all.certificate,
           "dedup 省下的是证书开销，不是图操作开销");
  }

  // --- 变体不得看见 golden 侧类型 ----------------------------------------
  //
  // 这条由契约脚本的检查 5 传递性地验证（solver/ 的 include 树里
  // harness_api.h 必须出现 0 次）。这里只做一件脚本做不到的事：
  // 确认变体的头文件确实只依赖窄腰。
  {
    const auto solver = rsi::solver::CreateVariant("beam4");
    Expect(solver != nullptr, "变体可经基类指针创建（窄腰够用）");
    // 能只用 SolverBase/SolverApi 的类型跑完一轮，就是能力隔离成立的证据。
    k::SolverBase* base = solver.get();
    Expect(base->identity().kernel_abi_version == "v0",
           "identity 经基类可读");
  }

  std::printf("\n%s（%d 项断言，失败 %d 项）\n",
              g_failures == 0 ? "全部通过" : "存在失败", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
