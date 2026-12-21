#include "rsi/kernel/match_query_cpu.h"

#include <string>
#include <vector>

#include "rsi/kernel/predicate.h"

namespace rsi::kernel {
namespace {

// 一次 rooted 枚举的全部状态。
//
// 谓词求值不在此处实现，统一走 predicate.h，与 CertificateStore 共用同一套
// 三值语义。两份判据漂移的后果是静默的：匹配阶段认为成立的绑定到证书阶段
// 被判为不成立，表现为 motif 能通过 Ground 却永远拿不到证书。
struct Enumerator {
  const Graph& graph;
  const Pattern& pattern;
  std::size_t max_expansions;
  std::size_t max_predicate_checks;

  std::size_t n_vars = 0;
  std::vector<VertexId> assign;
  std::vector<char> bound;
  std::vector<int> order;
  // var_edge_atoms[v] = 涉及变量 v 的边原子在 antecedent 里的下标。
  std::vector<std::vector<std::size_t>> var_edge_atoms;

  std::size_t expansions = 0;
  std::size_t checks = 0;
  MatchStatus status = MatchStatus::kComplete;
  std::size_t n_q = 0;
  std::size_t n_x = 0;
  bool aborted = false;

  // collect == true 时把每个 rooted 匹配连同其 X 是否成立一起收下来。
  // Ground 需要完整绑定才能逐个发证；MatchQuery 只要计数，走 false 省掉
  // 每个匹配一次 Binding 拷贝。
  bool collect = false;
  std::vector<MatchHit> hits;

  Enumerator(const Graph& g, const Pattern& p, std::size_t max_exp,
             std::size_t max_checks)
      : graph(g),
        pattern(p),
        max_expansions(max_exp),
        max_predicate_checks(max_checks) {}

  Binding CurrentBinding() const {
    Binding b;
    b.entries.reserve(n_vars);
    for (std::size_t v = 0; v < n_vars; ++v) {
      if (bound[v]) {
        b.entries.emplace_back(static_cast<std::int32_t>(v), assign[v]);
      }
    }
    return b;
  }

  void Abort(MatchStatus s) {
    status = s;
    aborted = true;
  }

  bool BudgetOk() {
    if (expansions > max_expansions || checks > max_predicate_checks) {
      Abort(MatchStatus::kBudgetExceeded);
      return false;
    }
    return true;
  }

  SymbolId TypeOf(std::size_t v) const {
    if (v < pattern.var_types.size()) return pattern.var_types[v];
    return kInvalidSymbol;
  }

  bool TypeOk(std::size_t v, VertexId cand) const {
    const SymbolId want = TypeOf(v);
    if (want == kInvalidSymbol) return true;
    return graph.vertex_label(cand) == want;
  }

  // --- 准备阶段：校验模式、建索引 ---------------------------------------

  // 返回 false 时 status 已被设为 kUnevaluable，调用方应直接返回。
  bool Prepare() {
    n_vars = pattern.query_vars.size();
    if (n_vars == 0) {
      Abort(MatchStatus::kUnevaluable);
      return false;
    }
    // var_types 允许为空（表示全部不受类型约束），但一旦给出就必须等长。
    // 半长的 var_types 会让「下标越界」被静默当成「无约束」，
    // 那会把一个建模错误变成一次错误但看起来正常的匹配。
    if (!pattern.var_types.empty() && pattern.var_types.size() != n_vars) {
      Abort(MatchStatus::kUnevaluable);
      return false;
    }
    if (pattern.root_var < 0 ||
        static_cast<std::size_t>(pattern.root_var) >= n_vars) {
      Abort(MatchStatus::kUnevaluable);
      return false;
    }

    assign.assign(n_vars, kInvalidVertex);
    bound.assign(n_vars, 0);
    var_edge_atoms.assign(n_vars, {});

    for (std::size_t i = 0; i < pattern.antecedent.size(); ++i) {
      const Atom& atom = pattern.antecedent[i];
      if (const auto* e = std::get_if<EdgePredicate>(&atom.body)) {
        if (!VarOk(e->var_src) || !VarOk(e->var_dst)) {
          Abort(MatchStatus::kUnevaluable);
          return false;
        }
        var_edge_atoms[static_cast<std::size_t>(e->var_src)].push_back(i);
        if (e->var_dst != e->var_src) {
          var_edge_atoms[static_cast<std::size_t>(e->var_dst)].push_back(i);
        }
        continue;
      }
      // 非边原子：先查变量下标，再查该原子在本图上是否可求值。
      //
      // 不可求值一律 kUnevaluable，绝不当成 false。当成 false 会让 n_X 偏低、
      // d_ctrl 偏高、a_obs 偏低，全部不报错（见 predicate.h 的 AtomEvaluable）。
      // 这一条覆盖 ML 谓词、未声明属性列、类别属性上的序比较、常量无法解析。
      if (!AtomVarsOk(atom) || !AtomEvaluable(graph, atom)) {
        Abort(MatchStatus::kUnevaluable);
        return false;
      }
    }
    return true;
  }

  bool VarOk(int v) const {
    return v >= 0 && static_cast<std::size_t>(v) < n_vars;
  }

  // 原子引用的变量下标必须都在范围内。
  // 越界下标若不拦，会在 assign[] 上越界读写——那是不报错的内存错误，
  // 而不是一个可诊断的 kUnevaluable。
  bool AtomVarsOk(const Atom& atom) const {
    if (const auto* a = std::get_if<AttributeCompare>(&atom.body)) {
      return VarOk(a->var_x);
    }
    if (const auto* p = std::get_if<AttributePairCompare>(&atom.body)) {
      return VarOk(p->var_x) && VarOk(p->var_y);
    }
    if (const auto* m = std::get_if<MlPredicate>(&atom.body)) {
      return VarOk(m->var_x) && VarOk(m->var_y);
    }
    return true;  // EdgePredicate 已在上面的分支里查过
  }

  // --- 播种与变量排序 ---------------------------------------------------

  bool Seed(const Binding& theta, VertexId root) {
    const auto rv = static_cast<std::size_t>(pattern.root_var);
    if (root < 0 || static_cast<std::size_t>(root) >= graph.vertex_count()) {
      Abort(MatchStatus::kUnevaluable);
      return false;
    }
    // root 参数覆盖 θ 中对 root 变量的绑定。论文的 d_ctrl 需要
    // 「移除 θ 里的 root 绑定、其余不变」后以负控制为根重算，
    // 覆盖语义让调用方不必构造两份 motif。
    assign[rv] = root;
    bound[rv] = 1;

    for (const auto& [var, vertex] : theta.entries) {
      if (!VarOk(var)) {
        Abort(MatchStatus::kUnevaluable);
        return false;
      }
      const auto vi = static_cast<std::size_t>(var);
      if (vertex < 0 ||
          static_cast<std::size_t>(vertex) >= graph.vertex_count()) {
        Abort(MatchStatus::kUnevaluable);
        return false;
      }
      // 已播种的 root 不被 θ 覆盖；若 θ 给了不同的顶点，那是矛盾输入。
      if (bound[vi] && assign[vi] != vertex) {
        Abort(MatchStatus::kUnevaluable);
        return false;
      }
      assign[vi] = vertex;
      bound[vi] = 1;
    }
    return true;
  }

  // 播种后立即检查所有「两端都已确定」的正边原子。
  //
  // 为什么必须单独做这一步：递归里的 Consistent 只在某个变量被赋值的时刻
  // 检查经过它的原子。两端都由 root 或 θ 预先绑定的原子没有这个时刻，
  // 于是永远不会被检查——自环与 θ 绑定的边会被无条件当成成立。
  // 这是个静默漏洞：n_Q 会偏高，而且不报错。
  bool VerifySeedTopology() {
    for (const Atom& atom : pattern.antecedent) {
      if (atom.negated) continue;  // 否定边原子是条件，不是拓扑
      const auto* e = std::get_if<EdgePredicate>(&atom.body);
      if (e == nullptr) continue;
      const std::size_t sv = static_cast<std::size_t>(e->var_src);
      const std::size_t dv = static_cast<std::size_t>(e->var_dst);
      if (!bound[sv] || !bound[dv]) continue;
      ++checks;
      if (!graph.HasEdge(assign[sv], assign[dv], e->label)) return false;
    }
    return true;
  }

  // 从已绑定变量出发沿边原子做 BFS，让每个变量的候选都能从已赋值的邻居生成。
  // 未被覆盖的变量（与已绑定部分不连通）追加在末尾，它们的候选是全体顶点，
  // 因此必然吃预算——这是正确行为，不连通的模式本来就没有可用的剪枝。
  void BuildOrder() {
    order.clear();
    std::vector<char> queued(n_vars, 0);
    std::vector<int> queue;
    for (std::size_t v = 0; v < n_vars; ++v) {
      if (bound[v]) {
        queue.push_back(static_cast<int>(v));
        queued[v] = 1;
      }
    }
    for (std::size_t head = 0; head < queue.size(); ++head) {
      const int v = queue[head];
      order.push_back(v);
      for (const std::size_t ai : var_edge_atoms[static_cast<std::size_t>(v)]) {
        const auto* e = std::get_if<EdgePredicate>(&pattern.antecedent[ai].body);
        if (e == nullptr) continue;
        const int other = (e->var_src == v) ? e->var_dst : e->var_src;
        if (VarOk(other) && !queued[static_cast<std::size_t>(other)]) {
          queued[static_cast<std::size_t>(other)] = 1;
          queue.push_back(other);
        }
      }
    }
    for (std::size_t v = 0; v < n_vars; ++v) {
      if (!queued[v]) order.push_back(static_cast<int>(v));
    }
  }

  // --- 候选生成与一致性检查 ---------------------------------------------

  // 已绑定变量都固定的情况下，v 的候选。返回 false 表示无候选来源可用。
  bool Candidates(std::size_t v, std::vector<VertexId>* out) const {
    out->clear();
    for (const std::size_t ai : var_edge_atoms[v]) {
      const Atom& atom = pattern.antecedent[ai];
      const auto* e = std::get_if<EdgePredicate>(&atom.body);
      if (e == nullptr) continue;
      const bool v_is_src = (static_cast<std::size_t>(e->var_src) == v);
      const int other = v_is_src ? e->var_dst : e->var_src;
      if (!VarOk(other) || !bound[static_cast<std::size_t>(other)]) continue;
      const VertexId anchor = assign[static_cast<std::size_t>(other)];
      // 否定边原子不能用来生成候选：「不存在这条边」不给出任何候选顶点。
      // 用它生成会得到空候选集，从而把一个本应匹配的赋值整个剪掉。
      if (atom.negated) continue;
      const auto edges =
          v_is_src ? graph.InEdges(anchor) : graph.OutEdges(anchor);
      for (const EdgeRef& er : edges) {
        if (e->label != kInvalidSymbol && er.label != e->label) continue;
        out->push_back(er.peer);
      }
      return true;  // 一个连接原子就够，其余原子在 Consistent 里查
    }
    // 与已绑定部分不连通：候选是全体顶点，靠 TypeOk 过滤。
    const std::size_t n = graph.vertex_count();
    out->reserve(out->size() + n);
    for (std::size_t i = 0; i < n; ++i) out->push_back(static_cast<VertexId>(i));
    return true;
  }

  // 检查所有「两端都已确定」的正边原子。赋值时增量检查，
  // 避免把矛盾留到叶子节点才发现（那样会白跑整条子树）。
  //
  // 「已确定」包含正在试探的 v 本身：调用点是 bound[v] 还是 0 的时刻，
  // 若只看 bound[] 就会漏掉自环（var_src == var_dst == v）。
  bool Consistent(std::size_t v, VertexId cand) const {
    for (const std::size_t ai : var_edge_atoms[v]) {
      const Atom& atom = pattern.antecedent[ai];
      // 否定的边原子属条件而非拓扑，留到叶子的 ConditionsHold 里判。
      // 用它剪枝会把本应计入 n_Q 的赋值整个剪掉。
      if (atom.negated) continue;
      const auto* e = std::get_if<EdgePredicate>(&atom.body);
      if (e == nullptr) continue;
      const std::size_t sv = static_cast<std::size_t>(e->var_src);
      const std::size_t dv = static_cast<std::size_t>(e->var_dst);
      if (!(bound[sv] || sv == v) || !(bound[dv] || dv == v)) continue;
      const VertexId s = (sv == v) ? cand : assign[sv];
      const VertexId d = (dv == v) ? cand : assign[dv];
      if (!graph.HasEdge(s, d, e->label)) return false;
    }
    return true;
  }

  // --- 叶子：完整赋值下的条件求值 ---------------------------------------

  // 完整赋值下，X 的**条件部分**是否成立。
  //
  // n_Q 与 n_X 的分工按论文 §6.1：「The first count measures topological
  // support, and the second measures condition support」。因此
  //   拓扑 = 正边原子（在候选生成与 Consistent 阶段已保证，叶子不再重查）
  //   条件 = 否定边原子 + 全部属性原子
  // 只有全部条件原子为 kTrue 才算成立；kUnknown（属性缺失）不计入 n_X，
  // 但不影响枚举的穷尽性。
  // saw_unknown 出参：是否有条件原子取 kUnknown。见 MatchHit::x_unknown。
  bool ConditionsHold(const Binding& binding, bool* saw_unknown) {
    if (saw_unknown != nullptr) *saw_unknown = false;
    for (const Atom& atom : pattern.antecedent) {
      const auto* e = std::get_if<EdgePredicate>(&atom.body);
      if (e != nullptr && !atom.negated) continue;  // 拓扑，已保证
      ++checks;
      AtomTruth truth = AtomTruth::kUnknown;
      // Prepare 已用 AtomEvaluable 排除过不可求值的情况，因此这里返回 false
      // 意味着状态在两次调用之间变了（例如图被替换）。仍按 kUnevaluable 处理，
      // 不静默降级成 kFalse。
      if (!EvalAtom(graph, atom, binding, &truth)) {
        Abort(MatchStatus::kUnevaluable);
        return false;
      }
      const AtomTruth effective = atom.negated ? NegateTruth(truth) : truth;
      if (effective == AtomTruth::kUnknown && saw_unknown != nullptr) {
        *saw_unknown = true;
      }
      if (effective != AtomTruth::kTrue) return false;
      if (aborted) return false;
    }
    return true;
  }

  // --- 回溯搜索 ---------------------------------------------------------

  void Search(std::size_t idx) {
    if (aborted) return;
    if (idx == order.size()) {
      // 走到这里说明全部正边原子已在候选生成与 Consistent 阶段满足，
      // 即拓扑成立，因此这就是一次 H_Q 匹配。
      ++n_q;
      const Binding binding = CurrentBinding();
      bool saw_unknown = false;
      const bool ok = ConditionsHold(binding, &saw_unknown);
      if (ok) ++n_x;
      if (collect) hits.push_back(MatchHit{binding, ok, saw_unknown});
      if (!BudgetOk()) return;
      return;
    }
    const std::size_t v = static_cast<std::size_t>(order[idx]);
    if (bound[v]) {
      Search(idx + 1);
      return;
    }
    std::vector<VertexId> cands;
    if (!Candidates(v, &cands)) return;
    for (const VertexId c : cands) {
      ++expansions;
      if (!BudgetOk()) return;
      if (!TypeOk(v, c)) continue;
      if (!Consistent(v, c)) continue;
      assign[v] = c;
      bound[v] = 1;
      Search(idx + 1);
      bound[v] = 0;
      assign[v] = kInvalidVertex;
      if (aborted) return;
    }
  }
};

}  // namespace

CpuMatchQuery::CpuMatchQuery(const Graph& graph,
                             std::span<const VertexId> visible_controls,
                             const MatchOptions& options)
    : graph_(graph), controls_(visible_controls), options_(options) {}

EnumerationResult EnumerateRootedMatches(const Graph& graph,
                                         const Pattern& pattern,
                                         const Binding& theta, VertexId root,
                                         const MatchOptions& options,
                                         bool collect) {
  EnumerationResult result;
  Enumerator e(graph, pattern, options.max_expansions,
               options.max_predicate_checks);
  e.collect = collect;

  if (!e.Prepare() || !e.Seed(theta, root)) {
    result.status = e.status;
    result.expansions = e.expansions;
    result.predicate_checks = e.checks;
    return result;
  }

  // 播种后先验证预先绑定部分的拓扑。矛盾时结果是**穷尽的 0**，
  // 不是 unknown——我们已经完整检查过，确认没有任何匹配。
  if (!e.VerifySeedTopology()) {
    result.status = MatchStatus::kComplete;
    result.expansions = e.expansions;
    result.predicate_checks = e.checks;
    return result;
  }

  e.BuildOrder();
  e.Search(0);

  result.rooted_count = e.n_q;
  result.satisfying_count = e.n_x;
  result.status = e.status;
  result.expansions = e.expansions;
  result.predicate_checks = e.checks;
  if (collect) result.hits = std::move(e.hits);
  return result;
}

MatchPairCount CpuMatchQuery::CountRootedAndSatisfying(const Motif& motif,
                                                      VertexId root) const {
  // 与 Ground 共用同一次枚举实现，collect=false 因为 MatchQuery 只要计数。
  const EnumerationResult r =
      EnumerateRootedMatches(graph_, motif.rule.pattern, motif.theta, root,
                             options_, /*collect=*/false);

  MatchPairCount out;
  out.rooted.count = r.rooted_count;
  out.rooted.status = r.status;
  // n_X 与 n_Q 来自同一次枚举，因此穷尽性一致。
  out.satisfying.count = r.satisfying_count;
  out.satisfying.status = r.status;

  last_expansions_ = r.expansions;
  last_predicate_checks_ = r.predicate_checks;
  return out;
}

}  // namespace rsi::kernel
