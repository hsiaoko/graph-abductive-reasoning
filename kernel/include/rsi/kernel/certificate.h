// 证书存储、裁决状态机与依赖失效传播。
//
// 对应论文 §4：证书是有限、无环、target-linked 的依赖 DAG，叶前提属于 E_O；
// 组装自下而上；Invalidate(cause) 撤销陈旧后代、重开受影响目标、
// 保留未受影响的 sibling，且幂等。
//
// 全部属 frozen Kernel。Solver 只能通过 SolverApi::Certify / Assemble /
// Invalidate 间接操作它，拿不到 CertificateStore 句柄，因此无法自行
// 宣布自己的链已认证（architecture.md §6：CertificateRef 刻意不透明）。
#ifndef RSI_KERNEL_CERTIFICATE_H_
#define RSI_KERNEL_CERTIFICATE_H_

#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rsi/kernel/graph.h"
#include "rsi/kernel/language.h"
#include "rsi/kernel/solver_api.h"
#include "rsi/kernel/types.h"

namespace rsi::kernel {

// 上一次公开操作实际消耗的量，供 KernelRuntime 按账本分量计费。
//
// 为什么由 store 报而不是让调用方估：调用方看不到内部做了多少次求值与
// 遍历，估算就会与实际不符，而 Gate C 的归因守恒检查要求的正是
// 「账本上记的量 == 实际做的量」。GARAgent 那次把 HDC encode 记进
// generation_wall 而非 score_wall 的误诊就是归因错位的后果。
struct StoreCost {
  std::size_t predicate_checks = 0;  // VerifyGrounding 求值的原子数
  std::size_t closure_nodes = 0;     // CollectClosure 访问的闭包节点数
  std::size_t replays = 0;           // Replay 次数
};

// 一个证书节点。
struct CertificateNode {
  CertificateRef ref;
  std::string application_id;
  Motif motif;
  Binding grounding;
  VertexId target_anchor = kInvalidVertex;
  std::vector<CertificateRef> derived_premises;
  std::vector<std::string> leaf_premises;

  ApplicationState state = ApplicationState::kUnchecked;
  SymbolId graph_version = kInvalidSymbol;

  // 全局检查序。论文 §4 的裁决记录形如
  // ⟨id, object, kind, state, witness, versions, order⟩，
  // order 让 independent replay checker 能按同一顺序重放。
  std::int64_t order = 0;

  // 非空表示已被 Invalidate 撤销，内容是成因。
  // 保留节点而不是删除，因为裁决记录 D 要能回答「这条为什么被撤」。
  std::string invalidated_by;
};

class CertificateStore {
 public:
  // masked_evidence 即论文的 E_O：掩掉 F 及其 provenance 依赖项之后
  // 剩下的已验证证据。叶前提只能是它的成员。
  CertificateStore(const Graph& graph,
                   std::span<const std::string> masked_evidence,
                   SymbolId graph_version);

  // 登记一次 Ground 产出的合法应用。
  //
  // Certify 会核对 application_id 确实由本 store 登记过，且 grounding 与
  // 登记时一致。没有这一步，Solver 可以凭空造一个 application_id 并为
  // 任意绑定申请证书——那等于绕过了「匹配由 Kernel 执行」这条 R1。
  void RegisterGroundedApplication(const std::string& application_id,
                                   const Motif& motif, const Binding& grounding);

  CertifyResult Certify(const CertifyRequest& request);

  // 链级组装。检查：steps 全部存在且 certified、依赖闭包无环、
  // 闭包内每个节点的 target_anchor 都等于 chain.target_anchor。
  //
  // 返回 false 时 *reason 说明第一条不满足的性质。
  bool AssembleChain(const Chain& chain, std::string* reason) const;

  // 失效传播。cause 是一个 application_id 或一个叶前提事实标识。
  // 撤销所有（传递地）依赖它的证书，返回本次新撤销的数量。
  //
  // 幂等：对同一 cause 重复调用，第二次返回 0。
  // 未受影响的 sibling 不动——论文要求「preserve unaffected siblings」，
  // 全部清空会让一次局部反驳的代价被放大到整棵树。
  std::size_t Invalidate(const std::string& cause);

  ApplicationState state(CertificateRef ref) const;

  // 返回的指针在**下一次 Certify 之前**有效。nodes_ 是 vector，
  // Certify 会 push_back 并可能触发扩容，届时所有已返回的指针悬垂。
  // 需要跨越 Certify 持有信息时应拷贝 CertificateNode。
  const CertificateNode* Find(CertificateRef ref) const;
  std::size_t size() const noexcept { return nodes_.size(); }

  // 上一次公开操作（Certify / AssembleChain / Replay）的成本。
  // 每次公开操作开头清零，因此它总是「最近一次」而不是累计值。
  // 累计值在账本里，这里要的是单次操作的量。
  const StoreCost& last_cost() const noexcept { return last_cost_; }

  // 按存储的 grounding 在当前图上重新核对全部正边原子。
  //
  // 这是 replay 的最小形式：它验证「这条证书声称的匹配在当前图版本上仍然成立」。
  // 属性原子不在此重放，因为属性缺失的三值语义已在 Certify 时确定，
  // 重放时重新求值会把「当时证据不可得」与「现在证据不可得」混为一谈。
  bool Replay(CertificateRef ref, std::string* reason) const;

 private:
  CertificateRef NewRef();

  // 收集 ref 的依赖闭包（含自身）。检测环时若发现已访问过的节点则报环。
  bool CollectClosure(CertificateRef ref,
                      std::vector<CertificateRef>* out) const;

  const Graph& graph_;
  std::unordered_set<std::string> masked_evidence_;
  SymbolId graph_version_;

  std::vector<CertificateNode> nodes_;
  std::unordered_map<std::int64_t, std::size_t> ref_index_;

  // 已登记的 ground 应用，供 Certify 核对来源。
  struct Grounded {
    Motif motif;
    Binding grounding;
  };
  std::unordered_map<std::string, Grounded> grounded_;

  // 反向依赖索引：cause（application_id 或叶前提）→ 依赖它的证书下标。
  // 没有这个索引，Invalidate 就要全表扫描 nodes_ 并对每个节点递归查依赖，
  // 在证书数量随演化轮次增长时是平方级。
  std::unordered_map<std::string, std::vector<std::size_t>> dependents_;

  // 证书 → 以它为派生前提的证书下标。
  // 与 dependents_ 分开，因为键的类型不同（一个是字符串标识，一个是证书 id），
  // 且失效传播要同时沿两种边走：被撤销的叶前提走 dependents_，
  // 被撤销的证书走这里。
  std::unordered_map<std::int64_t, std::vector<std::size_t>> premise_dependents_;

  std::int64_t next_id_ = 0;
  std::int64_t next_order_ = 0;

  // mutable：AssembleChain 与 Replay 是 const 方法，但计费量必须能报出去。
  // 它不影响操作结果，因此不破坏 const 的语义（与 CpuMatchQuery 的
  // last_expansions_ 同一处理方式）。
  mutable StoreCost last_cost_;
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_CERTIFICATE_H_
