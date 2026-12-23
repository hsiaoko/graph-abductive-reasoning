#include "rsi/kernel/ledger.h"

#include <algorithm>

namespace rsi::kernel {

Ledger::Ledger(const Budget& budget) : budget_(budget) {
  // 预留比例对每个分量统一适用。论文只说预留 B_s 给定稿与合成，
  // 没有区分分量；按分量给不同比例会引入一组需要单独冻结的参数，
  // 而目前没有证据表明某个分量需要不同的预留。
  const double search_ratio = 1.0 - budget.finalization_reserve_ratio;
  for (std::size_t i = 0; i < kCostComponentCount; ++i) {
    search_limit_[i] = budget.limit[i] * search_ratio;
    reserve_limit_[i] = budget.limit[i] * budget.finalization_reserve_ratio;
  }
}

namespace {

// 钳制扣费。返回是否完整扣下。
//
// 不超额是刻意的：超额会让 remaining 变负，而 remaining 经 LedgerView
// 暴露给 Solver 的调度策略，负值没有意义且会被当成「还有很多预算」。
bool ApplyCharge(double amount, double epsilon, double limit, double* spent) {
  const double effective = std::max(amount, epsilon);
  const double room = limit - *spent;
  if (room <= 0.0) return false;
  const double applied = std::min(effective, room);
  *spent += applied;
  return applied >= effective;
}

}  // namespace

double Ledger::EpsilonFor(CostComponent component) const noexcept {
  // kWall 豁免 ε 下界，理由见 types.h 的 Budget::min_charge_epsilon 注释：
  // ε 存在的唯一目的是防止申报 0 成本导致无限循环，而 kWall 记的是实测
  // 毫秒数、本身严格递增。不豁免的话一次 0.02 ms 的调用会被抬成 1.0 ms，
  // 「按毫秒记账」就退化成「按次数记账」，Gate C 永远算不对。
  //
  // 终止性不受影响：每个 Kernel 操作还会扣至少一个受 ε 约束的分量
  // （见 kernel_runtime.cc 各方法），搜索预算仍严格递减。
  return component == CostComponent::kWall ? 0.0 : budget_.min_charge_epsilon;
}

bool Ledger::Charge(CostComponent component, double amount) {
  // 非法分量（含哨兵 kCount）不得写入数组，否则是越界写。
  if (!IsValidCostComponent(component)) return false;
  const std::size_t i = Index(component);
  return ApplyCharge(amount, EpsilonFor(component), search_limit_[i],
                     &spent_[i]);
}

bool Ledger::ChargeFinalization(CostComponent component, double amount) {
  if (!IsValidCostComponent(component)) return false;
  const std::size_t i = Index(component);
  return ApplyCharge(amount, EpsilonFor(component), reserve_limit_[i],
                     &reserve_spent_[i]);
}

double Ledger::spent(CostComponent component) const {
  if (!IsValidCostComponent(component)) return 0.0;
  return spent_[Index(component)];
}

double Ledger::limit(CostComponent component) const {
  if (!IsValidCostComponent(component)) return 0.0;
  return budget_.limit[Index(component)];
}

double Ledger::remaining(CostComponent component) const {
  if (!IsValidCostComponent(component)) return 0.0;
  const std::size_t i = Index(component);
  // 返回搜索余额而非总余额：预留部分不属于 Solver 可支配的额度，
  // 报进去会让调度策略以为还有 B_s 那么多可用。
  return std::max(0.0, search_limit_[i] - spent_[i]);
}

double Ledger::reserved_remaining(CostComponent component) const {
  if (!IsValidCostComponent(component)) return 0.0;
  const std::size_t i = Index(component);
  return std::max(0.0, reserve_limit_[i] - reserve_spent_[i]);
}

bool Ledger::search_budget_exhausted() const {
  // 任一分量耗尽即算耗尽：预算向量按分量比较，
  // 只要有一个分量付不起，下一步动作就无法在不违规的情况下执行。
  for (std::size_t i = 0; i < kCostComponentCount; ++i) {
    if (search_limit_[i] - spent_[i] <= 0.0) return true;
  }
  return false;
}

bool Ledger::finalization_exhausted() const {
  for (std::size_t i = 0; i < kCostComponentCount; ++i) {
    if (reserve_limit_[i] - reserve_spent_[i] <= 0.0) return true;
  }
  return false;
}

void Ledger::ExportSpent(double out[kCostComponentCount]) const {
  if (out == nullptr) return;
  for (std::size_t i = 0; i < kCostComponentCount; ++i) out[i] = spent_[i];
}

void Ledger::ExportReserveSpent(double out[kCostComponentCount]) const {
  if (out == nullptr) return;
  for (std::size_t i = 0; i < kCostComponentCount; ++i) {
    out[i] = reserve_spent_[i];
  }
}

}  // namespace rsi::kernel
