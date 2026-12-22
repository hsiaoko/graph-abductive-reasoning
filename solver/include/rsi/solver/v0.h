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
#ifndef RSI_SOLVER_V0_H_
#define RSI_SOLVER_V0_H_

#include <memory>
#include <string>
#include <vector>

#include "rsi/kernel/solver_api.h"

namespace rsi::solver {

class SolverV0 final : public rsi::kernel::SolverBase {
 public:
  SolverV0() = default;

  Identity identity() const noexcept override;

  // v0 不提供内部度量：返回空集是合法的，Kernel 只在**超过**上限时拒绝。
  //
  // 这是刻意的。v0 的职责是打通链路，不是提供质量信号；
  // 若它自带一个 a_obs 实现，G1 测出的方差就分不清是来自调度策略
  // 还是来自度量实现，两个变量混在一起。
  std::vector<std::unique_ptr<rsi::kernel::Metric>> MakeMetrics() override;

  rsi::kernel::Solution Run(rsi::kernel::SolverApi& api,
                            const rsi::kernel::Observation& observation) override;

  // 上一次 Run 的诊断计数。写入 provenance，也是 G1 判断
  // 「变体差异有没有传导到行为」的依据（architecture.md §14.1 的病因 b）。
  struct Trace {
    std::size_t templates_proposed = 0;
    std::size_t ground_calls = 0;
    // head 的绑定成功从 Observation::facts 里读出来的次数。
    //
    // 与 ground_calls 的差值就是「退回把 root_var 绑到 anchor」的次数。
    // 这个计数必须能看见：绑错位置会让 Ground 产出 0 个应用，
    // 而 0 个应用与「图里确实没有匹配」在其余计数上完全一样，
    // 且空 Solution 平凡通过 K2，整条链路看起来是通的。
    std::size_t head_bound_from_facts = 0;
    std::size_t applications_grounded = 0;
    std::size_t applications_locally_checked = 0;
    std::size_t certify_calls = 0;
    std::size_t certificates_issued = 0;
    std::size_t chains_assembled = 0;
    std::size_t guidance_calls = 0;
    std::size_t guidance_fallbacks = 0;
    bool finalized_ok = false;
    std::vector<std::string> finalize_violations;
  };
  const Trace& trace() const noexcept { return trace_; }

 private:
  Trace trace_;
};

}  // namespace rsi::solver

#endif  // RSI_SOLVER_V0_H_
