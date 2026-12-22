// Solver v0 的端到端测试。
//
// 这是第一个从 **Solver 侧**穿过窄腰的测试：此前的 KernelRuntime 测试是
// 直接调用 SolverApi，本测试经由 SolverBase::Run，因此它同时验证了
// 「一个真实的 Solver 能否只靠 SolverApi 完成一轮推理」。
//
// 它也是 G1 的基线变体。G1 要测「Solver 变体之间有没有方差」，
// 需要一个确定的低点作对照（architecture.md §14.1）。
#include <cstdio>
#include <string>
#include <vector>

#include "rsi/kernel/certificate.h"
#include "rsi/kernel/graph.h"
#include "rsi/kernel/kernel_runtime.h"
#include "rsi/kernel/ledger.h"
#include "rsi/solver/v0.h"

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

// 返回固定一条规则的桩通道。
// 用桩而不是真 LLM：本测试要验证的是链路，不是提议质量；
// 真 LLM 会让测试不确定且需要网络。
class StubGuidance final : public k::GuidanceChannel {
 public:
  explicit StubGuidance(std::vector<k::Rule> rules)
      : rules_(std::move(rules)) {}

  k::GuidanceResponse Send(const k::GuidanceRequest& request) override {
    ++calls;
    last_goal_condition = request.goal_condition;
    k::GuidanceResponse r;
    if (fail) {
      r.ok = false;
      r.error = "injected";
      return r;
    }
    r.ok = true;
    r.proposed_rules = rules_;
    return r;
  }

  std::vector<k::Rule> rules_;
  int calls = 0;
  bool fail = false;
  k::SymbolId last_goal_condition = k::kInvalidSymbol;
};

// 0(PERSON) --stake--> 1(ORG) --discloses--> 2(FIN)
// 3(PERSON) --stake--> 1(ORG)
struct World {
  k::Graph graph;
  k::SymbolId person, org, fin, stake, discloses;
  // CertificateStore 的第二个参数是**被掩掉的事实**（不许当叶前提），
  // 不是「允许集」。E_O 现在隐式表示为「图里的边 − 掩码集」。
  // 本夹具不掩任何边：v0 要测的是链路能否走通，不是掩码语义，
  // 掩码语义由 certificate_test 单独覆盖。
  //
  // 这里曾经叫 evidence 并装着全部三条边的 EdgeFactId——那是 E_O 还是
  // 显式集合时代的遗留。语义反转后照传不误，等于把三条边全掩了，
  // 于是每个 Certify 都被拒、0 张证书，症状看起来像「推理能力不足」。
  std::vector<std::string> masked;

  World() {
    person = S("PERSON");
    org = S("ORG");
    fin = S("FIN_METRIC");
    stake = S("has_stake_in");
    discloses = S("discloses");
    graph.AddVertex(person);  // 0
    graph.AddVertex(org);     // 1
    graph.AddVertex(fin);     // 2
    graph.AddVertex(person);  // 3
    graph.AddEdge(0, 1, stake);
    graph.AddEdge(1, 2, discloses);
    graph.AddEdge(3, 1, stake);
    std::string err;
    Expect(graph.Finalize(&err), "World 图 Finalize 成功");
    graph.set_graph_version(S("v0"));

    masked = {};  // 不掩任何边
  }

  // 单条边规则：stake(x0, x1)，根为 x0。
  k::Rule StakeRule() const {
    k::Rule rule;
    rule.pattern.query_vars = {S("x0"), S("x1")};
    rule.pattern.var_types = {person, org};
    rule.pattern.root_var = 0;
    k::Atom a;
    a.body = k::EdgePredicate{0, 1, stake};
    rule.pattern.antecedent = {a};
    rule.head.body = k::EdgePredicate{0, 1, stake};
    rule.reading = k::Reading::kProposed;
    rule.template_id = "stake_rule";
    return rule;
  }

  k::Budget Budget(double per_component) const {
    k::Budget b;
    for (std::size_t i = 0; i < k::kCostComponentCount; ++i) {
      b.limit[i] = per_component;
    }
    b.min_charge_epsilon = 1.0;
    b.finalization_reserve_ratio = 0.1;
    return b;
  }
};

k::Observation MakeObservation(k::VertexId anchor, k::SymbolId goal) {
  k::Observation obs;
  obs.anchors = {anchor};
  obs.goal_condition = goal;
  obs.facts = {"target"};
  return obs;
}

}  // namespace

int main() {
  std::printf("SolverV0\n");
  World w;

  // --- 正常一轮 ----------------------------------------------------------
  {
    k::CertificateStore store(w.graph, w.masked, w.graph.graph_version());
    k::Ledger ledger(w.Budget(100000.0));
    StubGuidance guidance({w.StakeRule()});

    k::KernelRuntime::Deps deps;
    deps.graph = &w.graph;
    deps.symbols = &g_sym;
    deps.certificates = &store;
    deps.ledger = &ledger;
    deps.guidance = &guidance;
    deps.trusted_rules_empty = true;
    k::KernelRuntime api(deps);

    rsi::solver::SolverV0 solver;
    const k::Observation obs = MakeObservation(0, w.discloses);
    const k::Solution solution = solver.Run(api, obs);
    const auto& tr = solver.trace();

    Expect(guidance.calls == 1, "guidance 通道被调用一次");
    Expect(guidance.last_goal_condition == w.discloses,
           "goal_condition 被正确传给 guidance");
    Expect(tr.templates_proposed == 1, "收到 1 条模板");
    Expect(tr.ground_calls == 1, "Ground 调用 1 次");
    Expect(tr.applications_grounded == 1,
           "根绑定到 0 时 Ground 出 1 个应用");
    Expect(tr.applications_locally_checked == 1, "该应用 locally checked");
    Expect(tr.certify_calls == 1, "Certify 调用 1 次");
    Expect(tr.certificates_issued == 1,
           "发出 1 张证书（叶前提用 EdgeFactId 生成，与 E_O 同源）");
    Expect(tr.chains_assembled == 1, "组装出 1 条链");
    Expect(solution.certified_chains.size() == 1, "Solution 含 1 条认证链");

    // K2 必须通过：这是「v0 产出的答案是合规的」的核心断言
    Expect(tr.finalized_ok, "Finalize 通过 K2 全部六条");
    for (const std::string& v : tr.finalize_violations) {
      std::printf("        违规: %s\n", v.c_str());
    }
    Expect(!solution.answer.text.empty(), "答案文本非空");
    Expect(solution.answer.claims.size() == 1, "1 条 claim");
    Expect(!solution.answer.claims_unique_mechanism &&
               !solution.answer.claims_full_certification,
           "v0 保守地不声称唯一机制、不声称完全认证");

    // 读法未被升级。
    // 先判非空再取下标：断言失败时若直接越界访问会段错误，
    // 而段错误会吞掉本文件后续**所有**测试块的输出——
    // 一次失败看起来就只剩一个崩溃，真因反而被藏起来。
    if (!solution.answer.claims.empty()) {
      Expect(solution.answer.claims[0].reading == k::Reading::kProposed,
             "claim 读法为 kProposed，未升级成 kTrusted");
    } else {
      Expect(false, "claim 读法为 kProposed（无 claim 可查）");
    }

    // 账本确实被消耗
    Expect(ledger.spent(k::CostComponent::kGraphOp) > 0.0,
           "Ground 消耗了 kGraphOp 预算");
    Expect(ledger.spent(k::CostComponent::kModelCall) > 0.0,
           "guidance 消耗了 kModelCall 预算");
    Expect(ledger.reserved_remaining(k::CostComponent::kWall) <
               w.Budget(100000.0).limit[static_cast<std::size_t>(
                   k::CostComponent::kWall)] *
                   0.1,
           "Finalize 从预留 B_s 扣费");
  }

  // --- guidance 无产出时不崩、返回空 Solution ---------------------------
  {
    k::CertificateStore store(w.graph, w.masked, w.graph.graph_version());
    k::Ledger ledger(w.Budget(100000.0));
    StubGuidance guidance({});  // 空规则集

    k::KernelRuntime::Deps deps;
    deps.graph = &w.graph;
    deps.symbols = &g_sym;
    deps.certificates = &store;
    deps.ledger = &ledger;
    deps.guidance = &guidance;
    k::KernelRuntime api(deps);

    rsi::solver::SolverV0 solver;
    const k::Solution solution =
        solver.Run(api, MakeObservation(0, w.discloses));
    Expect(solution.certified_chains.empty(), "无模板时返回空 Solution");
    Expect(solver.trace().templates_proposed == 0, "模板数为 0");
    Expect(solver.trace().ground_calls == 0, "没有模板就不调 Ground");
    Expect(solution.answer.text.empty(), "答案文本为空");
    Expect(solver.trace().finalized_ok, "空答案仍通过 K2（无可覆盖内容）");
  }

  // --- guidance 失败时走 fallback，不抛错 --------------------------------
  {
    k::CertificateStore store(w.graph, w.masked, w.graph.graph_version());
    k::Ledger ledger(w.Budget(100000.0));
    StubGuidance guidance({w.StakeRule()});
    guidance.fail = true;

    k::KernelRuntime::Deps deps;
    deps.graph = &w.graph;
    deps.symbols = &g_sym;
    deps.certificates = &store;
    deps.ledger = &ledger;
    deps.guidance = &guidance;
    k::KernelRuntime api(deps);

    rsi::solver::SolverV0 solver;
    const k::Solution solution =
        solver.Run(api, MakeObservation(0, w.discloses));
    Expect(solver.trace().guidance_fallbacks == 1,
           "guidance 失败时记为 fallback（论文 §5.2 的 canonical order 退化）");
    Expect(solution.certified_chains.empty(), "fallback 下无模板可用，返回空");
  }

  // --- 预算耗尽时停止而不是无限循环 -------------------------------------
  {
    k::CertificateStore store(w.graph, w.masked, w.graph.graph_version());
    // 极小预算：搜索限额只有 2.7（3 × 0.9），一次 Ground 就耗尽
    k::Ledger ledger(w.Budget(3.0));
    StubGuidance guidance({w.StakeRule(), w.StakeRule(), w.StakeRule()});

    k::KernelRuntime::Deps deps;
    deps.graph = &w.graph;
    deps.symbols = &g_sym;
    deps.certificates = &store;
    deps.ledger = &ledger;
    deps.guidance = &guidance;
    k::KernelRuntime api(deps);

    rsi::solver::SolverV0 solver;
    const k::Solution solution =
        solver.Run(api, MakeObservation(0, w.discloses));
    const auto& tr = solver.trace();
    Expect(tr.templates_proposed == 3, "收到 3 条模板");
    Expect(tr.ground_calls < 3,
           "预算耗尽后停止调 Ground，而不是把 3 条模板都跑完");
    Expect(ledger.search_budget_exhausted(), "搜索预算确已耗尽");
    Expect(tr.finalized_ok, "预算耗尽后仍能定稿（走预留 B_s）");
    (void)solution;
  }

  // --- 非法模板不导致崩溃 ------------------------------------------------
  {
    k::CertificateStore store(w.graph, w.masked, w.graph.graph_version());
    k::Ledger ledger(w.Budget(100000.0));
    k::Rule bad;  // query_vars 为空
    bad.pattern.root_var = 0;
    StubGuidance guidance({bad});

    k::KernelRuntime::Deps deps;
    deps.graph = &w.graph;
    deps.symbols = &g_sym;
    deps.certificates = &store;
    deps.ledger = &ledger;
    deps.guidance = &guidance;
    k::KernelRuntime api(deps);

    rsi::solver::SolverV0 solver;
    const k::Solution solution =
        solver.Run(api, MakeObservation(0, w.discloses));
    Expect(solution.certified_chains.empty(), "空模板被跳过而不是崩溃");
    Expect(solver.trace().ground_calls == 0, "空模板不触发 Ground");
  }

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
