// MatchQuery 的 CPU 实现：rooted 同态匹配 + 论文四种谓词求值 + 预算截断。
//
// 为什么需要 CPU 后端：MatrixGraph 的 GARDeduce 是 GPU-only（core/task/ 下
// 所有 deduce 文件都在 gpu_task/），而合成小图与单元测试上 GPU 启动开销
// 占主导，且没有 GPU 时完全跑不了测试。MatchQuery 是接口，后端可插拔，
// 换后端不改上层（architecture.md §15.4）。
//
// 与 MatrixGraph 的分工：GARDeduce 已覆盖三种谓词、同态匹配与 cap 截断语义
// （kernel-api.md §7.1），但它是全量枚举、不 rooted、不接受 θ 部分绑定。
// 本类补齐 rooted 与 θ，GPU 后端将来复用同一套「枚举后按根分桶 + θ 后过滤」
// 的思路，只是枚举交给 GARDeduce::Run（head 传 -1）。
#ifndef RSI_KERNEL_MATCH_QUERY_CPU_H_
#define RSI_KERNEL_MATCH_QUERY_CPU_H_

#include <cstddef>
#include <span>

#include "rsi/kernel/graph.h"
#include "rsi/kernel/metric.h"

namespace rsi::kernel {

// 一次 rooted 匹配（完整 grounding）。
struct MatchHit {
  Binding grounding;
  // X 的条件部分（否定边原子 + 全部属性原子）是否全部为 kTrue。
  bool satisfies_x = false;
  // 是否有条件原子取 kUnknown（属性缺失）。
  //
  // 必须与 satisfies_x 分开：Ground 要把应用映射到论文的三态
  // （locally checked / refuted / unresolved），而「不满足」与「证据不可得」
  // 在计数层面都表现为不计入 n_X，只有一个 bool 时两者不可区分。
  // 论文对应用级的规定是「A false premise or invalid binding makes it refuted.
  // Unavailable evidence or an unfinished check leaves it unresolved」，
  // 两者后果不同：refuted 会触发依赖失效传播，unresolved 只是挂起。
  bool x_unknown = false;
};

struct EnumerationResult {
  std::vector<MatchHit> hits;        // 仅 collect == true 时填充
  std::size_t rooted_count = 0;      // n_Q
  std::size_t satisfying_count = 0;  // n_X
  MatchStatus status = MatchStatus::kBudgetExceeded;
  std::size_t expansions = 0;
  std::size_t predicate_checks = 0;
};

// rooted 同态枚举。CpuMatchQuery 与 Kernel 的 Ground 共用这一个实现。
//
// 为什么必须有这一个共享入口：Ground 要列出每个匹配的完整绑定以便逐个发证，
// 而 MatchQuery 只需要计数。两处各写一套枚举，就会重现谓词求值当时的漂移
// 风险——匹配阶段认为成立的绑定到发证阶段被判不成立，表现为 motif 能通过
// Ground 却永远拿不到证书，且日志里看不出两处判据不一致。
//
// collect == false 时不填充 hits，省掉每个匹配一次 Binding 拷贝。
// MatchQuery 走这条路，因为它只要计数。
EnumerationResult EnumerateRootedMatches(const Graph& graph,
                                         const Pattern& pattern,
                                         const Binding& theta, VertexId root,
                                         const MatchOptions& options,
                                         bool collect);

class CpuMatchQuery final : public MatchQuery {
 public:
  // graph 与 controls 的生命周期必须长于本对象。用引用而不是拷贝：
  // 全量图有 2.47M 顶点 / 16.98M 边，拷贝一份既慢又会让「改图」与
  // 「改查询」两个动作在数据上不可区分。
  //
  // MatchOptions 定义在 metric.h 而不是这里，因为 CPU 与 GPU 后端共用
  // 同一套上限语义；嵌套在本类里还会触发一个 C++ 限制（不能在定义
  // 嵌套类型的同一个类里用该类型做默认参数）。
  CpuMatchQuery(const Graph& graph, std::span<const VertexId> visible_controls,
                const MatchOptions& options = {});

  MatchPairCount CountRootedAndSatisfying(const Motif& motif,
                                          VertexId root) const override;

  std::span<const VertexId> visible_controls() const override {
    return controls_;
  }

  // 枚举过程中实际消耗的扩展次数与谓词检查次数。
  //
  // 暴露这两个量不是为了给 metric 用（MetricContext 里没有预算字段，
  // 强制执行在 Kernel 内部），而是为了 Gate C 的成本归因守恒检查：
  // 账本上记的 kGraphOp 与 kPredicateEval 必须能对上这里的实际计数，
  // 否则就是 GARAgent 那次 score_wall 漏计 HDC encode 的重演。
  std::size_t last_expansions() const noexcept { return last_expansions_; }
  std::size_t last_predicate_checks() const noexcept {
    return last_predicate_checks_;
  }

 private:
  const Graph& graph_;
  std::span<const VertexId> controls_;
  MatchOptions options_;

  // mutable 只为了让 const 的查询方法能回报上一次的实际消耗。
  // 它不影响查询结果，因此不破坏「Compute 是纯函数」的语义。
  mutable std::size_t last_expansions_ = 0;
  mutable std::size_t last_predicate_checks_ = 0;
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_MATCH_QUERY_CPU_H_
