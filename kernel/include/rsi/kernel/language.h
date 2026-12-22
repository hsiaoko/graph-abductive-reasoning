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

#include <cstddef>
#include <cstdint>
#include <cstdlib>  // ParseEdgeFactId 用 strtoll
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

  // 顶点类型约束，与 query_vars 等长且按下标对应。
  //
  // 必须有这一栏：FinReflectKG 的 19 种 pattern 全部带类型标注
  // （例如 PERSON -> Has_Stake_In -> ORG -> Discloses -> FIN_METRIC），
  // MatrixGraph 的 GARPatternArrays 也有 node_label_idx。
  // 缺了它，每个变量的候选就是全部顶点，既不正确也在 2.47M 顶点的图上不可行。
  //
  // kInvalidSymbol 表示该变量不受类型约束。
  std::vector<SymbolId> var_types;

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

    // claim_text 在 Answer::text 中的字符区间 [text_begin, text_end)。
    //
    // 为什么必须有区间：只检查「每条已注册 claim 都有证书」是**空转为真**的。
    // Solver 注册零条 claim 就能让 Claims(a) ⊆ Facts(C) 平凡成立，然后在
    // text 里写任何与认证内容无关的叙述。K1 照样拿分，K2 照样通过。
    // 有了区间，Kernel 才能检查「text 的非空白字符有多大比例被已注册 claim
    // 覆盖」，把「文本里存在未登记断言」变成可机器判定的事。
    //
    // 覆盖率阈值 kMinClaimTextCoverage 在 params.h，属 frozen 实例参数。
    // 代价是 Synthesis 必须逐条 claim 生成文本并记录偏移，不能自由撰写整段。
    // 论文本来就要求这一点：「These conditions constrain natural-language
    // generation by the same output contract used by the independent replay
    // checker.」
    std::size_t text_begin = 0;
    std::size_t text_end = 0;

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

// Answer::text 中被 claims 区间**并集**覆盖的非空白字符比例，∈ [0,1]。
//
// K2 的第五条检查用它与 params::kMinClaimTextCoverage 比较。
// 用并集而非各区间长度之和，因为 claim 区间允许重叠，求和会超过 1
// 从而让覆盖率检查失效。
//
// 越界或反转的区间会被跳过并追加到 violations（若给定），不参与覆盖计算。
// 静默忽略会让「区间写错」表现为「覆盖率偏低」，那会被误诊成 Solver 在
// 塞未登记断言，而真实原因是偏移算错。
//
// text 为空时返回 1.0（无可覆盖内容）。「有认证链却给空答案」属另一类违规，
// 由 K2 的其他检查负责，不在这里判。
double ClaimTextCoverage(const Answer& answer,
                         std::vector<std::string>* violations = nullptr);

// 边事实的规范标识，形如 "e(3,17,42)"（src, label, dst）。
//
// 为什么必须有这一个函数：叶前提以字符串形式出现在两处——Solver 提交
// CertifyRequest::leaf_premises，Kernel 拿它与 E_O 比对。两侧各拼一次字符串
// 就必然漂移，而漂移的后果是**所有叶前提都不在 E_O 里**，于是每个 Certify
// 都被拒，端到端跑不出任何证书。那看起来像「推理能力不足」，
// 实际是两处格式串不一致。
//
// 用 "e(...)" 前缀而不是裸 "3,17,42"，是为了将来属性事实
// （形如 "a(3,amount,100)"）能共存于同一个 E_O 集合而不歧义。
//
// **inline 定义在本头里，不放进某个 .cc**。这两个函数存在的唯一理由就是
// 「格式约定只能有一份」，而放在 .cc 里会让每个链接目标都得记得带上那个
// .cc（certificate.cc 依赖它，于是 CertificateStore / K1 两个 target 都
// 因漏链而 undefined reference）。定义在两侧共享的头里，物理上不可能
// 出现第二份实现，也就物理上不可能漂移。
inline std::string EdgeFactId(VertexId src, SymbolId label, VertexId dst) {
  return "e(" + std::to_string(src) + "," + std::to_string(label) + "," +
         std::to_string(dst) + ")";
}

// EdgeFactId 的逆。解析失败返回 false。
// 与 EdgeFactId 成对出现，避免调用方自己写解析而产生第二份格式约定。
inline bool ParseEdgeFactId(const std::string& text, VertexId* src,
                            SymbolId* label, VertexId* dst) {
  if (src == nullptr || label == nullptr || dst == nullptr) return false;
  // 严格校验形状，不用 sscanf 的宽松解析：sscanf 会把 "e(1,2,3)xyz" 也
  // 解析成功，而那意味着某个调用方拼错了格式却没人发现。
  if (text.size() < 6 || text[0] != 'e' || text[1] != '(' ||
      text.back() != ')') {
    return false;
  }
  const std::string body = text.substr(2, text.size() - 3);
  const std::size_t first = body.find(',');
  if (first == std::string::npos) return false;
  const std::size_t second = body.find(',', first + 1);
  if (second == std::string::npos) return false;
  if (body.find(',', second + 1) != std::string::npos) return false;

  const auto parse_int = [](const std::string& part, long long* out) {
    if (part.empty()) return false;
    const char* begin = part.c_str();
    char* end = nullptr;
    const long long value = std::strtoll(begin, &end, 10);
    if (end != begin + part.size()) return false;
    *out = value;
    return true;
  };
  long long a = 0;
  long long b = 0;
  long long c = 0;
  if (!parse_int(body.substr(0, first), &a)) return false;
  if (!parse_int(body.substr(first + 1, second - first - 1), &b)) return false;
  if (!parse_int(body.substr(second + 1), &c)) return false;
  *src = static_cast<VertexId>(a);
  *label = static_cast<SymbolId>(b);
  *dst = static_cast<VertexId>(c);
  return true;
}

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_LANGUAGE_H_
