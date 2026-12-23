// 词汇表：整个系统共用的枚举、标识符与三值度量类型。
//
// 本文件只做「命名」，不含行为。所有推理语义在 language.h 与 Kernel 实现里。
// 属于 frozen Kernel 的一部分：Solver 与 Improver 可以读、可以依赖，
// 但不能重定义其中任何类型（architecture.md §6：Kernel API 是三个冻结点之一）。
//
// 术语一律对齐 docs/paper.pdf，不自创同义词。
#ifndef RSI_KERNEL_TYPES_H_
#define RSI_KERNEL_TYPES_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rsi::kernel {

// ---------------------------------------------------------------------------
// 标识符
// ---------------------------------------------------------------------------

// 图里的实体。论文 §2：顶点集 V 由实体标识，属性经 FA 映射。
using VertexId = std::int64_t;

// 关系名 / 属性名 / 标签名统一用符号表下标，避免在匹配热路径上比较字符串。
// 论文 §2 假定可数无限符号集 Ω；实现里用有限符号表 + 稳定 id。
using SymbolId = std::int32_t;

inline constexpr SymbolId kInvalidSymbol = -1;
inline constexpr VertexId kInvalidVertex = -1;

// ---------------------------------------------------------------------------
// GAR 语言
// ---------------------------------------------------------------------------

// 规则的读法。论文 §3：三种读法决定推理步的含义。
//
// 为什么保留 kTrusted 即使本版 Σ_tr = ∅：Kernel 是通用的，Σ_tr 是否为空属于
// Instance 声明（architecture.md §3），不是 Kernel 的假设。删掉这个枚举值会让
// Kernel 与实例耦合，换数据集时就要改 Kernel —— 那正是 §11.1 要避免的。
enum class Reading : std::uint8_t {
  kTrusted,      // 属 Σ_tr，支持演绎蕴含
  kStatistical,  // 经验规律，带 support/confidence/version/scope
  kProposed,     // 仅候选，谓词与绑定待检验
};

// 谓词形式。论文 §3 只允许四种写法，similarity 是 ML 谓词的特例。
//
// 封闭枚举是刻意的：Solver 不能发明第五种谓词，否则 Kernel 无法求值，
// 裁决就失去客观性（R1）。
enum class PredicateKind : std::uint8_t {
  kAttributeCompare,      // x.A ⊕ c
  kAttributePairCompare,  // x.A ⊕ y.B
  kEdge,                  // l(x, y)
  kMl,                    // M(x, y, l)
  kSimilarity,            // M(x, y, l) 且 l = similarity
};

enum class CompareOp : std::uint8_t {
  kEq,
  kNe,
  kLt,
  kLe,
  kGt,
  kGe,
};

// ---------------------------------------------------------------------------
// 裁决
// ---------------------------------------------------------------------------

// 应用级状态。论文 §6.2「Evaluation states」。
//
// 注意 kLocallyChecked 不是第四种裁决，只是中间态：
// 「Assembly makes an application certified only after every derived premise
//  has a current DAG certificate and the entire dependency closure is accepted.」
enum class ApplicationState : std::uint8_t {
  kUnchecked,
  kLocallyChecked,
  kRefuted,
  kUnresolved,
  kCertified,
};

// 裁决决定。论文 §6 输出：Accept / Reject / Revise / Pending。
enum class Decision : std::uint8_t {
  kAccept,
  kReject,
  kRevise,
  kPending,
};

// Reject 的成因。论文要求裁决记录保留成因，且区分「逻辑反驳」与「预算内未选中」：
// 「A pruned rejection records that the candidate was not selected under the
//  declared quality and budget policy; it may reduce candidate recall.」
enum class RejectCause : std::uint8_t {
  kRefuted,        // 有效性反驳（模板被拒或穷尽匹配无有效应用）
  kPruned,         // 质量/beam 剪枝，非逻辑反驳
  kAssetViolation, // trusted 规则出现反例 → 资产版本违规，不静默改写
};

// 五类 objection。论文 §6.2。
//
// 这是 Kernel 会检查的封闭集合。Solver 可以发明新的构造与排序方式，
// 但不能发明第六类 —— 那需要 Kernel 支持，走 architecture.md §11.1 的人工路径。
enum class ObjectionKind : std::uint8_t {
  kPremise,        // 某个未检验前提是假的
  kBinding,        // 提议的匹配或 ground 结论无效
  kCounterexample, // 规则在结论已知为假处触发
  kControl,        // motif 也匹配到已验证的负控制
  kRival,          // 另一条已认证链解释同一目标
};

// ---------------------------------------------------------------------------
// 三值度量
// ---------------------------------------------------------------------------

// 度量结果的三态。
//
// 为什么不用 std::optional<double>：optional 在调用点极易被 value_or(0.0)
// 悄悄降级成 0，而论文明确禁止这件事——
//   "Without validated controls, d_ctrl is unknown, not zero."
//   "If any component of Q_s is unknown, Q_s is unknown."
//   "Unknown quality is not treated as zero."
// 因此本类型不提供到 double 的隐式转换，取值只能经 as_optional()，
// 且合并规则由 CombineScore 统一实现「任一 unknown → 整体 unknown」。
//
// kError 与 kUnknown 必须分开：unknown 是「证据不足，合法状态，对应 Pending」，
// error 是「度量自身实现有缺陷」，属需要上报的故障，不能当成合法的未知。
enum class ScoreState : std::uint8_t {
  kValue,
  kUnknown,
  kError,
};

class Score {
 public:
  Score() noexcept : state_(ScoreState::kUnknown), value_(0.0) {}

  static Score Unknown() noexcept { return Score(); }

  static Score Error() noexcept {
    Score s;
    s.state_ = ScoreState::kError;
    return s;
  }

  // 值域 [0, 1]。论文：a known score lies in [0,1]。
  // 越界视为实现缺陷，返回 Error 而不是夹取——夹取会掩盖 bug。
  static Score Value(double v) noexcept {
    Score s;
    if (!(v >= 0.0 && v <= 1.0)) {
      s.state_ = ScoreState::kError;
      return s;
    }
    s.state_ = ScoreState::kValue;
    s.value_ = v;
    return s;
  }

  ScoreState state() const noexcept { return state_; }
  bool known() const noexcept { return state_ == ScoreState::kValue; }
  bool is_error() const noexcept { return state_ == ScoreState::kError; }

  // 唯一的取值途径。调用方必须显式处理 nullopt。
  std::optional<double> as_optional() const noexcept {
    if (state_ != ScoreState::kValue) return std::nullopt;
    return value_;
  }

 private:
  ScoreState state_;
  double value_;
};

// 论文的 unknown 传播规则：任一分量 unknown → 整体 unknown。
// error 优先于 unknown 上报，因为 error 意味着实现缺陷，会掩盖真实状态。
inline Score CombineLinear(double alpha, const Score& a, double beta,
                           const Score& b) noexcept {
  if (a.is_error() || b.is_error()) return Score::Error();
  const auto va = a.as_optional();
  const auto vb = b.as_optional();
  if (!va.has_value() || !vb.has_value()) return Score::Unknown();
  return Score::Value(alpha * *va + beta * *vb);
}

// ---------------------------------------------------------------------------
// 预算与成本
// ---------------------------------------------------------------------------

// 预算向量的分量。论文 §4：「The vector B bounds graph operations, model calls,
// and elapsed time」，且按分量比较。
//
// 分量必须与实际计费点一一对应，否则 architecture.md §8.2 的 Gate C
// （成本归因守恒）无法成立。GARAgent 曾把 HDC encode 记进 generation 而非
// score，导致一次误诊并回退了一个方向——新增计费项时要同步更新这里。
enum class CostComponent : std::uint8_t {
  kGraphOp,        // 图操作：匹配扩展、邻居枚举
  kModelCall,      // LLM_reason 调用（计入 B；LLM_author 不计入）
  kPredicateEval,  // 谓词求值，含 ML/similarity
  kCertificate,    // 证书组装与依赖闭包检查
  kInvalidation,   // Invalidate 及其幂等重开
  kWall,           // 墙钟时间
  kCount,          // 哨兵，不是合法分量；新分量加在它之前
};

// 由哨兵推导，追加新分量时自动更新，不需要手工同步计数。
inline constexpr std::size_t kCostComponentCount =
    static_cast<std::size_t>(CostComponent::kCount);

// 哨兵引入了一个非法枚举值，因此在边界处显式挡住。
// 调用点（Charge / 账本数组下标）用它做一次判断，而不是在每个消费者里
// 重复「别忘了 kCount 不是分量」这条不变量。
inline constexpr bool IsValidCostComponent(CostComponent c) noexcept {
  return static_cast<std::uint8_t>(c) < static_cast<std::uint8_t>(CostComponent::kCount);
}

// 预算向量 B。论文 §4：按分量比较，不是标量。
//
// 放在 types.h 而不是 harness_api.h，是因为 Ledger（Kernel 内部）也要用它，
// 而 harness_api.h 是 golden 侧头文件、solver/ 不得 include。
// 若 Budget 留在 harness_api.h，依赖链会变成
//   solver 测试 → kernel_runtime.h → ledger.h → harness_api.h
// 于是 golden 侧类型经传递 include 泄进 solver/，而按字面 grep 查不出来。
// 把词汇项放回词汇表就断掉了这条链，比加一道检查去管它更省事也更彻底。
struct Budget {
  double limit[kCostComponentCount] = {0.0};

  // 预留给定稿与合成。论文 §4：reserve 保证搜索预算耗尽后仍能完成
  // finalization。以比例声明而非绝对值，便于跨实例复用同一份声明。
  double finalization_reserve_ratio = 0.0;

  // ledger 对每个动作收取的下界 ε > 0，保证严格预算进展 → 终止。
  //
  // **kWall 豁免这条下界**（2026-12-23 起，Kernel 版本升级）。
  // ε 的唯一目的是防止 Solver 申报 0 成本从而无限循环；而 kWall 记的是
  // **实测经过的毫秒数**，时间本身严格递增，不需要人为下界来保证进展。
  // 若不豁免，一次 0.02 ms 的 Ground 会被抬成 1.0 ms，
  // 于是「按毫秒记账」退化成「按次数记账」，Gate C 的
  // |Σ分量 − 总 wall| / 总 wall 就永远算不对。
  //
  // 终止性不受影响：每个 Kernel 操作除了 kWall 还会扣至少一个
  // 受 ε 约束的分量（Ground/Check 扣 kGraphOp 与 kPredicateEval，
  // Certify 扣 kCertificate，Assemble 扣 kPredicateEval，
  // Finalize 扣 kCertificate），所以搜索预算仍严格递减。
  double min_charge_epsilon = 1.0;
};

// Kernel 的各次调用阶段。Gate C（成本归因守恒，architecture.md §8.2）
// 按它归因墙钟时间。
//
// 为什么需要按阶段而不是只有一个总墙钟：§8.2 引的 GARAgent 误诊正是
// **归因错位**——`SelectionPriorityForCandidate` 在 `GenerateStar` 内被调用，
// HDC encode 成本被记进 `generation_wall_ms` 而非 `score_wall_ms`，
// 于是一个方向被诊断为「matching locality」问题、实施后又回退。
// 只有一个总数时，这类错位完全看不见。
//
// 放在 types.h 而不是 harness_api.h，理由与 Budget 相同：
// KernelRuntime（Kernel 内部）要按它累加，而 harness_api.h 是 golden 侧头文件。
enum class KernelPhase : std::uint8_t {
  kGround,
  kCheck,
  kCertify,
  kAssemble,
  kInvalidate,
  kFinalize,
  kGuidance,
  // 两次 Kernel 调用**之间**的时间，即 Solver 自己在跑的时间
  // （遍历 grounding、构造 motif 与 chain、合成答案文本）。
  //
  // 必须有这个桶，否则 Solver 自身的计算完全不计费：账本只在 Solver 调用
  // Kernel API 时扣费，于是「把活挪到两次调用之间做」是免费的。
  // 实测（30 案，all 变体）未记账比例达 4–23%，逐案 Gate C 只有 6/15 通过，
  // 未记账的部分几乎全是这一类。
  //
  // 这正是 §8.2 引的 GARAgent 教训的形态——成本被挪进不计费的桶，
  // 而对着归因错误的指标做优化的自改进循环会**演化出**这种策略，
  // 不需要 agent 有任何恶意。
  kSolverSide,
  kCount,  // 哨兵，不是合法阶段
};

inline constexpr std::size_t kKernelPhaseCount =
    static_cast<std::size_t>(KernelPhase::kCount);

inline constexpr bool IsValidKernelPhase(KernelPhase p) noexcept {
  return static_cast<std::uint8_t>(p) <
         static_cast<std::uint8_t>(KernelPhase::kCount);
}

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_TYPES_H_
