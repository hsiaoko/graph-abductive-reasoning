// Solver 契约探针。
//
// 模拟一份 LLM 生成的 Solver：只 include 窄腰头文件 solver_api.h，
// 逐项使用 SolverApi 的每个方法，并实现一个真实的论文度量（a_obs）。
//
// 编译期证明三件事：
//   1. solver_api.h 自包含，生成代码不需要额外 include
//   2. SolverBase / SolverApi / Metric 的签名可被外部实现
//   3. **契约可实现**——a_obs 能用 MatchQuery 写出来。这条是回归防护：
//      重构前 MetricContext 交出的是两个只有前置声明、全仓库无定义的
//      opaque 类型（MatchEngine / ValidatorSet），任何 metric 都写不出来，
//      而五个头文件当时全部通过 -fsyntax-only。语法检查测不到这种缺陷。
//
// 运行期证明两件事（main 的退出码即断言）：
//   4. 声明了 kMatchQuery 却拿到空 ctx 时返回 Error，不是静默的 0
//   5. Error 态不携带数值（as_optional 为 nullopt）
//
// include 边界（solver_api.h 不得传递引入 harness_api.h）无法在 C++ 内部表达，
// 由 scripts/check_kernel_contract.sh 用 `g++ -H` 单独核对。
//
// Gate A（architecture.md §8.2）的静态校验以本文件为最小正例：生成代码若能
// 通过同样的 include 集合编译，就满足了窄腰约束的形状部分；语义部分
// （不自判裁决、不访问文件系统）另由扫描器检查。
#include <cstddef>
#include <memory>
#include <vector>

#include "rsi/kernel/solver_api.h"

namespace rsi::kernel_test {

namespace k = rsi::kernel;

// 论文 §6.1 的 a_obs，用 MatchQuery 实现。
//
// 放在探针里不是为了当生产实现（那属 solver/metrics_impl），而是为了证明
// 契约**可实现**：这批重构前 MetricContext 交出的是两个只有前置声明、
// 全仓库无定义的 opaque 类型，任何 metric 都写不出来。能编译出这个类，
// 就是缺陷已修的证据。
//
//   a_obs(μ,O,G) = (1/|A|) Σ_{v∈A} t_Q² · c_X
//   t_Q = n_Q/(n_Q+1)，c_X = n_X/n_Q（n_Q == 0 时为 0）
//   合并即 n_X·n_Q/(n_Q+1)²
class ObservationAlignment final : public k::Metric {
 public:
  const k::MetricDescriptor& descriptor() const noexcept override {
    return descriptor_;
  }

  k::Score Compute(const k::MetricContext& ctx) const override {
    // requires 未声明 kMatchQuery 时 Kernel 不会填充 matches。
    if (ctx.matches == nullptr || ctx.motif == nullptr ||
        ctx.observation == nullptr) {
      return k::Score::Error();
    }
    const auto& anchors = ctx.observation->anchors;
    if (anchors.empty()) return k::Score::Unknown();

    double sum = 0.0;
    for (const k::VertexId v : anchors) {
      const k::MatchPairCount mc =
          ctx.matches->CountRootedAndSatisfying(*ctx.motif, v);
      // 论文附录 B：匹配不穷尽则分数为 unknown，不得用部分匹配估计替代。
      // 这条对任一 anchor 成立即整体 unknown。
      if (!mc.rooted.exhaustive() || !mc.satisfying.exhaustive()) {
        return k::Score::Unknown();
      }
      if (mc.rooted.count == 0) continue;  // 该 anchor 贡献 0，但匹配是穷尽的
      const double dq = static_cast<double>(mc.rooted.count);
      const double dx = static_cast<double>(mc.satisfying.count);
      sum += dx * dq / ((dq + 1.0) * (dq + 1.0));
    }
    return k::Score::Value(sum / static_cast<double>(anchors.size()));
  }

 private:
  // unknown_rule 是三值语义唯一的文档化位置，不可省略。
  k::MetricDescriptor descriptor_{
      .name = k::kMetricObservationAlignment,
      .version = "probe",
      .level = k::MetricLevel::kMotif,
      .role = k::MetricRole::kScoring,
      .population = k::MetricPopulation::kVisible,
      .requires_set = k::MetricRequires::kMatchQuery,
      .combinable = true,
      .cost = {k::CostComponent::kGraphOp, k::CostComponent::kPredicateEval},
      .unknown_rule =
          "任一 anchor 的 rooted 匹配未穷尽（MatchCount::exhaustive() 为假，"
          "即 status 为 kBudgetExceeded 或 kUnevaluable）时返回 Unknown；"
          "anchors 为空时返回 Unknown。"
          "不得在部分匹配上返回估计值，也不得把 Unknown 当 0。",
  };
};

// 一个刻意「什么都不做但把每个接口都碰一遍」的 Solver。
class ProbeSolver final : public k::SolverBase {
 public:
  Identity identity() const noexcept override {
    Identity id;
    id.solver_version = "probe";
    id.prompt_version = "probe";
    id.kernel_abi_version = "v0";
    return id;
  }

  // 返回一个真实 metric，证明 MakeMetrics 的形状可用。
  // 上限检查在 Kernel 侧：超过 kMaxMetrics 时拒绝整个 Solver 而非静默截断。
  std::vector<std::unique_ptr<k::Metric>> MakeMetrics() override {
    std::vector<std::unique_ptr<k::Metric>> metrics;
    metrics.push_back(std::make_unique<ObservationAlignment>());
    return metrics;
  }

  k::Solution Run(k::SolverApi& api, const k::Observation& obs) override {
    // --- 只读视图 -------------------------------------------------------
    const k::SchemaView& schema = api.schema();
    for (k::SymbolId vt : schema.vertex_types()) {
      (void)schema.attributes_of(vt);
    }
    for (const auto& entry : schema.ml_inventory()) {
      (void)entry.model_version;
    }
    (void)schema.vertex_count();
    (void)schema.graph_version();

    const k::LedgerView& ledger = api.ledger();
    (void)ledger.remaining(k::CostComponent::kGraphOp);
    (void)ledger.reserved_remaining(k::CostComponent::kWall);
    const bool exhausted = ledger.search_budget_exhausted();

    // StateView 只给 Kernel 拥有的事实（证书与裁决计数、guidance 计数、
    // 调用次数）。队列长度与候选池属 Solver 自己的 Λ，直接读自己持有的状态。
    const k::StateView& state = api.state();
    (void)state.count_by_state(k::ApplicationState::kCertified);
    (void)state.invalidated_count();
    (void)state.adjudication_count(k::ObjectionKind::kControl);
    (void)state.ground_calls();
    // fallback 计数是判断 guidance 是否真起作用的关键：非零时不能声称
    // 模型排序带来了收益（GARAgent jev_guide.md 已记录该陷阱）。
    // 由 Kernel 计数而非 Solver 上报，否则少报 fallbacks 就能伪造收益。
    (void)state.guidance_fallbacks();

    k::Solution solution;
    if (exhausted) return solution;

    // --- 提议：提交候选 motif，拿回 ground 应用 --------------------------
    k::Motif motif;
    motif.goal_condition = obs.goal_condition;
    motif.rule.reading = k::Reading::kProposed;  // Σ_tr = ∅，只能是 proposed
    const k::GroundingResult grounding = api.Ground(motif);

    // matching_exhaustive 直接决定依赖它的 metric 该返回 Value 还是 Unknown：
    // 「a zero score requires exhaustive matching」。
    if (grounding.ok && grounding.matching_exhaustive) {
      for (const auto& app : grounding.applications) {
        if (app.state == k::ApplicationState::kRefuted) continue;

        // --- 组装：提交链，拿回证书 ---
        k::Chain chain;
        chain.target_anchor = obs.anchors.empty() ? k::kInvalidVertex
                                                  : obs.anchors.front();
        const k::AssembleResult assembled = api.Assemble(chain);
        if (assembled.ok) {
          solution.certified_chains.push_back(chain);
        }
      }
    }

    // --- 检验：提交 objection，Kernel 裁决 -------------------------------
    k::Objection objection;
    objection.kind = k::ObjectionKind::kControl;
    objection.target_motif_id = "probe";
    const k::CheckResult checked = api.Check(objection);
    // Solver 收到裁决后果，但不产生它（R1）。
    if (checked.ok && checked.decision == k::Decision::kReject) {
      api.Invalidate("probe: control objection validated");
    }

    // --- 记账：搜索预算与预留预算分开 -----------------------------------
    (void)api.Charge(k::CostComponent::kGraphOp, 1.0);
    (void)api.ChargeFinalization(k::CostComponent::kWall, 1.0);

    // --- LLM_reason 受控通道：经 Kernel 计费与缓存 -------------------------
    k::GuidanceRequest request;
    request.kind = k::GuidanceRequest::Kind::kProposeTemplate;
    request.goal_condition = obs.goal_condition;
    request.solver_prompt_fragment = "probe";
    const k::GuidanceResponse guidance = api.RequestGuidance(request);
    // LLM 提议的规则一律是 kProposed，由 Kernel 强制：
    // 「An LLM assertion alone is not evidence.」
    for (const k::Rule& rule : guidance.proposed_rules) {
      (void)rule.template_id;
    }
    // fallback 非零时不能声称模型排序带来了收益（GARAgent jev_guide.md 已记录
    // 该陷阱），所以这个标记必须对 Solver 可见。
    (void)guidance.used_fallback;

    // --- 定稿：K2 由 Kernel 检查，K1 分数 Solver 永远看不到 --------------
    const k::FinalizeResult finalized = api.Finalize(solution);
    if (!finalized.contract_satisfied) {
      // 契约不满足时不得声称完全认证（论文 §4 第 4 条一致性要求）。
      solution.answer.claims_full_certification = false;
    }
    return solution;
  }
};

}  // namespace rsi::kernel_test

int main() {
  rsi::kernel_test::ProbeSolver solver;
  const auto id = solver.identity();
  if (id.solver_version.empty()) return 1;

  // 行为断言：契约不只要求「能编译」，还要求三值语义在缺能力时走 Error 而非
  // 静默返回 0。空 ctx 意味着 Kernel 未填充声明过的 kMatchQuery，属契约违反。
  auto metrics = solver.MakeMetrics();
  if (metrics.size() != 1) return 2;
  const auto& descriptor = metrics[0]->descriptor();
  if (descriptor.name != rsi::kernel::kMetricObservationAlignment) return 3;
  if (descriptor.unknown_rule.empty()) return 4;

  const rsi::kernel::MetricContext empty_ctx;
  const auto score = metrics[0]->Compute(empty_ctx);
  if (!score.is_error()) return 5;
  if (score.as_optional().has_value()) return 6;  // Error 不得携带数值

  return 0;
}
