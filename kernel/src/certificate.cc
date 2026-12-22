#include "rsi/kernel/certificate.h"

#include <algorithm>
#include <deque>
#include <utility>
#include <variant>

#include "rsi/kernel/predicate.h"

namespace rsi::kernel {
namespace {

bool SameBinding(const Binding& a, const Binding& b) {
  if (a.entries.size() != b.entries.size()) return false;
  // 顺序无关比较：Ground 与 Certify 可能以不同顺序填 entries，
  // 而绑定是变量→顶点的映射，顺序不携带信息。
  auto norm = [](std::vector<std::pair<std::int32_t, VertexId>> v) {
    std::sort(v.begin(), v.end());
    return v;
  };
  return norm(a.entries) == norm(b.entries);
}

}  // namespace

CertificateStore::CertificateStore(const Graph& graph,
                                   std::span<const std::string> masked_facts,
                                   SymbolId graph_version)
    : graph_(graph),
      masked_facts_(masked_facts.begin(), masked_facts.end()),
      graph_version_(graph_version) {}

bool CertificateStore::LeafPremiseInEO(const std::string& leaf,
                                       std::string* reason) const {
  auto why = [reason](const std::string& msg) {
    if (reason != nullptr) *reason = msg;
  };
  VertexId src = kInvalidVertex;
  VertexId dst = kInvalidVertex;
  SymbolId label = kInvalidSymbol;
  if (!ParseEdgeFactId(leaf, &src, &label, &dst)) {
    why("叶前提不是合法的边事实标识：" + leaf);
    return false;
  }
  if (masked_facts_.count(leaf) != 0) {
    // 论文 §3.3：掩掉 F 及其 provenance 依赖项。
    // 目标事实本身当叶前提就是「用结论解释结论」。
    why("叶前提是被掩掉的目标事实：" + leaf);
    return false;
  }
  if (!graph_.HasEdge(src, dst, label)) {
    why("叶前提对应的边在图中不存在：" + leaf);
    return false;
  }
  return true;
}

void CertificateStore::RegisterGroundedApplication(
    const std::string& application_id, const Motif& motif,
    const Binding& grounding) {
  grounded_[application_id] = Grounded{motif, grounding};
}

CertificateRef CertificateStore::NewRef() {
  const CertificateRef ref{next_id_++};
  ref_index_[ref.id] = nodes_.size();
  nodes_.push_back(CertificateNode{});
  nodes_.back().ref = ref;
  return ref;
}

namespace {

// 按完整 grounding 核对一个应用的全部原子，返回它应处的状态。
//
// Certify 与 Replay 共用这一份，因为两者问的是同一个问题：
// 「这条证书声称的匹配在当前图版本上是否仍然成立」。分两处写会让
// 认证时通过、重放时不通过（或反之）成为可能，而那正是 K2 要防的。
ApplicationState VerifyGrounding(const Graph& graph, const Motif& motif,
                                 const Binding& grounding,
                                 std::size_t* atoms_evaluated) {
  bool saw_unknown = false;
  for (const Atom& atom : motif.rule.pattern.antecedent) {
    if (atoms_evaluated != nullptr) ++*atoms_evaluated;
    AtomTruth truth = AtomTruth::kUnknown;
    // 不可求值属能力缺失，按论文的「unfinished check」处理为 unresolved，
    // 而不是当成 false 去 refuted。两者的诊断含义完全不同。
    if (!EvalAtom(graph, atom, grounding, &truth)) {
      return ApplicationState::kUnresolved;
    }
    const AtomTruth effective = atom.negated ? NegateTruth(truth) : truth;
    if (effective == AtomTruth::kFalse) return ApplicationState::kRefuted;
    if (effective == AtomTruth::kUnknown) saw_unknown = true;
  }
  return saw_unknown ? ApplicationState::kUnresolved
                     : ApplicationState::kLocallyChecked;
}

}  // namespace

CertifyResult CertificateStore::Certify(const CertifyRequest& request) {
  CertifyResult result;
  auto reject = [&result](const std::string& reason) {
    result.ok = false;
    result.reason = reason;
    return result;
  };

  const auto it = grounded_.find(request.application_id);
  if (it == grounded_.end()) {
    return reject("application_id 未经 Ground 登记，拒绝为凭空构造的应用发证");
  }
  if (!SameBinding(it->second.grounding, request.grounding)) {
    return reject("grounding 与 Ground 登记的不一致");
  }
  if (request.target_anchor < 0 ||
      static_cast<std::size_t>(request.target_anchor) >= graph_.vertex_count()) {
    return reject("target_anchor 越界");
  }
  for (const std::string& leaf : request.leaf_premises) {
    std::string why;
    if (!LeafPremiseInEO(leaf, &why)) return reject(why);
  }
  for (const CertificateRef premise : request.derived_premises) {
    const auto pit = ref_index_.find(premise.id);
    if (pit == ref_index_.end()) return reject("派生前提的证书不存在");
    const CertificateNode& node = nodes_[pit->second];
    if (!node.invalidated_by.empty()) return reject("派生前提的证书已被撤销");
    // 走到这里 premise 必然是 certified：Certify 建节点时只写 kCertified，
    // 而 Invalidate 必然同时写 invalidated_by。因此 state != kCertified 是
    // 内部不变量被破坏，按契约违反处理而不是降级成 unresolved。
    //
    // 这里刻意不返回 unresolved：unresolved 在论文里是「证据不可得或检查
    // 未完成」的合法状态，用它掩盖内部不变量破坏会让一个 bug 看起来像
    // 一次正常的证据不足。
    if (node.state != ApplicationState::kCertified) {
      return reject("内部不变量破坏：派生前提存在且未撤销，但状态不是 certified");
    }
  }

  last_cost_ = StoreCost{};
  const ApplicationState verified = VerifyGrounding(
      graph_, it->second.motif, request.grounding, &last_cost_.predicate_checks);
  if (verified == ApplicationState::kRefuted) {
    result.ok = true;
    result.state = ApplicationState::kRefuted;
    result.reason = "绑定不满足模式";
    return result;
  }
  if (verified == ApplicationState::kUnresolved) {
    result.ok = true;
    result.state = ApplicationState::kUnresolved;
    result.reason = "证据不可得或存在不可求值的原子";
    return result;
  }

  const CertificateRef ref = NewRef();
  CertificateNode& node = nodes_[ref_index_[ref.id]];
  node.application_id = request.application_id;
  node.motif = request.motif;
  node.grounding = request.grounding;
  node.target_anchor = request.target_anchor;
  node.derived_premises = request.derived_premises;
  node.leaf_premises = request.leaf_premises;
  node.graph_version = graph_version_;
  node.order = next_order_++;
  node.state = ApplicationState::kCertified;

  // 反向依赖索引。Invalidate 靠它做传递撤销，
  // 否则每次失效都要全表扫描并递归查依赖。
  const std::size_t node_index = ref_index_[ref.id];
  dependents_[request.application_id].push_back(node_index);
  for (const std::string& leaf : request.leaf_premises) {
    dependents_[leaf].push_back(node_index);
  }
  for (const CertificateRef premise : request.derived_premises) {
    premise_dependents_[premise.id].push_back(node_index);
  }

  result.ok = true;
  result.certificate = ref;
  result.state = ApplicationState::kCertified;
  return result;
}

bool CertificateStore::CollectClosure(CertificateRef ref,
                                     std::vector<CertificateRef>* out) const {
  // 三色 DFS：on_path 用于区分「环」与「菱形依赖」。
  // 菱形（同一个前提被两条路径用到）是合法的，只有回到当前路径上的节点才是环。
  //
  // 环检测在当前公开 API 下**不可达**：Certify 要求派生前提在调用时就已
  // certified，因此证书 id 严格单调递增，依赖图由构造保证无环（测试里有一条
  // 断言盯着这个单调性）。保留这段是因为它同时提供了遍历的终止保证，
  // 而论文把 acyclic 列为证书的必需性质；若哪天 Certify 的前置条件被放宽，
  // 这里是唯一会拦下的地方。
  std::unordered_set<std::int64_t> visited;
  std::unordered_set<std::int64_t> on_path;
  std::deque<CertificateRef> stack;
  std::deque<bool> exiting;

  stack.push_back(ref);
  exiting.push_back(false);
  while (!stack.empty()) {
    const CertificateRef cur = stack.back();
    const bool is_exit = exiting.back();
    stack.pop_back();
    exiting.pop_back();

    if (is_exit) {
      on_path.erase(cur.id);
      continue;
    }
    if (on_path.count(cur.id) != 0) return false;  // 环
    if (visited.count(cur.id) != 0) continue;      // 菱形，已处理
    visited.insert(cur.id);
    on_path.insert(cur.id);
    out->push_back(cur);

    stack.push_back(cur);
    exiting.push_back(true);

    const auto it = ref_index_.find(cur.id);
    if (it == ref_index_.end()) return false;
    for (const CertificateRef premise : nodes_[it->second].derived_premises) {
      stack.push_back(premise);
      exiting.push_back(false);
    }
  }
  return true;
}

bool CertificateStore::AssembleChain(const Chain& chain,
                                     std::string* reason) const {
  auto fail = [reason](const std::string& msg) {
    if (reason != nullptr) *reason = msg;
    return false;
  };
  if (chain.target_anchor < 0 ||
      static_cast<std::size_t>(chain.target_anchor) >= graph_.vertex_count()) {
    return fail("链的 target_anchor 越界");
  }
  if (chain.steps.empty()) return fail("链为空");

  for (const CertificateRef step : chain.steps) {
    const auto it = ref_index_.find(step.id);
    if (it == ref_index_.end()) return fail("链引用了不存在的证书");
    const CertificateNode& node = nodes_[it->second];
    if (!node.invalidated_by.empty()) return fail("链引用了已撤销的证书");
    if (node.state != ApplicationState::kCertified) {
      return fail("链引用了未 certified 的证书");
    }
  }

  // 依赖闭包：无环性 + target-linkage + 叶前提属 E_O。
  // 论文 §4：证书是「finite, acyclic, target-linked dependency DAG whose leaf
  // premises belong to E_O」。三条都在这里查，而不是信任 Certify 时的局部检查，
  // 因为链把多条证书拼在一起后可能引入 Certify 时不存在的环。
  last_cost_ = StoreCost{};
  std::vector<CertificateRef> closure;
  for (const CertificateRef step : chain.steps) {
    if (!CollectClosure(step, &closure)) return fail("依赖闭包中存在环");
  }
  // 闭包节点数是组装的真实工作量：环检测、target-linkage 与叶前提检查
  // 都要对每个节点各走一遍。只按 chain.steps.size() 计费会让
  // 「一条链引用一个深依赖的证书」与「引用一个叶证书」等价，
  // 而前者的实际检查量大得多。
  last_cost_.closure_nodes = closure.size();
  for (const CertificateRef ref : closure) {
    const CertificateNode& node = nodes_[ref_index_.at(ref.id)];
    // target-linked：闭包内每个节点都必须指向同一个观测锚点。
    // 混入别的锚点意味着这条链在解释别的东西，不能算作本目标的解释。
    if (node.target_anchor != chain.target_anchor) {
      return fail("闭包内存在 target_anchor 不一致的节点，链不是 target-linked");
    }
    for (const std::string& leaf : node.leaf_premises) {
      std::string why;
      if (!LeafPremiseInEO(leaf, &why)) {
        return fail("闭包内的叶前提不属于 E_O：" + why);
      }
    }
  }
  return true;
}

std::size_t CertificateStore::Invalidate(const std::string& cause) {
  std::size_t revoked = 0;
  std::deque<std::size_t> queue;

  const auto it = dependents_.find(cause);
  if (it != dependents_.end()) {
    for (const std::size_t idx : it->second) queue.push_back(idx);
  }

  while (!queue.empty()) {
    const std::size_t idx = queue.front();
    queue.pop_front();
    CertificateNode& node = nodes_[idx];
    // 幂等：已撤销的节点不再重复计数，也不再向下传播。
    // 论文要求 Invalidate 幂等，否则重复调用会让账本重复收费、
    // 并让「撤销了多少」这个诊断量失去意义。
    if (!node.invalidated_by.empty()) continue;
    node.invalidated_by = cause;
    ++revoked;

    // 依赖这条证书的证书也要撤销。未受影响的 sibling 不在 dependents 里，
    // 因此天然不动——论文要求「preserve unaffected siblings」。
    const auto pit = premise_dependents_.find(node.ref.id);
    if (pit != premise_dependents_.end()) {
      for (const std::size_t child : pit->second) queue.push_back(child);
    }
  }
  return revoked;
}

ApplicationState CertificateStore::state(CertificateRef ref) const {
  const auto it = ref_index_.find(ref.id);
  if (it == ref_index_.end()) return ApplicationState::kUnchecked;
  const CertificateNode& node = nodes_[it->second];
  // 已撤销的证书不再授予任何状态。保留节点是为了让裁决记录 D 能回答
  // 「这条为什么被撤」，但它不能再被当作 certified 使用。
  if (!node.invalidated_by.empty()) return ApplicationState::kUnchecked;
  return node.state;
}

const CertificateNode* CertificateStore::Find(CertificateRef ref) const {
  const auto it = ref_index_.find(ref.id);
  if (it == ref_index_.end()) return nullptr;
  return &nodes_[it->second];
}

bool CertificateStore::Replay(CertificateRef ref, std::string* reason) const {
  auto fail = [reason](const std::string& msg) {
    if (reason != nullptr) *reason = msg;
    return false;
  };
  const CertificateNode* node = Find(ref);
  if (node == nullptr) return fail("证书不存在");
  if (!node->invalidated_by.empty()) return fail("证书已被撤销");

  last_cost_ = StoreCost{};
  last_cost_.replays = 1;
  // 在当前图上重放：grounding 是否仍满足模式。
  const ApplicationState verified = VerifyGrounding(
      graph_, node->motif, node->grounding, &last_cost_.predicate_checks);
  if (verified != ApplicationState::kLocallyChecked) {
    return fail("重放时 grounding 不再满足模式");
  }
  for (const std::string& leaf : node->leaf_premises) {
    std::string why;
    if (!LeafPremiseInEO(leaf, &why)) {
      return fail("重放时叶前提不属于 E_O：" + why);
    }
  }
  for (const CertificateRef premise : node->derived_premises) {
    if (state(premise) != ApplicationState::kCertified) {
      return fail("重放时派生前提已不再 certified");
    }
  }
  return true;
}

}  // namespace rsi::kernel
