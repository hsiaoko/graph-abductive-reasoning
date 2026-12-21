// GAR 语言对象：谓词、模式、规则、motif、观察、objection、见证、证书。
//
// 本文件只声明数据形状，不含求值行为——求值在 Kernel 实现里，且只有 Kernel
// 能做（R1：裁决权只在 Kernel）。Solver 构造这些对象并提交给 Kernel，
// 从不自行判定它们是否成立。
//
// 属于 frozen Kernel 的一部分（architecture.md §6 的三个冻结点之二：
// 输出契约 (a, C, D) 的格式定义在这里）。
#ifndef RSI_KERNEL_LANGUAGE_H_
#define RSI_KERNEL_LANGUAGE_H_

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rsi/kernel/types.h"

namespace rsi::kernel {

// ---------------------------------------------------------------------------
// 谓词
// ---------------------------------------------------------------------------

// x.A ⊕ c
struct AttributeCompare {
  std::int32_t var_x = 0;  // Pattern::query_vars 里的下标，不是 VertexId
  SymbolId attribute = kInvalidSymbol;
  CompareOp op = CompareOp::kEq;
  // 常量以字符串承载，比较时按属性的声明类型解析。
  // 为什么不用 variant<double,string>：属性类型来自 metadata S，是实例相关的；
  // 在语言层固化类型会让 Kernel 与 schema 耦合。
  std::string constant;
};

// x.A ⊕ y.B
struct AttributePairCompare {
  std::int32_t var_x = 0;
  SymbolId attribute_x = kInvalidSymbol;
  std::int32_t var_y = 0;
  SymbolId attribute_y = kInvalidSymbol;
  CompareOp op = CompareOp::kEq;
};

// l(x, y)
struct EdgePredicate {
  std::int32_t var_src = 0;
  std::int32_t var_dst = 0;
  SymbolId label = kInvalidSymbol;
};

// M(x, y, l)。l = similarity 时即 similarity 谓词。
//
// 论文 §3：「This is a declared model-relative predicate. Its outputs are
// evidence only when the registry contains an exact entry for this model name,
// model version, similarity threshold, and input representation.」
// 因此模型名与版本是谓词的一部分，不是外部配置。
struct MlPredicate {
  std::int32_t var_x = 0;
  std::int32_t var_y = 0;
  SymbolId model_name = kInvalidSymbol;
  SymbolId model_version = kInvalidSymbol;
};

using PredicateBody =
    std::variant<AttributeCompare, AttributePairCompare, EdgePredicate,
                 MlPredicate>;

// X 中的一个原子。
//
// negated 只允许出现在论文许可的位置；Kernel 在静态校验阶段拒绝非法否定，
// 因为否定会改变「穷尽匹配」的判定成本与 unknown 语义（附录 B）。
struct Atom {
  PredicateBody body;
  bool negated = false;
};

// ---------------------------------------------------------------------------
// 模式与规则
// ---------------------------------------------------------------------------

// Q[x̄](X)：查询变量、指定根变量、前件合取。
struct Pattern {
  std::vector<SymbolId> query_vars;  // 变量名（符号），下标即 Atom 里的 var_*
  std::int32_t root_var = 0;         // 论文：let x ∈ x̄ be the designated root
  std::vector<Atom> antecedent;      // X
};

// 规则结论 p₀。
struct Head {
  PredicateBody body;
};

// φ = Q[x̄](X → p₀)
struct Rule {
  Pattern pattern;
  Head head;
  Reading reading = Reading::kProposed;

  // 仅 reading == kStatistical 时有效。论文 §3：带 support、confidence、
  // model/asset version 与适用 scope。
  double support = 0.0;
  double confidence = 0.0;
  SymbolId asset_version = kInvalidSymbol;

  // 来源标识，用于 provenance 与模板缓存。
  // 论文：模板按 goal condition g 缓存，「New LLM calls are needed only for a
  // new condition or to refine templates from Evaluation outcomes」。
  std::string template_id;

  // 论文 §3：metadata records the LLM as its source.
  // source 与 reading 是两个维度：LLM 来源的规则可以是任何读法，
  // 但「An LLM assertion alone is not evidence」。
  std::string source;
};

// ---------------------------------------------------------------------------
// Motif
// ---------------------------------------------------------------------------

// 部分绑定 θ：变量下标 → 顶点。未绑定的变量不出现在 entries 里。
//
// 线性查找是刻意的：Pattern 的查询变量数是个位到十几，建哈希表的常数开销
// 反而更高，而 Binding 会被大量拷贝（每个 ground 应用一个）。
struct Binding {
  std::vector<std::pair<std::int32_t, VertexId>> entries;

  std::optional<VertexId> Lookup(std::int32_t var) const noexcept {
    for (const auto& [v, id] : entries) {
      if (v == var) return id;
    }
    return std::nullopt;
  }

  bool Binds(std::int32_t var) const noexcept {
    return Lookup(var).has_value();
  }
};

// μ = (φ, θ)。
//
// ⚠ 与 GARAgent 的 core/agent/motif.h 同名但语义不同：那边 Motif 是
// 「rule index + 完整 grounding」，即一个 ground action；这里是**部分绑定**的
// 假设，代表候选应用集合 A(μ)。论文 §3：
//   "A motif compactly represents the set A(μ) of candidate applications
//    sharing φ and θ. Refuting one application in A(μ) does not refute another
//    application of the same motif."
// 复用名字是刻意的（对齐论文），但两处代码不可互换。
struct Motif {
  Rule rule;
  Binding theta;

  // motif 针对的目标条件 g。论文用 g 做模板缓存键与 anchor 分组：
  //   V_g = {v ∈ A | (v, g) ∈ F}
  SymbolId goal_condition = kInvalidSymbol;
};

// ---------------------------------------------------------------------------
// 观察
// ---------------------------------------------------------------------------

// O = (A, F)。论文 §3：A 是待解释的实体/事件，F 是已验证的目标事实。
//
// 构造过程（entity linking + graph semantic parsing）的输出来自 Instance 声明，
// 论文原文「whose output we take as given」——不属 Solver，也不属 Improver
// （architecture.md §3、§10）。
struct Observation {
  std::vector<VertexId> anchors;      // A
  std::vector<std::string> facts;     // F，已验证目标事实
  SymbolId goal_condition = kInvalidSymbol;
};

// ---------------------------------------------------------------------------
// Objection 与见证
// ---------------------------------------------------------------------------

// 一条可执行的反假设。论文 §6.2：
//   "An objection asserts a condition that, if validated, would refute the motif
//    or weaken its explanation."
//
// Solver（Challenge Agent 部分）构造它，但「It neither validates objections nor
// decides their consequences」——检验与裁决都在 Kernel。
struct Objection {
  ObjectionKind kind = ObjectionKind::kPremise;

  // 被挑战的对象。
  std::string target_motif_id;

  // 断言内容：一个待 Kernel 检验的谓词/绑定/匹配。
  // 对 kCounterexample 是 h⁻ 的候选；对 kControl 是负控制对象；
  // 对 kRival 是另一条链的构造请求。
  std::vector<Atom> assertion;
  Binding binding;

  // kRival 专用：另一条链的根目标。
  VertexId rival_root = kInvalidVertex;
};

// 图引擎检验 objection 后返回的证据。
//
// 三态而非布尔：论文反复要求区分「已检验为假」与「证据不可得」——
//   "Unavailable evidence leaves both the objection and the application
//    unresolved."
enum class WitnessVerdict : std::uint8_t {
  kValidated,  // objection 成立
  kRefuted,    // objection 不成立，候选完好
  kUnavailable // 证据不可得 → unresolved，不能当作成功防御
};

struct Witness {
  WitnessVerdict verdict = WitnessVerdict::kUnavailable;
  // 支持该判定的具体匹配/绑定，写入裁决记录 D 的 witness 字段。
  Binding evidence;
  std::vector<std::string> provenance;  // 来源文件/页/chunk 等
};

// ---------------------------------------------------------------------------
// 证书与裁决记录
// ---------------------------------------------------------------------------

// 证书句柄。不透明：Solver 只能持有与传递，不能构造或修改。
//
// 为什么必须不透明：证书是 K2（输出契约可重放性）的检查对象。若 Solver 能
// 构造证书，它就能自行宣布自己的链已认证 —— 那是 architecture.md §5 里
// 「不推理直接猜答案」的更强版本。
struct CertificateRef {
  std::int64_t id = -1;
  bool valid() const noexcept { return id >= 0; }
};

// 裁决记录 D 的一条。论文 §4：
//   ⟨id, object, kind, state, witness, versions, order⟩
struct AdjudicationEntry {
  std::string id;
  std::string object;  // 被裁决的 motif / application / chain 标识
  ObjectionKind kind;
  ApplicationState state = ApplicationState::kUnchecked;
  Witness witness;
  SymbolId graph_version = kInvalidSymbol;  // 版本化 G≤t₀
  SymbolId asset_version = kInvalidSymbol;
  std::int64_t order = 0;  // 全局检查序，用于 replay
};

// 一条推理链。论文 §4：certificate 是有限、无环、target-linked 的依赖 DAG，
// 叶前提属于 E_O。
struct Chain {
  std::vector<CertificateRef> steps;  // 按依赖序

  // M^c_keep：本链保留的 motif 集。
  //
  // 必须有这一栏，否则 chain-set 级度量无法实现。论文 §6.1：
  //   Q_s(C,O) = (1/|R_C|) Σ_{μ∈R_C} Q_s(μ,O)，其中 R_C = ∪_{c∈C} M^c_keep
  // steps 是不透明证书句柄，从它到不了 motif，所以聚合量要显式带在这里。
  std::vector<Motif> retained_motifs;

  VertexId target_anchor = kInvalidVertex;
};

// ---------------------------------------------------------------------------
// 输出契约 (a, C, D)
// ---------------------------------------------------------------------------

// 最终答案。K2 检查的对象。
//
// 论文 §4 的四条一致性要求，全部由 Kernel 检查、Solver 无法绕过：
//   1. 每条解释性断言都引用 Facts(C*) 中的事实及其证书、读法、provenance
//   2. statistical 与 model-relative 支持保留其声明读法
//   3. 若 D 含某目标的 certified rival，a 不得声称机制唯一
//   4. 若 D 含与某断言相关的 unresolved 记录，a 不得声称完全认证
struct Answer {
  std::string text;

  // 断言到证书的回溯。第 1 条要求的机器可检验形式：
  // Claims(a) ⊆ Facts(C)。文本里的每条断言必须在此登记。
  struct Claim {
    std::string claim_text;
    CertificateRef certificate;
    Reading reading = Reading::kProposed;
    std::vector<std::string> provenance;
  };
  std::vector<Claim> claims;

  bool claims_unique_mechanism = false;  // 触发第 3 条检查
  bool claims_full_certification = false;  // 触发第 4 条检查
};

// S = (a, C, D)。论文 §1 的输出契约。
struct Solution {
  Answer answer;
  std::vector<Chain> certified_chains;  // C
  std::vector<AdjudicationEntry> adjudication;  // D
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_LANGUAGE_H_
