// 预算账本。
//
// 对应论文 §4：ledger 对每个动作至少收取 ε > 0，因此预算严格递减、保证终止；
// 并预留 B_s 给定稿与合成，使搜索预算耗尽后仍付得起 finalization。
//
// 属 frozen Kernel。Solver 只能通过 SolverApi::Charge / ChargeFinalization
// 间接操作，拿不到 Ledger 句柄，因此无法改写自己的消费记录。
//
// 本版**不含** Gate C 的成本归因守恒检查。原因：CostComponent 混了计数量纲
// （图操作、模型调用、谓词检查）与时间量纲（wall），不同量纲相加无意义；
// 守恒检查需要的是分阶段墙钟拆解，而那要等 Kernel 运行时存在、有真实计时
// 点之后才能落地。在没有可归因对象时先建归因机制属 premature。
#ifndef RSI_KERNEL_LEDGER_H_
#define RSI_KERNEL_LEDGER_H_

#include <cstddef>

// 只依赖 types.h（Budget 与 CostComponent）与 solver_api.h（LedgerView）。
// **不得** include harness_api.h：那是 golden 侧头文件，一旦进来，
// 任何 include ledger.h 的代码都会传递拿到 golden 类型，
// 而按字面 grep 查不出来。Budget 因此住在 types.h。
#include "rsi/kernel/solver_api.h"  // LedgerView
#include "rsi/kernel/types.h"

namespace rsi::kernel {

class Ledger final : public LedgerView {
 public:
  // budget 必须已通过 ValidateInstance：ε > 0、reserve_ratio ∈ [0,1)。
  // 此处不重复校验（边界守卫已在 harness 侧做过），但会按分量拆出
  // 搜索限额与预留限额。
  explicit Ledger(const Budget& budget);

  // 从搜索预算扣费。
  //
  // 三条语义，都是刻意选的：
  //   1. amount 小于 ε 时抬到 ε。这是论文终止性证明的前提（严格预算进展），
  //      不能交给调用方自觉，否则一个申报 0 成本的循环就绕过了终止性。
  //   2. 扣费**钳制**在剩余额度内，不超额。超额会让账本出现负剩余，
  //      而「剩余」是 StateView 暴露给调度策略的量，负值没有意义。
  //   3. 返回 false 表示本次没能完整扣下（余额不足）。此时已扣的部分仍然计入，
  //      因为动作确实发生了；返回值告诉调用方该停手了。
  //
  // 余额为 0 后再调用直接返回 false 且不再累加。终止由运行时的看门狗负责
  // （见 SolverBase::Run 的注释），账本本身不会强行中断 Solver。
  bool Charge(CostComponent component, double amount);

  // 从预留预算 B_s 扣费，仅用于定稿与合成。
  bool ChargeFinalization(CostComponent component, double amount);

  // --- LedgerView ---
  double spent(CostComponent component) const override;
  double limit(CostComponent component) const override;
  double remaining(CostComponent component) const override;
  double reserved_remaining(CostComponent component) const override;
  bool search_budget_exhausted() const override;

  // 任一分量的搜索余额已耗尽。运行时用它决定是否强制结束本轮推理。
  // 与 search_budget_exhausted() 同义，单独命名是为了在调用点表达意图。
  bool any_search_component_exhausted() const {
    return search_budget_exhausted();
  }

  // 预留部分是否也耗尽。耗尽意味着连定稿都付不起，
  // 此时 K2 无法完成，整轮应记为失败而不是产出一个不合规的答案。
  bool finalization_exhausted() const;

  // 逐分量导出，供 harness 写入 RunResult::spent 与 provenance。
  // **只含搜索预算的消耗**，不含预留部分——后者见 ExportReserveSpent。
  void ExportSpent(double out[kCostComponentCount]) const;

  // 逐分量导出预留预算 B_s 的消耗（定稿与合成）。
  //
  // 必须与 ExportSpent 分开导出、但**两边都要进 fitness 的 cost 键**：
  // 若 cost 只算搜索预算，Improver 提升 fitness 最便宜的路径就是把工作
  // 挪到定稿阶段——那里扣的是 B_s，cost 键看不见，于是分数白拿。
  // 分开导出是为了诊断时仍能看出成本花在搜索还是定稿。
  void ExportReserveSpent(double out[kCostComponentCount]) const;

 private:
  static std::size_t Index(CostComponent c) noexcept {
    return static_cast<std::size_t>(c);
  }

  // 该分量适用的 ε 下界。kWall 返回 0（豁免），其余返回 budget 里的 ε。
  // 理由见 types.h 的 Budget::min_charge_epsilon 注释。
  double EpsilonFor(CostComponent component) const noexcept;

  Budget budget_;
  double search_limit_[kCostComponentCount] = {0.0};
  double reserve_limit_[kCostComponentCount] = {0.0};
  double spent_[kCostComponentCount] = {0.0};
  double reserve_spent_[kCostComponentCount] = {0.0};
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_LEDGER_H_
