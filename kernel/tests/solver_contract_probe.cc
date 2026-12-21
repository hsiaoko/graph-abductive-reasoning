// Solver 契约探针。
//
// 这不是单元测试，是**编译期契约检查**：它模拟一份 LLM 生成的 Solver，
// 只 include 窄腰头文件 solver_api.h，并逐项使用 SolverApi 的每个方法。
// 编译通过即证明三件事：
//   1. solver_api.h 自包含，生成代码不需要额外 include
//   2. SolverBase / SolverApi 的签名可被外部实现（ABI 稳定）
//   3. solver_api.h 不传递引入 harness_api.h —— 即 R3 的 capability 隔离
//      在文件边界上成立，生成代码物理上拿不到 golden 的类型定义
//
// 第 3 条由 CI 单独用 `g++ -H` 核对（见 docs/kernel-api.md §5），
// 因为它无法在 C++ 内部表达。
//
// Gate A（architecture.md §8.2）的静态校验会以本文件为最小正例：
// 任何生成代码若能通过同样的 include 集合编译，就满足了窄腰约束的形状部分；
// 语义部分（不自判裁决、不访问文件系统）另由扫描器检查。
#include <cstddef>
#include <memory>
#include <vector>

#include "rsi/kernel/solver_api.h"

namespace rsi::kernel_test {

namespace k = rsi::kernel;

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

  // 返回空 metric 集是合法的：Kernel 只在上限时拒绝，不在下限时拒绝。
  std::vector<std::unique_ptr<k::Metric>> MakeMetrics() override { return {}; }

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

    const k::StateView& state = api.state();
    (void)state.support_queue_size();
    (void)state.attack_queue_size();
    (void)state.open_goal_count();
    for (std::size_t i = 0; i < state.channel_count(); ++i) {
      (void)state.channel_stats(i).validated;
    }
    // fallback 计数是判断 guidance 是否真起作用的关键：非零时不能声称
    // 模型排序带来了收益（GARAgent jev_guide.md 已记录该陷阱）。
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

    // --- 定稿：K2 由 Kernel 检查，K1 分数 Solver 永远看不到 --------------
    const k::FinalizeResult finalized = api.Finalize(solution);
    if (!finalized.contract_satisfied) {
      // 契约不满足时不得声称完全认证（论文 §4 第 4 条一致性要求）。
      solution.answer.claims_full_certification = false;
    }
    return solution;
  }
};

// GuidanceApi 是 mixin：Kernel 的实现类同时继承 SolverApi 与 GuidanceApi。
// 这里验证 Solver 侧能以该形状调用 LLM 通道（经 Kernel 计费与缓存）。
void ProbeGuidance(k::SolverApi& api, k::GuidanceApi& guidance) {
  (void)api.state().round_index();

  k::SolverBase::GuidanceRequest request;
  request.kind = k::SolverBase::GuidanceRequest::Kind::kProposeTemplate;
  request.solver_prompt_fragment = "probe";

  const k::SolverBase::GuidanceResponse response =
      guidance.RequestGuidance(request);
  // LLM 提议的规则一律是 kProposed，由 Kernel 强制：
  // 「An LLM assertion alone is not evidence.」
  for (const k::Rule& rule : response.proposed_rules) {
    (void)rule.template_id;
  }
  (void)response.used_fallback;
}

}  // namespace rsi::kernel_test

int main() {
  rsi::kernel_test::ProbeSolver solver;
  const auto id = solver.identity();
  return id.solver_version.empty() ? 1 : 0;
}
