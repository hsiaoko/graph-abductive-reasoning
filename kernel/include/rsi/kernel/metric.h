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
#include <span>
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
//
// kTest 的度量只在答案冻结后由 finalization 路径调用（论文：「The final-test
// evaluator computes Q_test only after finalization and synthesis freeze the
// answer」），不参与 search 期的任何决策。因此 Kernel 静态校验**拒绝**
// population == kTest 且 role ∈ {kAdmissionGate, kScoring, kTieBreak} 的组合
// ——那三种 role 都会在 search 期影响取舍，等于让 test 回流（违反 R3）。
enum class MetricPopulation : std::uint8_t {
  kVisible,
  kTest,
  kDeclaredSubset,
};

// 度量需要的原语。这是 capability 隔离的执行机制：
// **MetricContext 只按声明填充**，未声明的能力在 ctx 里为 nullptr。
//
// 为什么用声明式而非「给全量 ctx 靠自觉」：R3 要求演化空间内的任何东西
// 都不得看见 golden label。靠约定无法保证，靠「不传」才能保证。
//
// 每个 flag 恰好对应 MetricContext 的一个成员。此前有 7 个 flag 而 ctx 只能
// 兑现 4 类，多出的 3 个（谓词求值、validator、证书 DAG）指向不存在的能力，
// 声明它们等于给 Improver 一份写不出实现的契约。
enum class MetricRequires : std::uint32_t {
  kNone = 0,
  kMatchQuery = 1u << 0,     // MatchQuery：rooted 匹配计数 + 可见负控制
  kLedgerCounters = 1u << 1,  // LedgerView：账本分量
  kSchema = 1u << 2,         // SchemaView：metadata S 的只读投影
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

// 下面两个上限在 MatchQuery 的 Kernel 实现内部执行，超支时以
// MatchCount::exhaustive == false 表达，metric 无从绕过。
// 对应论文附录 B：「We cap rooted-match expansions and predicate checks at XX.
// If matching is incomplete, the score is unknown; no partial-match estimate is
// substituted.」
inline constexpr std::size_t kMaxMatchExpansionsPerMetric = 100000;
inline constexpr std::size_t kMaxPredicateChecksPerMetric = 100000;

// ---------------------------------------------------------------------------
// 上下文（capability 隔离的载体）
// ---------------------------------------------------------------------------

class SchemaView;  // 只读 metadata S 投影，定义见 solver_api.h
class LedgerView;  // 只读账本投影，定义见 solver_api.h

// 一次 rooted 匹配查询的结果。
//
// exhaustive 与 count 绑在同一个返回值里，而不是做成 MatchQuery 的一个状态位：
// 论文附录 B 要求「a zero score requires exhaustive matching」，即
// count == 0 只有在穷尽匹配后才是一个真值，否则必须是 unknown。
// 把两者分开会让 metric 有机会读到 count 而忘了检查穷尽性——那正是
// 「unknown 被当成 0」这条禁令要防的失败形态。
//
// 三种状态必须分开，因为它们对 metric 的含义相同、对诊断的含义完全不同：
//   kComplete       穷尽枚举，count 是真值
//   kBudgetExceeded 命中 cap，count 只是下界
//   kUnevaluable    含无法求值的谓词（例如未在 registry 里的 ML 模型），
//                   count 无意义
// 后两者都要求 metric 返回 Unknown（论文附录 B：「If matching is incomplete,
// the score is unknown; no partial-match estimate is substituted」）。
// 但前者调大 cap 或换更省的枚举顺序就能解决，后者是能力缺失、调 cap 无用。
// 混成一个 bool 会让这两类问题在日志里长得一样，从而被误诊。
enum class MatchStatus : std::uint8_t {
  kComplete,
  kBudgetExceeded,
  kUnevaluable,
};

struct MatchCount {
  std::size_t count = 0;
  // 默认取非 kComplete，即安全侧：忘了设 status 的后果是分数变 Unknown，
  // 而不是把一个不完整的计数当成真值。
  MatchStatus status = MatchStatus::kBudgetExceeded;

  bool exhaustive() const noexcept { return status == MatchStatus::kComplete; }
};

// Kernel 暴露给 Metric 的窄查询接口。
//
// 只给计数与 population，不给匹配引擎本身。这样做的取舍要说清楚：
//   得到 —— metric 无法触发未计费的匹配；穷尽性与预算截断由 Kernel 单方判定，
//           metric 拿不到「假装穷尽」的机会
//   付出 —— 需要新图查询原语的 metric 必须改 Kernel（走 architecture.md §11.1
//           的人工审计路径）。这是刻意的：新原语改变了「什么可计算」，
//           属可信基变更，不该由演化产出。
//
// 论文的两个初始度量都能用它写出来：
//   a_obs(μ,v,G) = t_Q² · c_X，其中 t_Q = n_Q/(n_Q+1)、c_X = n_X/n_Q
//                  ← CountRooted 给 n_Q，CountSatisfyingAntecedent 给 n_X
//   d_ctrl = 1 − m_N，m_N = 至少有一个满足 X 的匹配的负控制占比
//                  ← visible_controls 给 A⁻_vis，对每个 u 调 CountSatisfyingAntecedent
//
// d_ctrl 需要「移除 θ 里的 root 绑定、其余绑定不变」后以 u 为根重算。
// 这不需要新接口：调用方构造一个 θ 去掉 root 绑定的 Motif 传进来即可。
// 匹配后端的预算上限。放在接口旁边而不是某个实现里，因为 CPU 与 GPU 后端
// 需要同一套上限语义，且这两个值直接决定 MatchCount::status 何时变成
// kBudgetExceeded —— 那是 metric 返回 Unknown 的触发条件，属接口语义。
struct MatchOptions {
  std::size_t max_expansions = kMaxMatchExpansionsPerMetric;
  std::size_t max_predicate_checks = kMaxPredicateChecksPerMetric;
};

// 一次枚举同时得到 n_Q 与 n_X。
struct MatchPairCount {
  MatchCount rooted;      // n_Q(μ,root,G)，论文 §6.1 的 |H_Q|
  MatchCount satisfying;  // n_X(μ,root,G)，论文 §6.1 的 |H_X|
};

class MatchQuery {
 public:
  virtual ~MatchQuery() = default;

  // rooted 于 root、且与 μ.θ 在所有已绑定变量上一致的模式匹配计数。
  //
  // 为什么一次返回两个而不是分成 CountRooted 与 CountSatisfyingAntecedent：
  // H_X 是 H_Q 的子集，求它必须先把 H_Q 枚举出来。分成两个方法会让
  // a_obs 对每个 anchor 把同一套枚举跑两遍，而在 2.47M 顶点的图上
  // 这是主要成本。合成一次调用后，只需要 n_Q 的 metric 也不会更贵，
  // 因为 n_X 的判定就发生在枚举每个匹配的那一刻。
  //
  // root 参数覆盖 μ.θ 中对 root 变量的绑定（若存在）。论文的 d_ctrl 需要
  // 「移除 θ 里的 root 绑定、其余绑定不变」后以负控制 u 为根重算，
  // 调用方构造那样的 motif 传进来即可，不需要额外接口。
  virtual MatchPairCount CountRootedAndSatisfying(const Motif& motif,
                                                  VertexId root) const = 0;

  // A⁻_vis。Kernel 已用 validator 筛过（p₀(u) is validated false），
  // 且与 A⁻_test 保证 disjoint。**永不返回 A⁻_test。**
  //
  // 论文 §6.1：「A missing target label alone does not make an object a
  // negative control」，因此筛选是 Kernel 的职责，metric 拿到的已是合法 A⁻。
  // 返回空 span 表示该实例无可见负控制 → d_ctrl 必须为 Unknown。
  virtual std::span<const VertexId> visible_controls() const = 0;
};

// 传给 Metric::Compute 的上下文。
//
// 各指针按 descriptor().requires_set 填充，未声明者为 nullptr。
// Metric 实现必须在解引用前检查——但更重要的是：**它无法访问未声明的能力**，
// 包括 golden label 与 A⁻_test（任何 requires 组合都不会给出它们）。
//
// 不含预算字段：匹配与谓词的预算截断由 Kernel 在 MatchQuery 实现内部执行，
// 超支时以 exhaustive == false 表达。让 metric 自己看预算自我约束会把
// 强制执行变成自觉执行，而 exhaustive 已经是同一个信息的可信版本。
struct MetricContext {
  const Motif* motif = nullptr;                // level ∈ {kApplication, kMotif}
  const Chain* chain = nullptr;                // level == kChain
  const std::vector<Chain>* chains = nullptr;  // level == kChainSet
  const Observation* observation = nullptr;

  const MatchQuery* matches = nullptr;  // kMatchQuery
  const LedgerView* ledger = nullptr;   // kLedgerCounters
  const SchemaView* schema = nullptr;   // kSchema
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
