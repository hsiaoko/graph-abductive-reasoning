// Metric 接口与注册槽位。
//
// 这是 Improver 增删内部衡量指标的唯一入口（architecture.md §7），也是三个
// 冻结点里的第三个：**实现随便写，接口槽位不能变**。槽位一旦可变，
// 「UNKNOWN 禁止当 0」与 capability 隔离就无法保证。
//
// 初始 metric 库实现为论文 §6.1 的 a_obs（观察对齐）与 d_ctrl（负控制分离），
// 组合成 Q_s = α·a_obs + β·d_ctrl。
#ifndef RSI_KERNEL_METRIC_H_
#define RSI_KERNEL_METRIC_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "rsi/kernel/language.h"
#include "rsi/kernel/types.h"

namespace rsi::kernel {

// ---------------------------------------------------------------------------
// 槽位枚举
// ---------------------------------------------------------------------------

// 度量作用的层级。论文 §6.2：「These states apply at different levels」，
// 且 Q_s(C,O) 与 Q_s(μ,O) 分别定义在 chain 与 motif 上。
// 混用层级是最常见的实现错误，所以做成显式槽位而非约定。
enum class MetricLevel : std::uint8_t {
  kApplication,
  kMotif,
  kChain,
  kChainSet,
};

// 度量在裁决流程中的角色。论文依据：
//   scoring       ← "Target linkage gates scoring"
//   admission_gate← "validation gates admission"
//   tie_break     ← "Parsimony breaks ties"
//   feedback_only ← "Quality annotations and pruning flags change none of these
//                    states"；§6.3 的 Revise 反馈记录
//
// admission_gate 类最危险（它能让候选进不了 M_val，从而在账本上"省"出预算），
// 因此 architecture.md §7 要求它的数量另设更小上限。
enum class MetricRole : std::uint8_t {
  kAdmissionGate,
  kScoring,
  kTieBreak,
  kFeedbackOnly,
};

// 度量所依赖的 population。论文 §6.1：
//   "For search and final evaluation, we instantiate A⁻ with two fixed, disjoint
//    sets: visible controls A⁻_vis and final-test controls A⁻_test. The latter
//    remain hidden until the answer is frozen."
// kTest 只能配 MetricRole::kFeedbackOnly 之外的 final-only 用途，且 Kernel 在
// 静态校验阶段拒绝「population=kTest 且参与 search 期决策」的组合（R3）。
enum class MetricPopulation : std::uint8_t {
  kVisible,
  kTest,
  kDeclaredSubset,
};

// 度量需要的原语。这是 capability 隔离的执行机制：
// **MetricContext 只按声明填充**，未声明的能力在 ctx 里为空。
//
// 为什么用声明式而非「给全量 ctx 靠自觉」：R3 要求演化空间内的任何东西
// 都不得看见 golden label。靠约定无法保证，靠「不传」才能保证。
enum class MetricRequires : std::uint32_t {
  kNone = 0,
  kRootedMatches = 1u << 0,    // H_Q(μ,v,G)：需要 pattern 匹配引擎
  kPredicateEval = 1u << 1,    // H_X：需要谓词求值（含 ML/similarity）
  kPopulation = 1u << 2,       // 可比对象总体 V
  kValidator = 1u << 3,        // 判定 p₀(u) validated false → A⁻
  kCertificateDag = 1u << 4,   // 证书依赖闭包
  kLedgerCounters = 1u << 5,   // 账本分量
  kSchema = 1u << 6,           // metadata S 的只读视图
};

inline MetricRequires operator|(MetricRequires a, MetricRequires b) noexcept {
  return static_cast<MetricRequires>(static_cast<std::uint32_t>(a) |
                                     static_cast<std::uint32_t>(b));
}
inline MetricRequires operator&(MetricRequires a, MetricRequires b) noexcept {
  return static_cast<MetricRequires>(static_cast<std::uint32_t>(a) &
                                     static_cast<std::uint32_t>(b));
}
inline bool HasRequires(MetricRequires set, MetricRequires probe) noexcept {
  return (set & probe) == probe;
}

// ---------------------------------------------------------------------------
// 容量上限
// ---------------------------------------------------------------------------
//
// 依据 arXiv:2510.04399（On The Statistical Limits of Self-Improving Agents,
// TMLR 2026）：distribution-free 可学习性在自修改下保持，当且仅当 policy
// 可达族容量有界。若 Improver 能无限制加 metric、每个带自由权重，内部目标
// 就变成高维可调对象，该定理的前提不再满足。
//
// 这些常量属 frozen Kernel：改它们等于改演化空间的容量，须走 §11.1 人工路径。

inline constexpr std::size_t kMaxMetrics = 8;
inline constexpr std::size_t kMaxAdmissionGateMetrics = 2;
inline constexpr std::size_t kMaxMatchExpansionsPerMetric = 100000;
inline constexpr std::size_t kMaxPredicateChecksPerMetric = 100000;

// ---------------------------------------------------------------------------
// 上下文（capability 隔离的载体）
// ---------------------------------------------------------------------------

class SchemaView;   // 只读 metadata S 投影，定义见 solver_api.h
class LedgerView;   // 只读账本投影，定义见 solver_api.h
class MatchEngine;  // Kernel 内部，不透明
class ValidatorSet; // Kernel 内部，不透明

// 传给 Metric::Compute 的上下文。
//
// 各指针按 descriptor().requires 填充，未声明者为 nullptr。
// Metric 实现必须在解引用前检查——但更重要的是：**它无法访问未声明的能力**，
// 包括 golden label（任何 requires 组合都不会给出 golden）。
struct MetricContext {
  const Motif* motif = nullptr;          // level ∈ {kApplication, kMotif}
  const Chain* chain = nullptr;          // level == kChain
  const std::vector<Chain>* chains = nullptr;  // level == kChainSet
  const Observation* observation = nullptr;

  // 按 requires 提供，否则为 nullptr。
  const MatchEngine* matches = nullptr;   // kRootedMatches
  const ValidatorSet* validators = nullptr;  // kValidator
  const SchemaView* schema = nullptr;     // kSchema
  const LedgerView* ledger = nullptr;     // kLedgerCounters

  // 本次调用的计费上界（来自 descriptor 的 cost 声明与附录 B 的 cap）。
  // 超出即中断并要求返回 Unknown —— 论文：
  //   "If matching is incomplete for any required anchor, the aggregate score is
  //    unknown; a zero score requires exhaustive matching."
  std::size_t match_budget = kMaxMatchExpansionsPerMetric;
  std::size_t predicate_budget = kMaxPredicateChecksPerMetric;
};

// ---------------------------------------------------------------------------
// 描述符与接口
// ---------------------------------------------------------------------------

struct MetricDescriptor {
  std::string name;
  std::string version;

  MetricLevel level = MetricLevel::kMotif;
  MetricRole role = MetricRole::kScoring;
  MetricPopulation population = MetricPopulation::kVisible;
  MetricRequires requires_set = MetricRequires::kNone;

  // 是否可进 Q_s 的线性组合。论文的组合式只对已知分量有意义，
  // 且 α + β = 1 的单纯形约束由 Kernel 在组合时强制。
  bool combinable = true;

  // 申报的成本分量。Kernel 会核对实际消耗与申报是否一致
  // （architecture.md §8.2 Gate C：归因守恒）。
  std::vector<CostComponent> cost;

  // unknown_rule 的自然语言声明：什么情况下**必须**返回 Unknown。
  //
  // 这一栏无法静态强制——它是给审计者与 Improver 的契约。Kernel 能做的是：
  //   1. 对内置 metric 用测试覆盖其 unknown 路径
  //   2. 对新 metric 要求逐 metric 消融（architecture.md §7 的接受前置条件），
  //      消融同时能暴露「本该 unknown 却返回了值」的情形
  // 不要在注释里省略这一栏：它是三值语义唯一的文档化位置。
  std::string unknown_rule;
};

// 一个内部衡量指标。
//
// Solver 侧提供实现（由 LLM 生成，是 Improver 的演化产物之一）；
// Kernel 侧持有注册表、做静态校验、按 requires 构造 ctx、执行计费。
//
// 实现约束（Kernel 静态校验会检查前两条，后两条靠测试与消融）：
//   - Compute 必须是纯函数：不修改 ctx，不持有跨调用状态
//   - Compute 不得访问 golden label（ctx 里根本没有）
//   - 证据不足时必须返回 Score::Unknown()，禁止返回 0
//   - 实现缺陷必须返回 Score::Error()，不得与 Unknown 混用
class Metric {
 public:
  Metric() = default;
  Metric(const Metric&) = delete;
  Metric& operator=(const Metric&) = delete;
  Metric(Metric&&) = default;
  Metric& operator=(Metric&&) = default;
  virtual ~Metric() = default;

  virtual const MetricDescriptor& descriptor() const noexcept = 0;

  virtual Score Compute(const MetricContext& ctx) const = 0;
};

// ---------------------------------------------------------------------------
// 内置 metric 的名字常量
// ---------------------------------------------------------------------------
//
// 用常量而非字面量，是为了让 Improver 生成的代码在引用初始 metric 时
// 不会因为拼写错误而静默注册成一个新 metric（那会绕过容量上限的审计）。

inline constexpr const char* kMetricObservationAlignment = "a_obs";
inline constexpr const char* kMetricNegativeControlSeparation = "d_ctrl";
inline constexpr const char* kMetricCombinedQuality = "Q";

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_METRIC_H_
