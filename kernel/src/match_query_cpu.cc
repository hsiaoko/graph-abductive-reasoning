#include "rsi/kernel/match_query_cpu.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace rsi::kernel {
namespace {

// 原子求值的三值结果。
//
// 为什么需要第三态：属性缺失时 `x.A > 10` 既不为真也不为假。按论文的
// 三值纪律（unavailable evidence → unresolved，而非 false），这种匹配
// **不计入 n_X**，但枚举本身仍然是穷尽的——我们对每个匹配都做出了完整判定。
// 若把它当成「假」记进日志，与「属性确实不满足」就无法区分；
// 若把它升级成整体 unevaluable，则属性稀疏的真实图上 n_X 几乎永远算不出来。
enum class AtomTruth : std::uint8_t { kTrue, kFalse, kUnknown };

AtomTruth Negate(AtomTruth t) noexcept {
  // 三值逻辑：未知的否定仍是未知。
  if (t == AtomTruth::kTrue) return AtomTruth::kFalse;
  if (t == AtomTruth::kFalse) return AtomTruth::kTrue;
  return AtomTruth::kUnknown;
}

// 一次 rooted 枚举的全部状态。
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

  Enumerator(const Graph& g, const Pattern& p, std::size_t max_exp,
             std::size_t max_checks)
      : graph(g),
        pattern(p),
        max_expansions(max_exp),
        max_predicate_checks(max_checks) {}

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
      if (const auto* a = std::get_if<AttributeCompare>(&atom.body)) {
        if (!VarOk(a->var_x)) {
          Abort(MatchStatus::kUnevaluable);
          return false;
        }
        if (!AttributeUsable(a->attribute, a->op, atom.negated)) return false;
        continue;
      }
      if (const auto* p2 = std::get_if<AttributePairCompare>(&atom.body)) {
        if (!VarOk(p2->var_x) || !VarOk(p2->var_y)) {
          Abort(MatchStatus::kUnevaluable);
          return false;
        }
        if (!AttributeUsable(p2->attribute_x, p2->op, atom.negated)) return false;
        if (!AttributeUsable(p2->attribute_y, p2->op, atom.negated)) return false;
        continue;
      }
      // MlPredicate：CPU 后端 v1 没有 MlModelRegistry。
      //
      // 这里必须报 kUnevaluable 而不是当成 false。当成 false 会让 n_X 偏低，
      // 进而让 d_ctrl 偏高、a_obs 偏低，全部不报错——正是论文附录 B 与
      // architecture.md §4 反复禁止的「unknown 当成 0」那一类静默错误。
      Abort(MatchStatus::kUnevaluable);
      return false;
    }
    return true;
  }

  bool VarOk(int v) const {
    return v >= 0 && static_cast<std::size_t>(v) < n_vars;
  }

  // 属性列必须已声明，且类别属性只允许 eq / ne。
  // 类别属性被 loader 字典编码成整数后，lt/gt 会按编码顺序比较，
  // 得出「CEO < CFO」这种无意义但不报错的判定（graph.h 的 AttributeKind）。
  bool AttributeUsable(SymbolId attribute, CompareOp op, bool negated) {
    (void)negated;
    const AttributeColumn* col = graph.FindAttribute(attribute);
    if (col == nullptr) {
      Abort(MatchStatus::kUnevaluable);
      return false;
    }
    if (col->kind == AttributeKind::kCategorical &&
        op != CompareOp::kEq && op != CompareOp::kNe) {
      Abort(MatchStatus::kUnevaluable);
      return false;
    }
    return true;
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

  // --- 叶子：完整赋值下的谓词求值 ---------------------------------------

  AtomTruth EvalAtom(const Atom& atom) {
    AtomTruth t = AtomTruth::kTrue;
    if (const auto* e = std::get_if<EdgePredicate>(&atom.body)) {
      ++checks;
      const bool holds =
          graph.HasEdge(assign[static_cast<std::size_t>(e->var_src)],
                        assign[static_cast<std::size_t>(e->var_dst)], e->label);
      t = holds ? AtomTruth::kTrue : AtomTruth::kFalse;
    } else if (const auto* a = std::get_if<AttributeCompare>(&atom.body)) {
      ++checks;
      double value = 0.0;
      if (!graph.GetAttribute(assign[static_cast<std::size_t>(a->var_x)],
                              a->attribute, &value)) {
        return AtomTruth::kUnknown;  // 属性缺失，非假
      }
      double constant = 0.0;
      if (!ParseConstant(a->constant, &constant)) {
        Abort(MatchStatus::kUnevaluable);
        return AtomTruth::kUnknown;
      }
      t = Compare(value, a->op, constant) ? AtomTruth::kTrue : AtomTruth::kFalse;
    } else if (const auto* p2 = std::get_if<AttributePairCompare>(&atom.body)) {
      ++checks;
      double lhs = 0.0;
      double rhs = 0.0;
      const bool ok_lhs =
          graph.GetAttribute(assign[static_cast<std::size_t>(p2->var_x)],
                             p2->attribute_x, &lhs);
      const bool ok_rhs =
          graph.GetAttribute(assign[static_cast<std::size_t>(p2->var_y)],
                             p2->attribute_y, &rhs);
      if (!ok_lhs || !ok_rhs) return AtomTruth::kUnknown;
      t = Compare(lhs, p2->op, rhs) ? AtomTruth::kTrue : AtomTruth::kFalse;
    } else {
      Abort(MatchStatus::kUnevaluable);
      return AtomTruth::kUnknown;
    }
    return atom.negated ? Negate(t) : t;
  }

  static bool ParseConstant(const std::string& s, double* out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    // 尾随非空白字符意味着这不是一个纯数值常量。类别属性的字典编码由 loader
    // 负责写成一个数，因此这里不接受 "abc" 之类的字面量。
    if (end == s.c_str()) return false;
    while (*end != '\0') {
      if (*end != ' ' && *end != '\t') return false;
      ++end;
    }
    *out = v;
    return true;
  }

  static bool Compare(double lhs, CompareOp op, double rhs) {
    switch (op) {
      case CompareOp::kEq: return lhs == rhs;
      case CompareOp::kNe: return lhs != rhs;
      case CompareOp::kLt: return lhs < rhs;
      case CompareOp::kLe: return lhs <= rhs;
      case CompareOp::kGt: return lhs > rhs;
      case CompareOp::kGe: return lhs >= rhs;
    }
    return false;
  }

  // 完整赋值下，X 的**条件部分**是否成立。
  //
  // n_Q 与 n_X 的分工按论文 §6.1：「The first count measures topological
  // support, and the second measures condition support」。因此
  //   拓扑 = 正边原子（在候选生成与 Consistent 阶段已保证，叶子不再重查）
  //   条件 = 否定边原子 + 全部属性原子
  // 只有全部条件原子为 kTrue 才算成立；kUnknown（属性缺失）不计入 n_X，
  // 但不影响枚举的穷尽性。
  bool ConditionsHold() {
    for (const Atom& atom : pattern.antecedent) {
      const auto* e = std::get_if<EdgePredicate>(&atom.body);
      if (e != nullptr && !atom.negated) continue;  // 拓扑，已保证
      if (EvalAtom(atom) != AtomTruth::kTrue) return false;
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
      if (ConditionsHold()) ++n_x;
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

MatchPairCount CpuMatchQuery::CountRootedAndSatisfying(const Motif& motif,
                                                      VertexId root) const {
  MatchPairCount out;
  Enumerator e(graph_, motif.rule.pattern, options_.max_expansions,
               options_.max_predicate_checks);

  if (!e.Prepare() || !e.Seed(motif.theta, root)) {
    out.rooted.status = e.status;
    out.satisfying.status = e.status;
    last_expansions_ = e.expansions;
    last_predicate_checks_ = e.checks;
    return out;
  }

  // 播种后先验证预先绑定部分的拓扑。矛盾时结果是**穷尽的 0**，
  // 不是 unknown——我们已经完整检查过，确认没有任何匹配。
  if (!e.VerifySeedTopology()) {
    out.rooted.count = 0;
    out.rooted.status = MatchStatus::kComplete;
    out.satisfying.count = 0;
    out.satisfying.status = MatchStatus::kComplete;
    last_expansions_ = e.expansions;
    last_predicate_checks_ = e.checks;
    return out;
  }

  e.BuildOrder();
  e.Search(0);

  out.rooted.count = e.n_q;
  out.rooted.status = e.status;
  // n_X 与 n_Q 共享同一次枚举，因此穷尽性一致。
  out.satisfying.count = e.n_x;
  out.satisfying.status = e.status;

  last_expansions_ = e.expansions;
  last_predicate_checks_ = e.checks;
  return out;
}

}  // namespace rsi::kernel
