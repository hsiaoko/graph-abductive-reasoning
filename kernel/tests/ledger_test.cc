// Ledger 的行为测试。
//
// 重点是三条「错了也不报错」的性质：
//   - ε 下界：申报 0 成本不能让预算停止递减，否则终止性证明的前提不成立
//   - 钳制：remaining 经 LedgerView 暴露给 Solver 的调度策略，负值会被
//     当成「还有很多预算」
//   - 搜索预算与预留预算分离：混用会让定稿付不起，或让搜索挪用 B_s
#include <cstdio>

#include "rsi/kernel/ledger.h"
#include "rsi/kernel/params.h"

namespace {

namespace k = rsi::kernel;
namespace p = rsi::kernel::params;

int g_failures = 0;

void Expect(bool ok, const char* what) {
  if (ok) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s\n", what);
    ++g_failures;
  }
}

// 图操作限额 10，其余分量给足；ε = 1，预留 10%。
// 于是 kGraphOp 的搜索限额是 9、预留限额是 1。
k::Budget MakeBudget() {
  k::Budget b;
  for (std::size_t i = 0; i < k::kCostComponentCount; ++i) b.limit[i] = 1000.0;
  b.limit[static_cast<std::size_t>(k::CostComponent::kGraphOp)] = 10.0;
  b.min_charge_epsilon = 1.0;
  b.finalization_reserve_ratio = 0.1;
  return b;
}

}  // namespace

int main() {
  std::printf("Ledger\n");
  constexpr auto kGraph = k::CostComponent::kGraphOp;

  // --- 初始状态 ----------------------------------------------------------
  {
    const k::Budget b = MakeBudget();
    const k::Ledger ledger(b);
    Expect(ledger.limit(kGraph) == 10.0, "limit() 报总限额而非搜索限额");
    Expect(ledger.remaining(kGraph) == 9.0,
           "remaining() 报搜索限额（10 × (1 − 0.1)），不含预留");
    Expect(ledger.reserved_remaining(kGraph) == 1.0, "预留限额 = 10 × 0.1");
    Expect(ledger.spent(kGraph) == 0.0, "初始消费为 0");
    Expect(!ledger.search_budget_exhausted(), "初始未耗尽");
    Expect(!ledger.finalization_exhausted(), "预留初始未耗尽");
  }

  // --- ε 下界 ------------------------------------------------------------
  {
    k::Ledger ledger(MakeBudget());
    Expect(ledger.Charge(kGraph, 0.0), "申报 0 成本仍返回成功");
    Expect(ledger.spent(kGraph) == 1.0,
           "申报 0 被抬到 ε = 1（否则预算不递减，终止性前提不成立）");

    k::Ledger ledger2(MakeBudget());
    ledger2.Charge(kGraph, 0.25);
    Expect(ledger2.spent(kGraph) == 1.0, "小于 ε 的申报同样抬到 ε");

    k::Ledger ledger3(MakeBudget());
    ledger3.Charge(kGraph, 3.0);
    Expect(ledger3.spent(kGraph) == 3.0, "大于 ε 的申报按原值扣");
  }

  // --- kWall 豁免 ε（2026-12-23 起，Kernel 版本升级）--------------------
  //
  // kWall 记的是**实测毫秒**，ε 下界对它不适用：一次 0.02 ms 的 Ground
  // 若被抬成 1.0 ms，「按毫秒记账」就退化成「按次数记账」，
  // 而 Gate C 的 |Σ分量 − 总 wall| / 总 wall 就永远算不对。
  {
    constexpr auto kWall = k::CostComponent::kWall;
    k::Ledger ledger(MakeBudget());
    ledger.Charge(kWall, 0.02);
    Expect(ledger.spent(kWall) == 0.02,
           "kWall 按实测值扣，不被抬到 ε（0.02 ms 就是 0.02）");
    ledger.Charge(kWall, 0.0);
    Expect(ledger.spent(kWall) == 0.02,
           "kWall 申报 0 不产生扣费（时间没流逝就没有成本）");

    // 豁免只针对 kWall，其余分量的 ε 必须保留，
    // 否则终止性证明的前提（每次动作严格扣减）就不成立了。
    k::Ledger ledger2(MakeBudget());
    ledger2.Charge(k::CostComponent::kCertificate, 0.02);
    Expect(ledger2.spent(k::CostComponent::kCertificate) == 1.0,
           "kCertificate 仍受 ε 约束（0.02 抬到 1.0）");
    ledger2.Charge(k::CostComponent::kPredicateEval, 0.0);
    Expect(ledger2.spent(k::CostComponent::kPredicateEval) == 1.0,
           "kPredicateEval 申报 0 仍被抬到 ε");

    // 终止性不依赖 kWall：kWall 扣 0 时搜索预算不递减，
    // 但每个 Kernel 操作还会扣至少一个受 ε 约束的分量，
    // 所以预算仍严格递减。这条断言把该论证变成可执行的形式。
    k::Ledger ledger3(MakeBudget());
    for (int i = 0; i < 5; ++i) {
      ledger3.Charge(kWall, 0.0);                              // 不递减
      ledger3.Charge(k::CostComponent::kGraphOp, 0.0);         // 递减 ε
    }
    Expect(ledger3.spent(kGraph) == 5.0,
           "5 次操作各扣 ε，搜索预算严格递减 5.0（终止性由它保证）");
    Expect(ledger3.spent(kWall) == 0.0, "同期 kWall 分文未扣");
    Expect(ledger3.remaining(kGraph) == 4.0, "余额 9 − 5 = 4");
  }

  // --- 钳制与返回值 ------------------------------------------------------
  {
    k::Ledger ledger(MakeBudget());
    Expect(ledger.Charge(kGraph, 5.0), "5 完整扣下");
    Expect(ledger.remaining(kGraph) == 4.0, "余额 9 − 5 = 4");

    // 请求 6 但只剩 4：钳制到 4，返回 false
    Expect(!ledger.Charge(kGraph, 6.0), "余额不足时返回 false");
    Expect(ledger.spent(kGraph) == 9.0, "已扣的部分仍计入（动作确实发生了）");
    Expect(ledger.remaining(kGraph) == 0.0, "余额钳制到 0，不为负");

    Expect(!ledger.Charge(kGraph, 1.0), "耗尽后再扣返回 false");
    Expect(ledger.spent(kGraph) == 9.0, "耗尽后不再累加");
    Expect(ledger.search_budget_exhausted(), "该分量耗尽 → 搜索预算耗尽");
  }

  // --- 任一分量耗尽即整体耗尽 --------------------------------------------
  {
    k::Ledger ledger(MakeBudget());
    Expect(!ledger.search_budget_exhausted(), "初始未耗尽");
    // 把 kGraphOp 打满，其余分量仍充足
    for (int i = 0; i < 9; ++i) ledger.Charge(kGraph, 1.0);
    Expect(ledger.remaining(k::CostComponent::kWall) > 0.0, "其余分量仍有余额");
    Expect(ledger.search_budget_exhausted(),
           "任一分量耗尽即算耗尽（预算向量按分量比较）");
  }

  // --- 搜索预算与预留预算分离 --------------------------------------------
  {
    k::Ledger ledger(MakeBudget());
    for (int i = 0; i < 9; ++i) ledger.Charge(kGraph, 1.0);
    Expect(ledger.search_budget_exhausted(), "搜索预算已耗尽");
    Expect(ledger.reserved_remaining(kGraph) == 1.0,
           "搜索耗尽不影响预留余额");
    Expect(ledger.ChargeFinalization(kGraph, 1.0), "预留仍可扣（定稿付得起）");
    Expect(ledger.reserved_remaining(kGraph) == 0.0, "预留扣完");
    Expect(ledger.finalization_exhausted(), "预留耗尽被正确报告");

    // 反向：扣预留不应影响搜索余额
    k::Ledger ledger2(MakeBudget());
    ledger2.ChargeFinalization(kGraph, 1.0);
    Expect(ledger2.remaining(kGraph) == 9.0, "扣预留不影响搜索余额");
    Expect(ledger2.spent(kGraph) == 0.0, "预留消费不计入搜索消费");
  }

  // --- 终止性：ε > 0 保证有限步内耗尽 ------------------------------------
  {
    k::Ledger ledger(MakeBudget());
    // 每次申报 0（最坏情况），仍必须在有限步内耗尽。
    // 这是论文终止性论证的可执行形式：若 ε 失效，这个循环会跑到步数上限。
    int steps = 0;
    const int hard_cap = 1000;
    while (ledger.Charge(kGraph, 0.0) && steps < hard_cap) ++steps;
    Expect(steps == 9, "申报 0 成本时仍在 9 步内耗尽（ε 下界生效）");
    Expect(steps < hard_cap, "未触及硬上限，即终止性成立");
  }

  // --- 非法分量 ----------------------------------------------------------
  {
    k::Ledger ledger(MakeBudget());
    Expect(!ledger.Charge(k::CostComponent::kCount, 1.0),
           "哨兵 kCount 被拒（否则是数组越界写）");
    Expect(ledger.spent(k::CostComponent::kCount) == 0.0,
           "哨兵分量的 spent 返回 0 而不是越界读");
    double exported[k::kCostComponentCount] = {-1.0};
    ledger.ExportSpent(exported);
    Expect(exported[0] == 0.0, "ExportSpent 写出全部分量");
  }

  // --- params.h 的 ε 默认值满足终止性前提 --------------------------------
  {
    Expect(p::kMinChargeEpsilon > 0.0, "params.h 的 ε > 0（终止性前提）");
    Expect(p::kFinalizationReserveRatio >= 0.0 &&
               p::kFinalizationReserveRatio < 1.0,
           "params.h 的预留比例在 [0,1)");
  }

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
