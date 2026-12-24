// Solver ↔ Kernel 的窄腰接口。
//
// 这是 architecture.md §6 三个冻结点里的第一个，也是 R1 与 R3 的执行位置：
//   R1 裁决权只在 Kernel —— Solver 只能「提交候选、请求检验」，不能自判
//   R3 演化空间不得看见 golden —— 本文件里**没有任何**接口能取到 golden label、
//      A⁻_test、Q_test。隔离靠「不提供」，不靠约定。
//
// 双向：
//   SolverApi  —— Solver 调 Kernel（推理时的全部能力）
//   SolverBase —— Kernel 调 Solver（加载与驱动）
//
// Solver 全代码由 LLM 生成（architecture.md §6），但必须实现 SolverBase
// 并只经 SolverApi 与 Kernel 交互。这是 Gate A 静态校验的主要检查项。
#ifndef RSI_KERNEL_SOLVER_API_H_
#define RSI_KERNEL_SOLVER_API_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "rsi/kernel/graph.h"
#include "rsi/kernel/language.h"
#include "rsi/kernel/metric.h"
#include "rsi/kernel/types.h"

namespace rsi::kernel {

// ---------------------------------------------------------------------------
// 只读视图
// ---------------------------------------------------------------------------

// metadata S 的只读投影。论文 §5.1：
//   "the LLM reads the vertex types, edge types, and attributes in S, together
//    with the declared inventory."
//
// 这是 LLM_reason 做 metadata-guided proposal 的唯一输入来源。
// 刻意不含：任何标签、任何 golden、任何 test population。
class SchemaView {
 public:
  virtual ~SchemaView() = default;

  virtual std::vector<SymbolId> vertex_types() const = 0;
  virtual std::vector<SymbolId> edge_types() const = 0;

  // 某顶点类型上声明的属性。
  // 当前 Graph 的属性列是全局的、不按顶点类型分列，因此本方法对任何
  // vertex_type 都返回全部已声明列。这是已知的信息损失：等出现真正需要
  // 按类型区分属性的数据集时，Graph 要加分列能力，此处才有意义。
  // FinReflectKG 没有属性列（只有 entity_type 作顶点标签），故当前无影响。
  virtual std::vector<SymbolId> attributes_of(SymbolId vertex_type) const = 0;

  // 返回 AttributeKind 而不是 SymbolId：调用方需要知道的是「这个属性能不能
  // 做序比较」，那是 AttributeKind 表达的语义，不是一个类型名。
  virtual AttributeKind attribute_kind(SymbolId attribute) const = 0;

  // declared inventory：哪些 ML/similarity 模型已注册。
  // 论文 §3：模型输出只有在 registry 存在「model name + version + threshold +
  // input representation」的精确条目时才算证据。未注册的模型名不构成谓词。
  struct MlEntry {
    SymbolId model_name = kInvalidSymbol;
    SymbolId model_version = kInvalidSymbol;
    double threshold = 0.0;
    SymbolId input_representation = kInvalidSymbol;
  };
  virtual std::vector<MlEntry> ml_inventory() const = 0;

  // 图的规模信息，供调度策略使用（不含任何顶点/边数据本身）。
  virtual std::int64_t vertex_count() const = 0;
  virtual std::int64_t edge_count() const = 0;
  virtual SymbolId graph_version() const = 0;

  virtual std::string symbol_name(SymbolId id) const = 0;
};

// 账本只读投影。
//
// 为什么必须暴露：论文 §5.2 的调度需要知道预算余量；且 Gate C（成本归因守恒）
// 要求分量可见。但只给聚合量，不给逐条明细——明细属 provenance，
// 由 Kernel 落盘，Solver 不需要也不应该依赖它做决策。
class LedgerView {
 public:
  virtual ~LedgerView() = default;

  virtual double spent(CostComponent c) const = 0;
  virtual double limit(CostComponent c) const = 0;
  virtual double remaining(CostComponent c) const = 0;

  // 预留的 finalization/synthesis 预算 B_s。论文 §4：
  //   reserve 保证即使搜索预算耗尽，定稿与合成仍付得起。
  // 单独暴露是为了让 Solver 不会把 B_s 误当作可搜索预算。
  virtual double reserved_remaining(CostComponent c) const = 0;

  virtual bool search_budget_exhausted() const = 0;
};

// 控制器状态 Λ 的冻结投影。
//
// 只给聚合量。刻意不含：
//   - D 里各条目的 witness 内容（那是 provenance，不是调度依据）
//   - Q_test（永不进 Λ，论文 §6.1）
//   - golden label
//
// Kernel 所拥有的事实的只读投影。
//
// **不含**队列长度、候选池大小、incumbent 与 rival 计数。那些是 Λ 的内容，
// 按 architecture.md §3 属 Solver 自己的搜索状态，Solver 直接读它持有的 Λ。
//
// 为什么不能让 Kernel 报告它们：Kernel 不知道。要让 StateView 提供这些量只有
// 两条路——Solver 上报给 Kernel，或者 Kernel 猜。前者让 Solver 能谎报自己的
// 搜索状态，而那会让 provenance 里的状态记录不可信；后者不可能。
// 这是实现 KernelRuntime 时才发现的所有权错误：第一版把七个 Λ 字段的计数
// 与三个提议通道的产出率都放进了 StateView。
class StateView {
 public:
  virtual ~StateView() = default;

  // 证书计数。Kernel 拥有 CertificateStore，因此这些是事实而非上报值。
  virtual std::size_t certificate_count() const = 0;
  virtual std::size_t count_by_state(ApplicationState state) const = 0;
  virtual std::size_t invalidated_count() const = 0;

  // 裁决记录 D 的计数，按 objection 种类。
  virtual std::size_t adjudication_count(ObjectionKind kind) const = 0;

  // LLM guidance 计数。Kernel 执行 RequestGuidance，所以由它计数，
  // Solver 无法改写。
  //
  // 这是「fallbacks 非零则不能声称模型排序有收益」那条判据可信的前提
  // （GARAgent 的 jev_guide.md 记录过该陷阱）。若计数由 Solver 上报，
  // 一个想显得自己 guidance 有效的 Solver 只需少报 fallbacks。
  virtual std::size_t guidance_calls() const = 0;
  virtual std::size_t guidance_fallbacks() const = 0;
  virtual std::size_t guidance_rejected() const = 0;

  // Ground 与 Check 的调用次数。Kernel 侧的进度量，可用于调度，
  // 也可用来核对账本的 kGraphOp 分量是否与实际调用量相符。
  virtual std::size_t ground_calls() const = 0;
  virtual std::size_t check_calls() const = 0;
};

// ---------------------------------------------------------------------------
// Kernel 返回给 Solver 的结果
// ---------------------------------------------------------------------------

// Ground 的结果：motif 代表的候选应用集合 A(μ) 中被成功 ground 的部分。
struct GroundingResult {
  // 每个 ground 应用及其状态。论文 §6.2：通过检查的是 locally checked，
  // 假前提或无效绑定使其 refuted，证据不可得或检查未完成使其 unresolved。
  struct Application {
    std::string application_id;
    Binding binding;  // 完整 grounding
    ApplicationState state = ApplicationState::kUnchecked;
  };
  std::vector<Application> applications;

  // 匹配是否穷尽。论文附录 B：
  //   "If matching is incomplete for any required anchor, the aggregate score is
  //    unknown; a zero score requires exhaustive matching."
  // 这个标志直接决定依赖它的 metric 该返回 Value 还是 Unknown。
  bool matching_exhaustive = false;

  bool ok = false;
  std::string reason;  // 失败原因，写入 provenance
};

struct CheckResult {
  Witness witness;
  // Kernel 对该 objection 的裁决后果。论文 §6.2：
  //   "A validated objection rejects or weakens the candidate according to its
  //    type. A refuted objection has no force and leaves the candidate intact."
  // Solver 收到后果，但**不产生**后果。
  Decision decision = Decision::kPending;
  RejectCause cause = RejectCause::kRefuted;

  bool ok = false;
  std::string reason;
};

// 为一个 ground 应用申请证书。
//
// 为什么必须有这个入口：论文的证书是**自下而上**组装的（「Assembly makes an
// application certified only after every derived premise has a current DAG
// certificate and the entire dependency closure is accepted」）。而 Chain::steps
// 装的是已存在的 CertificateRef，所以 Solver 必须先逐个申请证书、再拼链。
// 缺了这一步，Chain 就无法被构造，Assemble 也就永远拿不到合法的输入。
struct CertifyRequest {
  // 来自 GroundingResult::Application::application_id。
  // 用它而不是重新提交 grounding，是为了让 Kernel 能核对
  // 「这个应用确实是它自己 ground 出来的」，防止 Solver 凭空造应用。
  std::string application_id;

  Motif motif;
  Binding grounding;  // 完整 grounding h

  // target linkage：这条应用解释的是哪个观测锚点。
  // 论文 §4 要求证书是 target-linked 的 DAG，缺这一栏无法检查。
  VertexId target_anchor = kInvalidVertex;

  // 派生前提的证书。每个都必须已是 certified，否则本应用只能是 unresolved。
  std::vector<CertificateRef> derived_premises;

  // 叶前提：直接来自掩码后证据 E_O 的事实标识。
  // 论文 §3.3 要求掩掉 F 及其 provenance 依赖项，因此这里只能是 E_O 的成员；
  // Kernel 会逐个核对，不在 E_O 里的叶前提使组装失败。
  std::vector<std::string> leaf_premises;
};

struct CertifyResult {
  CertificateRef certificate;
  ApplicationState state = ApplicationState::kUnchecked;

  bool ok = false;
  std::string reason;
};

struct AssembleResult {
  CertificateRef certificate;
  ApplicationState state = ApplicationState::kUnchecked;

  bool ok = false;
  std::string reason;  // 无环性 / target-linkage / 叶属 E_O 的失败原因
};

// K2 的结果。门槛，pass/fail，不进 fitness 分数（architecture.md §5）。
struct FinalizeResult {
  bool contract_satisfied = false;

  // 论文 §4 的四条一致性检查，逐条报告，便于诊断而非只给一个布尔。
  bool claims_backed_by_certificates = false;  // Claims(a) ⊆ Facts(C)
  bool readings_preserved = false;             // 未把 statistical 升级为 entailment
  bool rival_uniqueness_respected = false;     // 有 certified rival 时未声称唯一
  bool unresolved_acknowledged = false;        // 有相关 unresolved 时未声称完全认证
  bool replayable = false;                     // independent replay checker 通过

  // 第五条：文本覆盖率。
  //
  // 前四条都只约束**已注册的 claim**，因此 Solver 少注册 claim 就能让它们
  // 更容易通过，极端情况下注册零条 claim 使 claims_backed_by_certificates
  // 空转为真，而 text 里想写什么都行。这条补上反方向：text 的非空白字符
  // 必须有足够比例落在已注册 claim 的区间内。
  //
  // 阈值 params::kMinClaimTextCoverage，属 frozen 实例参数。
  bool claims_cover_text = false;
  double text_coverage = 0.0;  // 被 claim 区间覆盖的非空白字符比例

  std::vector<std::string> violations;
};

// ---------------------------------------------------------------------------
// LLM_reason 的受控通道
// ---------------------------------------------------------------------------
//
// 为什么 LLM 调用要经 Kernel 而不是 Solver 直接发 HTTP：
//   1. 计费：论文把 model calls 列为 B 的分量，绕过 Kernel 就绕过账本
//   2. 缓存：key 必须含 solver_version 与 prompt_version，由 Kernel 统一构造
//   3. 冷/热分离：演化期 fitness 统一走冷路径（architecture.md §6.1），
//      这个开关必须在 Kernel 手里，否则 Solver 可以偷偷用热缓存刷分
//   4. capability 隔离：Kernel 组装 prompt 上下文，能确保 golden 不进入
//
// 这是 A′ 方案里唯一跨语言的地方：Kernel（C++）经进程边界把请求交给
// Python 侧的 LLM 客户端。请求与响应都是 POD，不含推理语义。
struct GuidanceRequest {
  // 论文 §5.1：LLM 读 schema + declared inventory，提议 consequence 匹配 g(x)
  // 的模板。kind 决定请求哪一类：
  //   kProposeTemplate —— metadata-guided proposal
  //   kSchedule        —— goal / channel / candidate 三种调度（§5.2）
  //   kSynthesize      —— 答案自然语言生成（§4）
  enum class Kind : std::uint8_t { kProposeTemplate, kSchedule, kSynthesize };
  Kind kind = Kind::kProposeTemplate;

  SymbolId goal_condition = kInvalidSymbol;
  // 上下文由 Kernel 按 kind 组装；Solver 只能附加自己的提示片段，
  // 而这些片段会被完整记录进 provenance（Improver 的诊断输入）。
  std::string solver_prompt_fragment;
};

struct GuidanceResponse {
  bool ok = false;
  // 结构化结果。对 kProposeTemplate 是 Rule 列表（reading 一律为 kProposed，
  // 由 Kernel 强制——「An LLM assertion alone is not evidence」）；
  // 对 kSchedule 是 γ = ⟨rules, relations, conditions⟩；
  // 对 kSynthesize 是答案文本。
  std::vector<Rule> proposed_rules;
  std::vector<SymbolId> schedule_rules;
  std::vector<SymbolId> schedule_relations;
  std::vector<SymbolId> schedule_conditions;
  std::string text;

  // fallback 标记。论文 §5.2：guidance 用尽或禁用时退回 canonical order。
  // Kernel 置位，Solver 不可改写——StateView::guidance_fallbacks 由此累计。
  bool used_fallback = false;
  std::string error;
};

// LLM_reason 的传输层。
//
// 单独抽出接口的三个理由：
//   1. A′ 方案里真正的实现在 Python 侧，经进程边界调用，C++ 只依赖这个形状
//   2. 测试可以注入确定性假实现，否则每次跑测试都要打网络
//   3. 为空时 KernelRuntime 走论文的 canonical fallback
//      （§5.2：「If the preferred choices are exhausted, or LLM guidance is
//      disabled or has exhausted its allowance, the generator uses the
//      canonical order」），因此 LLM 不可用系统仍能跑
class GuidanceChannel {
 public:
  virtual ~GuidanceChannel() = default;
  virtual GuidanceResponse Send(const GuidanceRequest& request) = 0;
};

// ---------------------------------------------------------------------------
// SolverApi：Solver 调 Kernel
// ---------------------------------------------------------------------------

// SolverApi 的 **ABI 版本**。每次改动下面这个类的虚函数集合——增删虚函数、
// 改签名、改声明顺序——都**必须把本值 +1**。
//
// 为什么这是硬要求：插件（.so）经 vtable 调用这些虚函数，槽位偏移是在插件
// 编译期定下的。vtable 一变，「旧插件 + 新驱动」或「新插件 + 旧驱动」就会
// 调到**错误的函数**（把 CertifyRequest 当成 (Motif, size_t) 传过去），
// 实测后果是**静默 SIGSEGV，没有任何诊断信息**——看起来像 Solver 推理崩了，
// 实际是构建产物不匹配。2026-12-24 真踩过：给 Ground 加了 max_expansions
// 重载、插在 Check 之前，导致其后所有槽位后移一位；驱动没重建，于是新插件
// 全部段错误，而旧插件照常工作，一度被误诊成「certificate.cc 的 -O2 UB」。
//
// 加载器（DlopenSolverFactory::Create）会核对插件导出的 rsi_solver_abi()
// 与本值，不一致或没导出就**大声拒绝加载**并说明该重建哪一侧。
// 把常量放在这里而不是别处，是为了让任何编辑虚函数列表的人都看见它。
inline constexpr unsigned kSolverApiAbiVersion = 2;
// 版本历史：
//   1 — 初始 SolverApi（schema/ledger/state + Ground(motif)/Check/Certify/
//       Assemble/Invalidate/Charge/ChargeFinalization/Finalize/RequestGuidance）
//   2 — 新增 Ground(motif, max_expansions) 有界重载（2026-12-24，§15.23），
//       插在 Ground(motif) 之后、Check 之前 → 其后全部槽位后移一位

// 纯虚接口而非具体类，是为了让 Kernel 能在测试里替换成 mock，
// 也让 Solver 的生成代码只依赖这一个头文件（缩短编译时间，
// 见 architecture.md §6.1 对增量编译的要求）。
class SolverApi {
 public:
  SolverApi() = default;
  SolverApi(const SolverApi&) = delete;
  SolverApi& operator=(const SolverApi&) = delete;
  virtual ~SolverApi() = default;

  // --- 只读视图 -----------------------------------------------------------
  virtual const SchemaView& schema() const noexcept = 0;
  virtual const LedgerView& ledger() const noexcept = 0;
  virtual const StateView& state() const noexcept = 0;

  // --- 提议与检验 ---------------------------------------------------------

  // 提交候选 motif，拿回其 ground 应用。
  // 论文：「A proposed rule is only a candidate with predicates and bindings to
  // check.」Solver 永远只能提交候选。
  virtual GroundingResult Ground(const Motif& motif) = 0;

  // 有界 Ground：把 rooted 枚举的 expansions 上限设成 max_expansions。
  //
  // 为什么需要它（2026-12-24，§15.22）：无界 Ground(motif) 的枚举规模取决于
  // motif 里**自由变量**绑定顶点的度数——多跳链组装把 head 的 dst 变量释放后
  // 再 Ground，会枚举该顶点的**全部出边**，高度数顶点上一次就能枚举 ~100000 条、
  // 把整案 graph_op 预算（如 1350）一次烧光，且 graph_op 是在 Ground **内部**扣的，
  // Solver 拿到返回结果时预算已耗尽，连首跳已认证的链都因后续 Assemble 被
  // BudgetExhausted 挡住而丢失。Solver 此前**无法**在调用前界定这次 Ground 会多大
  // （SchemaView 只有全局 edge_count、无逐顶点出度），于是多跳延伸要么不做、要么
  // 爆预算。本重载让 Solver 把上限压到 ≤ 剩余 kGraphOp 预算，枚举到上限即停
  // （EnumerateRootedMatches 中途 Abort，只扣实际枚举数）。
  //
  // 语义：
  //   - max_expansions == 0：等价于无界 Ground(motif)，用 Kernel 默认上限
  //     （kMaxMatchExpansionsPerMetric）。
  //   - max_expansions > 0：实际上限取 min(max_expansions, Kernel 默认上限)——
  //     Solver 只能**调低**上限，不能越过 Kernel 的安全天花板。
  //   - 撞上限时返回的 GroundingResult.matching_exhaustive == false
  //     （status kBudgetExceeded），applications 是上限内的**部分**结果；
  //     Solver 须据此知道「这次枚举不完整」，不得把部分结果当穷尽。
  //   - 计费仍是实际枚举的 expansions（≤ 上限），故 Solver 传 cap ≤ 剩余预算
  //     即可保证这次 Ground 不会把预算烧穿。
  virtual GroundingResult Ground(const Motif& motif,
                                 std::size_t max_expansions) = 0;

  // 提交 objection，Kernel 用图引擎检验并裁决。
  // 论文 §6.2：Challenge Agent「neither validates objections nor decides their
  // consequences」。
  virtual CheckResult Check(const Objection& objection) = 0;

  // 为一个 ground 应用申请证书。见 CertifyRequest 的说明。
  //
  // Kernel 在这里做的检查：application_id 确实由本 Solver 的 Ground 产出、
  // grounding 与 motif 一致、每个派生前提都已 certified、每个叶前提都在 E_O 里。
  // 全部通过才给 certified，否则给 unresolved 并说明原因。
  virtual CertifyResult Certify(const CertifyRequest& request) = 0;

  // 提交链，Kernel 组装证书（无环、target-linked、叶属 E_O、依赖闭包已接受）。
  virtual AssembleResult Assemble(const Chain& chain) = 0;

  // --- 状态维护 -----------------------------------------------------------

  // 报告一个失效成因，Kernel 执行依赖失效传播。
  // 论文 §4：撤销陈旧后代证书、重开受影响目标、保留未受影响的 sibling、幂等。
  // Solver 只报成因，传播逻辑在 Kernel —— 否则 Solver 可以选择性不传播。
  virtual void Invalidate(const std::string& cause) = 0;

  // --- 记账 ---------------------------------------------------------------

  // 从搜索预算 (B − B_s) 扣费。返回 false 表示该分量已耗尽。
  //
  // 论文 §4：ledger 对每个动作至少收取 ε > 0，因此预算严格递减 → 终止。
  // amount 小于 ε 会被抬到 ε；这是 Kernel 强制的，Solver 无法通过申报 0 成本
  // 来无限循环。
  virtual bool Charge(CostComponent component, double amount) = 0;

  // 从预留预算 B_s 扣费，仅用于定稿与合成。
  // 单独的方法而非参数标志，是为了让「挪用 B_s 做搜索」在代码层面就显眼。
  virtual bool ChargeFinalization(CostComponent component, double amount) = 0;

  // --- 定稿 ---------------------------------------------------------------

  // 提交 (a, C, D)，Kernel 做 K2 输出契约检查。
  // 不返回 K1 分数——golden 贴近度只由 harness 侧计算，Solver 永远看不到。
  virtual FinalizeResult Finalize(const Solution& solution) = 0;

  // --- LLM_reason 的受控通道（计费、缓存、冷热分离均在此处发生）-----------
  virtual GuidanceResponse RequestGuidance(const GuidanceRequest& request) = 0;
};

// ---------------------------------------------------------------------------
// SolverBase：Kernel 调 Solver
// ---------------------------------------------------------------------------

// Solver 必须实现的接口。这是稳定 ABI 的一部分。
//
// 注意方向：metric 由 Kernel **索取**（MakeMetrics），不是 Solver 主动注册。
// 这样注册顺序、静态校验、容量上限检查全在 Kernel 手里，Solver 无法
// 通过注册顺序或重复注册绕过 kMaxMetrics（architecture.md §7）。
class SolverBase {
 public:
  SolverBase() = default;
  SolverBase(const SolverBase&) = delete;
  SolverBase& operator=(const SolverBase&) = delete;
  virtual ~SolverBase() = default;

  // 标识与版本，写入 provenance 与缓存 key。
  //
  // 缓存 key 必须含版本指纹（architecture.md §6.1）：
  //   (goal condition, schema fingerprint, solver_version, prompt_version)
  // 若 key 只按 goal 索引，第 n+1 代会命中第 n 代的 LLM 响应，
  // 测出的 fitness 是假的且不会被任何正确性检查发现。
  struct Identity {
    std::string solver_version;  // patch 链的哈希，不是递增整数
    std::string prompt_version;  // LLM_reason 调用配置的哈希
    std::string kernel_abi_version;
  };
  virtual Identity identity() const noexcept = 0;

  // Kernel 索取内部 metric 实现。返回数量超过 kMaxMetrics 或
  // admission_gate 类超过 kMaxAdmissionGateMetrics 时，Kernel 拒绝整个 Solver
  // （Gate A），而不是静默截断——截断会让演化压力转向"挤掉别的 metric"。
  virtual std::vector<std::unique_ptr<Metric>> MakeMetrics() = 0;

  // 跑一个实例的完整 propose–challenge–certify–repair 循环。
  //
  // 实现约束：
  //   - 只能通过 SolverApi 与 Kernel 交互，不得自行判定任何候选是否成立
  //   - 必须终止：论文 §4 的终止性依赖 ledger 的严格预算进展，
  //     因此每轮循环都要 Charge；不 Charge 的循环会被 Kernel 的看门狗中断
  //   - 不得访问文件系统或网络（LLM 调用经 SolverApi::RequestGuidance，
  //     以便计费与缓存）
  virtual Solution Run(SolverApi& api, const Observation& observation) = 0;
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_SOLVER_API_H_
