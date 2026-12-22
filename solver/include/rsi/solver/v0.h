// Solver v0：手写的最笨可用 Solver，用作测试夹具与 G1 的基线变体。
//
// **它不是演化谱系的第 0 代。** 按 architecture.md §11 与 kernel-api.md §6，
// 第 0 代由 LLM_author 借助 Improver 产出；本文件是人手写的参照实现，
// 不进 archive、不参与演化、不计入演化成本。
//
// 存在的两个理由：
//   1. 可诊断性。如果唯一的 Solver 是 LLM 生成的，端到端跑失败时无法判断
//      是 Kernel 错还是 Solver 错，需要一个已知正确的参照把两边分开。
//   2. G1 的基线变体。G1 要测「Solver 变体之间有没有方差」，
//      需要一个确定的低点作为对照。
//
// 它刻意做得很笨：只用 guidance 通道提议模板，不做局部规则挖掘，
// 不做 objection 排序优化，不做模板缓存，单轮即止。
// 这样它与后续变体的差异才全部来自策略，而不是来自实现质量。
//
// **实现上是 PolicySolver 的默认策略特例**，不是一份独立代码。
// 理由见 policy_solver.h：变体间的分差必须全部来自策略，
// 若 v0 与其余变体各写一份骨架，分差里就混进了实现漂移，
// 而 G1 病因 (b)（「变体差异没传导到行为」）的判定正依赖动作序列可比。
#ifndef RSI_SOLVER_V0_H_
#define RSI_SOLVER_V0_H_

#include "rsi/solver/policy_solver.h"

namespace rsi::solver {

class SolverV0 final : public PolicySolver {
 public:
  // 默认 Policy 即 v0 的行为：用 guidance、不截断模板、不限 beam、不去重。
  SolverV0() : PolicySolver("v0", Policy{}) {}

  // 向后兼容的别名。Trace 现在定义在 PolicySolver 上，
  // 因为所有变体共用同一套诊断计数——G1 要跨变体比对动作序列，
  // 每个变体各有一套字段就没法比。
  using Trace = PolicySolver::Trace;
};

}  // namespace rsi::solver

#endif  // RSI_SOLVER_V0_H_
