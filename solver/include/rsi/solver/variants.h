// G1 的 Solver 变体族与注册表。
//
// 变体按名字取，driver 不写散落的 if/else：加一个变体只需在这里加一个类
// 并注册一次，run_cases / run_g1 与 Kernel 一行不改。
//
// ⚠ 变体覆盖 architecture.md §14.1 列出的五个可演化面中的**两个**。
// 这不是偷懒，是当前系统能力的硬边界，必须写清楚，否则 G1 的结论会被
// 读成「整个 Solver 空间都测过了」：
//
//   ✅ beam 宽度与质量阈值   → beam_cap / dedup_by_head
//   ✅ 提议通道的优先级      → max_templates（**只覆盖单通道内部的选择与
//                              顺序**；通道之间的取舍需要 local mining 与
//                              多套模板缓存，两者都还没有）
//   ❌ objection 的排序      → 需要 objection 构造与 Check 的实际使用，
//                              Solver 侧一行都还没有
//   ❌ 攻防预算切分 Q⁺/Q⁻    → 同上，Q⁻ 不存在
//   ❌ 模板缓存的复用策略    → 需要跨案/跨轮的状态，单次 Run 拿不到
//
// 因此 G1 若通过，它证明的是「**这两个轴**上存在可爬的坡度」，
// 不是「Solver 空间存在坡度」。另外三个轴要在 objection 与多通道落地后重测。
#ifndef RSI_SOLVER_VARIANTS_H_
#define RSI_SOLVER_VARIANTS_H_

#include <memory>
#include <string>
#include <vector>

#include "rsi/kernel/solver_api.h"
#include "rsi/solver/policy_solver.h"

namespace rsi::solver {

// --- 变体：每个都是 PolicySolver 的衍生类，只固定自己的 Policy ------------
//
// 刻意做成**不同的类**而不是同一个类的不同实例：
// identity() 要能区分它们（provenance 与缓存 key 都按 solver_version 索引），
// 而类型不同让「driver 拿到了哪个变体」在编译期就是确定的。

// 基线低点：全部模板、不限 beam、不去重。即 v0 的策略，另起一个名字
// 以便在报告里与「v0 夹具」区分——两者行为相同，但角色不同：
// v0 是诊断参照，all 是 G1 的一个变体。
class VariantAll final : public PolicySolver {
 public:
  VariantAll() : PolicySolver("all", Policy{}) {}
};

// beam 宽度轴：每个 anchor 只保留前 4 条链。
// 4 与 params::kBeamWidth 对齐，那是 Instance 声明的 b_m 初值。
class VariantBeam4 final : public PolicySolver {
 public:
  VariantBeam4() : PolicySolver("beam4", [] {
    Policy p;
    p.beam_cap = 4;
    return p;
  }()) {}
};

// beam 宽度轴的极端：每个 anchor 只留 1 条。
// 这是「只提一个假设就交卷」，precision 应当最高、recall 最低。
class VariantBeam1 final : public PolicySolver {
 public:
  VariantBeam1() : PolicySolver("beam1", [] {
    Policy p;
    p.beam_cap = 1;
    return p;
  }()) {}
};

// 攻过生成：按 head 三元组去重，同一个结论只留一条链。
// 基线实测 path_precision 仅 0.1099，单案最多 62 条链。
class VariantDedup final : public PolicySolver {
 public:
  VariantDedup() : PolicySolver("dedup", [] {
    Policy p;
    p.dedup_by_head = true;
    return p;
  }()) {}
};

// 提议选择轴：只用 guidance 返回的第 1 条模板。
class VariantFirstTemplate final : public PolicySolver {
 public:
  VariantFirstTemplate() : PolicySolver("first_template", [] {
    Policy p;
    p.max_templates = 1;
    return p;
  }()) {}
};

// 提议选择轴的另一端：只用前 3 条模板。
// 与 first_template / all 一起构成「提议数量」的三点梯度。
class VariantFirst3Templates final : public PolicySolver {
 public:
  VariantFirst3Templates() : PolicySolver("first3_templates", [] {
    Policy p;
    p.max_templates = 3;
    return p;
  }()) {}
};

// **G3 的负对照**：禁用全部提议通道。
//
// 它必须恒产出空答案、恒得 0 分。architecture.md §14.1 对 G3 的要求是
// 「一个已知无效的 Solver 走完整选择流程，必须被判为不改进。
// 若被判为改进，说明检验流程本身失效，G1 与 G2 的结论全部作废」。
// 因此它同时进 G1 的变体集（贡献 V_b 的下界）与 G3 的选择流程。
class VariantNoGuidance final : public PolicySolver {
 public:
  VariantNoGuidance() : PolicySolver("no_guidance", [] {
    Policy p;
    p.use_guidance = false;
    return p;
  }()) {}
};

// --- 注册表 ---------------------------------------------------------------

// 按名字创建变体。找不到返回 nullptr，不做猜测式 fallback——
// 猜错变体名会让「跑了 beam1」静默变成「跑了 all」，
// 而两者分数不同，报告里看不出区别。
std::unique_ptr<kernel::SolverBase> CreateVariant(const std::string& name);

// 全部变体名，按注册顺序。顺序对复现有意义：报告按它排列，
// 而 G1 的判据是跨变体的方差，顺序变了会让「哪一列是哪个变体」错位。
std::vector<std::string> VariantNames();

}  // namespace rsi::solver

#endif  // RSI_SOLVER_VARIANTS_H_
