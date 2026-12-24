#include "rsi/kernel/kernel_runtime.h"

#include <unordered_map>
#include <utility>
#include <variant>

#include "rsi/kernel/params.h"
#include "rsi/kernel/predicate.h"

namespace rsi::kernel {

// ---------------------------------------------------------------------------
// SchemaView 实现
// ---------------------------------------------------------------------------

class KernelRuntime::SchemaImpl final : public SchemaView {
 public:
  SchemaImpl(const Graph& graph, const SymbolTable& symbols)
      : graph_(graph), symbols_(symbols) {}

  std::vector<SymbolId> vertex_types() const override {
    return graph_.vertex_labels();
  }
  std::vector<SymbolId> edge_types() const override {
    return graph_.edge_labels();
  }

  // Graph 的属性列是全局的、不按顶点类型分列，所以这里对任何 vertex_type
  // 都返回全部已声明列。见 solver_api.h 中该方法的注释。
  std::vector<SymbolId> attributes_of(SymbolId /*vertex_type*/) const override {
    std::vector<SymbolId> out;
    for (const AttributeColumn& col : graph_.attributes()) {
      out.push_back(col.name);
    }
    return out;
  }

  AttributeKind attribute_kind(SymbolId attribute) const override {
    const AttributeColumn* col = graph_.FindAttribute(attribute);
    // 未声明的列返回 kNumeric 而不是报错：这是给 LLM 看的 schema 视图，
    // 而「不存在」已经由 attributes_of 不包含它来表达。
    if (col == nullptr) return AttributeKind::kNumeric;
    return col->kind;
  }

  // 本版没有 ML 注册表，返回空。返回空而不是造一个假条目，
  // 因为 declared inventory 为空时 LLM 就不该提出 M(x,y,l) 谓词，
  // 而提出后也会被判 kUnevaluable。
  std::vector<MlEntry> ml_inventory() const override { return {}; }

  std::int64_t vertex_count() const override {
    return static_cast<std::int64_t>(graph_.vertex_count());
  }
  std::int64_t edge_count() const override {
    return static_cast<std::int64_t>(graph_.edge_count());
  }
  SymbolId graph_version() const override { return graph_.graph_version(); }
  std::string symbol_name(SymbolId id) const override {
    return std::string(symbols_.Name(id));
  }

 private:
  const Graph& graph_;
  const SymbolTable& symbols_;
};

// ---------------------------------------------------------------------------
// StateView 实现
// ---------------------------------------------------------------------------

class KernelRuntime::StateImpl final : public StateView {
 public:
  StateImpl(const CertificateStore& store, const KernelRuntime& runtime)
      : store_(store), runtime_(runtime) {}

  std::size_t certificate_count() const override { return store_.size(); }

  std::size_t count_by_state(ApplicationState wanted) const override {
    std::size_t n = 0;
    for (std::size_t i = 0; i < store_.size(); ++i) {
      // CertificateStore 没有暴露按下标遍历的接口，这里经 Find 逐个查。
      // 证书数量在单轮推理内是个位到几百，线性扫描可接受；
      // 若日后成为热点，应给 store 加一个迭代接口而不是在这里缓存。
      const CertificateNode* node = store_.Find(CertificateRef{
          static_cast<std::int64_t>(i)});
      if (node != nullptr && store_.state(CertificateRef{
                                 static_cast<std::int64_t>(i)}) == wanted) {
        ++n;
      }
    }
    return n;
  }

  std::size_t invalidated_count() const override {
    std::size_t n = 0;
    for (std::size_t i = 0; i < store_.size(); ++i) {
      const CertificateNode* node =
          store_.Find(CertificateRef{static_cast<std::int64_t>(i)});
      if (node != nullptr && !node->invalidated_by.empty()) ++n;
    }
    return n;
  }

  // 裁决记录 D 由 harness 在 Finalize 后聚合，运行中 Kernel 只记调用计数。
  // 返回 0 而不是猜测：一个假的计数比一个明显缺失的计数更危险。
  std::size_t adjudication_count(ObjectionKind /*kind*/) const override {
    return 0;
  }

  std::size_t guidance_calls() const override { return runtime_.guidance_calls_; }
  std::size_t guidance_fallbacks() const override {
    return runtime_.guidance_fallbacks_;
  }
  std::size_t guidance_rejected() const override {
    return runtime_.guidance_rejected_;
  }
  std::size_t ground_calls() const override { return runtime_.ground_calls_; }
  std::size_t check_calls() const override { return runtime_.check_calls_; }

 private:
  const CertificateStore& store_;
  const KernelRuntime& runtime_;
};

// ---------------------------------------------------------------------------
// KernelRuntime
// ---------------------------------------------------------------------------

KernelRuntime::KernelRuntime(Deps deps) : deps_(std::move(deps)) {
  schema_impl_ = std::make_unique<SchemaImpl>(*deps_.graph, *deps_.symbols);
  state_impl_ =
      std::make_unique<StateImpl>(*deps_.certificates, *this);
}

KernelRuntime::~KernelRuntime() = default;

const SchemaView& KernelRuntime::schema() const noexcept {
  return *schema_impl_;
}

const LedgerView& KernelRuntime::ledger() const noexcept {
  return *deps_.ledger;
}

const StateView& KernelRuntime::state() const noexcept {
  return *state_impl_;
}

namespace {

// 预算耗尽时的前置拦截。
//
// 这是终止性的**执行点**，不是记账。只记账不拦截的话，
// 「运行时看门狗会中断 Solver」就只是一句说法：Solver 可以继续调用
// Kernel，而 Kernel 会继续干活并把费用记在已经为 0 的账上。
// 拦在这里之后，预算一旦耗尽，任何昂贵操作都立即返回失败，
// Solver 除了 Finalize（走预留 B_s）之外无事可做，循环必然收敛。
//
// Finalize 刻意不拦：论文要求预留 B_s 保证搜索预算耗尽后仍能完成定稿，
// 拦住它会让一个正常跑完搜索的 Solver 交不出答案。
bool BudgetExhausted(const Ledger* ledger, std::string* reason) {
  if (ledger != nullptr && ledger->search_budget_exhausted()) {
    *reason = "搜索预算已耗尽";
    return true;
  }
  return false;
}

}  // namespace

GroundingResult KernelRuntime::Ground(const Motif& motif) {
  // 无界版委托给有界版，cap=0 表示用 Kernel 默认上限。
  return Ground(motif, /*max_expansions=*/0);
}

GroundingResult KernelRuntime::Ground(const Motif& motif,
                                      std::size_t max_expansions) {
  WallGuard wall(this, KernelPhase::kGround, false);
  GroundingResult out;
  ++ground_calls_;

  auto fail = [&out](const std::string& reason) {
    out.ok = false;
    out.reason = reason;
    return out;
  };
  if (deps_.graph == nullptr || deps_.certificates == nullptr) {
    return fail("KernelRuntime 依赖未装配");
  }
  if (BudgetExhausted(deps_.ledger, &out.reason)) return fail(out.reason);

  const Pattern& pattern = motif.rule.pattern;
  if (pattern.root_var < 0 ||
      static_cast<std::size_t>(pattern.root_var) >= pattern.query_vars.size()) {
    return fail("motif 的 root_var 越界");
  }
  // Ground 需要一个 rooted motif：论文的 A(μ) 是「与 θ 一致的完整 grounding」
  // 的集合，而枚举必须从一个确定的根出发。提议流程里模板先绑定到观测锚点
  // 才成为 motif，因此到这一步根必然已绑定；未绑定说明调用方跳过了绑定。
  const auto root = motif.theta.Lookup(pattern.root_var);
  if (!root.has_value()) {
    return fail("motif 未绑定根变量；Ground 需要一个 rooted motif");
  }

  // 有界 Ground：Solver 可把枚举上限压到 ≤ 剩余 kGraphOp 预算，枚举到上限即停
  // （EnumerateRootedMatches 中途 Abort、只扣实际枚举数）。cap=0 用 Kernel 默认；
  // cap>0 时只能调低、不能越过 Kernel 安全天花板。
  //
  // off-by-one 补偿：枚举器是「++expansions 后查 expansions > cap 才 Abort」，
  // 故撞 cap 时实际扣费 = cap+1（多做一次扩展才检测到超限）。要让 API 契约
  // 「传 M → graph_op 扣费 ≤ M」成立（Solver 据此传 M = 剩余预算就不会烧穿），
  // 这里把内部 cap 设成 M−1，扣费即 (M−1)+1 = M。只动有界路径，不碰 frozen
  // 枚举器本身（无界 Ground 与 metric 路径的既有 cap 语义不变）。
  MatchOptions opts = deps_.match_options;
  if (max_expansions > 0) {
    const std::size_t internal_cap = max_expansions - 1;
    if (internal_cap < opts.max_expansions) {
      opts.max_expansions = internal_cap;
    }
  }
  const EnumerationResult enumerated =
      EnumerateRootedMatches(*deps_.graph, pattern, motif.theta, *root,
                             opts, /*collect=*/true);

  out.matching_exhaustive = (enumerated.status == MatchStatus::kComplete);
  if (enumerated.status == MatchStatus::kUnevaluable) {
    return fail("模式含不可求值的谓词（ML 谓词未注册 / 属性列未声明 / "
                "类别属性上用序比较 / 常量无法解析）");
  }

  // 计费按实际工作量，不按调用次数。
  //
  // Ground 是整个系统里最贵的操作（在 491K 顶点的图上做 rooted 枚举），
  // 而它此前完全不计费——一个 Solver 可以无限次调用它，预算永不递减，
  // 论文的终止性保证当场失效。这是接线之前最严重的一个洞。
  if (deps_.ledger != nullptr) {
    deps_.ledger->Charge(CostComponent::kGraphOp,
                         static_cast<double>(enumerated.expansions));
    deps_.ledger->Charge(CostComponent::kPredicateEval,
                         static_cast<double>(enumerated.predicate_checks));
  }
  // 记录单次 Ground 的最大枚举规模，供 harness 填 RunResult、让诊断能区分
  // 「一次枚举爆炸」与「多次廉价枚举累积」（两者 spent[kGraphOp] 总量相同、
  // 修法相反）。无论账本是否装配都记——它是诊断量，不是计费量。
  const double expansions = static_cast<double>(enumerated.expansions);
  if (expansions > max_ground_expansions_) {
    max_ground_expansions_ = expansions;
  }

  out.applications.reserve(enumerated.hits.size());
  for (const MatchHit& hit : enumerated.hits) {
    GroundingResult::Application app;
    app.application_id = "app_" + std::to_string(next_application_id_++);
    app.binding = hit.grounding;
    // 论文的三态映射：通过检查 = locally checked；假前提或无效绑定 = refuted；
    // 证据不可得或检查未完成 = unresolved。MatchHit::x_unknown 用来区分后两者，
    // 因为二者后果不同——refuted 触发依赖失效传播，unresolved 只是挂起。
    if (hit.satisfies_x) {
      app.state = ApplicationState::kLocallyChecked;
    } else if (hit.x_unknown) {
      app.state = ApplicationState::kUnresolved;
    } else {
      app.state = ApplicationState::kRefuted;
    }
    // 登记进 CertificateStore，使后续 Certify 能核对来源。
    // 只有 locally checked 的应用值得登记：refuted 的登记了也发不出证书，
    // unresolved 的等证据到位后会由新一轮 Ground 重新产出。
    if (app.state == ApplicationState::kLocallyChecked) {
      deps_.certificates->RegisterGroundedApplication(app.application_id, motif,
                                                      app.binding);
    }
    out.applications.push_back(std::move(app));
  }

  out.ok = true;
  return out;
}

CheckResult KernelRuntime::Check(const Objection& objection) {
  WallGuard wall(this, KernelPhase::kCheck, false);
  CheckResult out;
  ++check_calls_;

  if (BudgetExhausted(deps_.ledger, &out.reason)) {
    out.ok = false;
    return out;
  }

  // 统一契约：objection.assertion 里的原子是**若全部成立则该 objection 成立**
  // 的条件。这样 Kernel 不需要为五种 objection 各写一套语义，
  // 而 Challenge Agent 构造 objection 时已经把「什么算反驳」编码进了断言。
  //
  // 裁决权仍在 Kernel：Solver 只能提出断言，判定由 EvalAtom 做。
  switch (objection.kind) {
    case ObjectionKind::kPremise:
    case ObjectionKind::kBinding:
    case ObjectionKind::kCounterexample:
      break;
    case ObjectionKind::kControl:
    case ObjectionKind::kRival:
      // 这两类需要 Kernel 侧尚未建成的支持：kControl 需要按 motif 遍历
      // A⁻_vis 并统计（d_ctrl 的同一次计算），kRival 需要在已认证链集合里
      // 查同根不同依赖集的链。返回 kUnavailable 而不是 kRefuted——
      // 论文规定「An unresolved objection cannot count as a successful
      // defense of the candidate」，把未实现报成「反驳失败」会让候选
      // 白拿一次成功防御。
      out.ok = true;
      out.witness.verdict = WitnessVerdict::kUnavailable;
      out.decision = Decision::kPending;
      out.reason = "该 objection 类型所需的 Kernel 支持尚未实现";
      return out;
  }

  if (deps_.graph == nullptr) {
    out.ok = false;
    out.reason = "KernelRuntime 依赖未装配";
    return out;
  }

  bool all_true = true;
  for (const Atom& atom : objection.assertion) {
    // 按原子的种类分别计费：边原子的成本是图查找（kGraphOp），
    // 属性原子的成本是取值加比较（kPredicateEval）。
    // 混成一个分量会让 Gate C 的归因守恒检查失去意义——
    // 那正是 GARAgent 把 HDC encode 记进 generation_wall 而非 score_wall
    // 导致一次误诊并回退一个方向的同类问题。
    if (deps_.ledger != nullptr) {
      const bool is_edge =
          std::get_if<EdgePredicate>(&atom.body) != nullptr;
      deps_.ledger->Charge(is_edge ? CostComponent::kGraphOp
                                   : CostComponent::kPredicateEval,
                           1.0);
    }
    AtomTruth truth = AtomTruth::kUnknown;
    if (!EvalAtom(*deps_.graph, atom, objection.binding, &truth)) {
      out.ok = true;
      out.witness.verdict = WitnessVerdict::kUnavailable;
      out.decision = Decision::kPending;
      out.reason = "objection 含不可求值的原子";
      return out;
    }
    const AtomTruth effective = atom.negated ? NegateTruth(truth) : truth;
    if (effective == AtomTruth::kUnknown) {
      out.ok = true;
      out.witness.verdict = WitnessVerdict::kUnavailable;
      out.decision = Decision::kPending;
      out.reason = "证据不可得，objection 与应用同时挂起";
      return out;
    }
    if (effective != AtomTruth::kTrue) all_true = false;
  }

  out.ok = true;
  out.witness.evidence = objection.binding;
  if (all_true) {
    // objection 成立：按类型决定后果。
    out.witness.verdict = WitnessVerdict::kValidated;
    out.decision = Decision::kReject;
    out.cause = RejectCause::kRefuted;
  } else {
    // objection 不成立，候选完好。论文：「A refuted objection has no force
    // and leaves the candidate intact.」
    out.witness.verdict = WitnessVerdict::kRefuted;
    out.decision = Decision::kAccept;
  }
  return out;
}

CertifyResult KernelRuntime::Certify(const CertifyRequest& request) {
  WallGuard wall(this, KernelPhase::kCertify, false);
  std::string reason;
  if (BudgetExhausted(deps_.ledger, &reason)) {
    CertifyResult blocked;
    blocked.ok = false;
    blocked.reason = reason;
    return blocked;
  }
  CertifyResult result = deps_.certificates->Certify(request);
  if (deps_.ledger != nullptr) {
    deps_.ledger->Charge(
        CostComponent::kPredicateEval,
        static_cast<double>(deps_.certificates->last_cost().predicate_checks));
    // 首张证书发出时快照账本。必须在上面那次 Charge **之后**取，
    // 否则快照会少算本次证书自己的谓词求值开销，
    // 于是「首个成功之后的花费」被系统性地多算一笔。
    if (!have_first_cert_spent_ && result.ok &&
        result.state == ApplicationState::kCertified) {
      deps_.ledger->ExportSpent(first_cert_spent_);
      have_first_cert_spent_ = true;
    }
  }
  return result;
}

AssembleResult KernelRuntime::Assemble(const Chain& chain) {
  WallGuard wall(this, KernelPhase::kAssemble, false);
  AssembleResult out;
  std::string reason;
  if (BudgetExhausted(deps_.ledger, &reason)) {
    out.ok = false;
    out.reason = reason;
    return out;
  }
  const bool assembled = deps_.certificates->AssembleChain(chain, &reason);
  // 按闭包节点数计费而不是按 chain.steps.size()：一条链引用一个深依赖的
  // 证书与引用一个叶证书，steps 数相同而实际检查量差很多。
  if (deps_.ledger != nullptr) {
    deps_.ledger->Charge(
        CostComponent::kCertificate,
        static_cast<double>(deps_.certificates->last_cost().closure_nodes));
  }
  if (assembled) {
    out.ok = true;
    out.state = ApplicationState::kCertified;
    // 链级证书复用最后一个 step 的 ref 作为链的标识。
    // 链本身不是新证书，它的合法性来自闭包内每个节点已 certified。
    out.certificate = chain.steps.empty() ? CertificateRef{} : chain.steps.back();
    return out;
  }
  out.ok = false;
  out.reason = reason;
  return out;
}

void KernelRuntime::Invalidate(const std::string& cause) {
  WallGuard wall(this, KernelPhase::kInvalidate, false);
  last_invalidated_ = deps_.certificates->Invalidate(cause);
  // 失效传播本身要计费：论文 §4 把 invalidation 列为 ledger 的一个收费项。
  // 不计费的话，一个频繁触发失效的 Solver 可以把成本藏在这个动作里。
  if (deps_.ledger != nullptr && last_invalidated_ > 0) {
    deps_.ledger->Charge(CostComponent::kInvalidation,
                         static_cast<double>(last_invalidated_));
  }
}

bool KernelRuntime::Charge(CostComponent component, double amount) {
  // kWall 由 Kernel 独家记账，Solver 申报一律拒绝。
  //
  // 墙钟只能由 Kernel 在 WallGuard 里按实测毫秒记（见 AccountWall）：
  // Solver 测不到 Kernel 内部的耗时，而让它自报等于开两个口子——
  // 报 0 就把成本挪进不计费桶（正是 §8.2 引的 GARAgent 教训的形态），
  // 报非 0 就与 Kernel 的实测值重复计数，Gate C 的守恒比例随之失真。
  // 实测该失真是每案固定 1.0 ms 的偏移，在总墙钟只有几毫秒的小案上
  // 足以把比例从 0.999 压到 0.5 以下。
  //
  // 返回 false 而不另设错误通道：Charge 的契约本来就是「false = 没扣下」，
  // 而正确的 Solver 根本不会去扣 kWall。
  if (component == CostComponent::kWall) return false;
  return deps_.ledger->Charge(component, amount);
}

bool KernelRuntime::ChargeFinalization(CostComponent component, double amount) {
  if (component == CostComponent::kWall) return false;  // 同 Charge
  return deps_.ledger->ChargeFinalization(component, amount);
}

FinalizeResult KernelRuntime::Finalize(const Solution& solution) {
  WallGuard wall(this, KernelPhase::kFinalize, true);
  FinalizeResult out;
  auto violate = [&out](const std::string& msg) {
    out.violations.push_back(msg);
  };

  // 定稿从预留预算 B_s 扣，不从搜索预算扣，且**不做预算拦截**。
  // 论文要求预留保证搜索预算耗尽后仍付得起 finalization 与 synthesis；
  // 若在这里拦截，一个正常跑完搜索的 Solver 就交不出答案，
  // 而它会看起来像「K2 失败」，实际是预算被搜索吃光了。
  auto charge_final = [this](CostComponent c, double amount) {
    if (deps_.ledger != nullptr) deps_.ledger->ChargeFinalization(c, amount);
  };

  // --- 1. Claims(a) ⊆ Facts(C) ---
  // 每条断言必须引用一个存在、未撤销、且状态为 certified 的证书。
  out.claims_backed_by_certificates = true;
  for (const Answer::Claim& claim : solution.answer.claims) {
    const CertificateNode* node = deps_.certificates->Find(claim.certificate);
    if (node == nullptr) {
      out.claims_backed_by_certificates = false;
      violate("断言引用了不存在的证书");
      continue;
    }
    if (deps_.certificates->state(claim.certificate) !=
        ApplicationState::kCertified) {
      out.claims_backed_by_certificates = false;
      violate("断言引用的证书不是 certified（可能已撤销）");
    }
  }

  // --- 2. 读法未被升级 ---
  // Σ_tr = ∅ 时任何 kTrusted 读法都是把经验规律说成演绎蕴含。
  out.readings_preserved = true;
  for (const Answer::Claim& claim : solution.answer.claims) {
    if (deps_.trusted_rules_empty && claim.reading == Reading::kTrusted) {
      out.readings_preserved = false;
      violate("Σ_tr 为空却出现 kTrusted 读法的断言");
    }
    const CertificateNode* node = deps_.certificates->Find(claim.certificate);
    if (node == nullptr) continue;
    // 断言声称的读法不得强于底层规则的读法。
    // kProposed < kStatistical < kTrusted，因此数值比较即可。
    if (static_cast<std::uint8_t>(claim.reading) >
        static_cast<std::uint8_t>(node->motif.rule.reading)) {
      out.readings_preserved = false;
      violate("断言读法强于其证书所依据规则的读法");
    }
  }

  // --- 3. 有 certified rival 时不得声称机制唯一 ---
  out.rival_uniqueness_respected = true;
  if (solution.answer.claims_unique_mechanism) {
    for (const AdjudicationEntry& entry : solution.adjudication) {
      if (entry.kind == ObjectionKind::kRival &&
          entry.state == ApplicationState::kCertified) {
        out.rival_uniqueness_respected = false;
        violate("存在 certified rival 却声称机制唯一");
        break;
      }
    }
  }

  // --- 4. 有相关 unresolved 时不得声称完全认证 ---
  out.unresolved_acknowledged = true;
  if (solution.answer.claims_full_certification) {
    for (const AdjudicationEntry& entry : solution.adjudication) {
      if (entry.state == ApplicationState::kUnresolved) {
        out.unresolved_acknowledged = false;
        violate("存在 unresolved 记录却声称完全认证");
        break;
      }
    }
  }

  // --- 5. 可重放 ---
  out.replayable = true;
  {
    std::string reason;
    for (const Chain& chain : solution.certified_chains) {
      for (const CertificateRef step : chain.steps) {
        const bool replayed = deps_.certificates->Replay(step, &reason);
        charge_final(CostComponent::kPredicateEval,
                     static_cast<double>(
                         deps_.certificates->last_cost().predicate_checks));
        charge_final(CostComponent::kCertificate, 1.0);
        if (!replayed) {
          out.replayable = false;
          violate("证书重放失败：" + reason);
        }
      }
    }
  }
  // 每条断言的证书查找也要计费，否则「引用大量证书」这个成本是免费的。
  //
  // claims 为空时传入 0.0，会被账本的 ε 下界抬到 ε：即 Finalize 无论如何
  // 都在 kCertificate 上至少花 ε。这是**刻意**的结果而不是意外——
  // 否则一个反复调用 Finalize 的 Solver 在「零断言」这条路径上是免费的，
  // 而论文 §4 的终止性依赖每个动作都严格花费 ε。
  charge_final(CostComponent::kCertificate,
               static_cast<double>(solution.answer.claims.size()));

  // --- 6. 文本覆盖率 ---
  // 前五条都只约束已注册的 claim，因此注册零条 claim 就能让它们平凡通过，
  // 而 text 里可以写任何与认证内容无关的叙述。这一条堵那个洞。
  out.text_coverage = ClaimTextCoverage(solution.answer, &out.violations);
  out.claims_cover_text =
      out.text_coverage >= params::kMinClaimTextCoverage;

  out.contract_satisfied = out.claims_backed_by_certificates &&
                           out.readings_preserved &&
                           out.rival_uniqueness_respected &&
                           out.unresolved_acknowledged && out.replayable &&
                           out.claims_cover_text;

  // 记下**被检查的这一份**。harness 评分只认它，不认 Solver::Run 的返回值
  // ——两者是独立通道，否则 Finalize(A) 通过后 return B 就能让 K1 算在
  // 一份从未过 K2 的产物上。见 kernel_runtime.h 的 finalized_solution()。
  ++finalize_calls_;
  last_finalize_ = out;
  finalized_solution_ = solution;
  return out;
}

void KernelRuntime::AccountSolverGap(
    std::chrono::steady_clock::time_point now, bool finalization) {
  if (!last_call_end_.has_value()) return;  // 首次调用之前不计
  const double ms = std::chrono::duration<double, std::milli>(
                        now - last_call_end_.value())
                        .count();
  if (ms <= 0.0) return;
  // 记进 kSolverSide 桶并按毫秒计费。这一段是 Solver 自己的计算，
  // 此前完全不计费——把它免费留给 Solver，等于开一个「挪成本」的口子。
  AccountWall(KernelPhase::kSolverSide, ms, finalization);
}

void KernelRuntime::AccountWall(KernelPhase phase, double ms,
                                bool finalization) {
  if (!IsValidKernelPhase(phase)) return;  // 哨兵不得写入数组
  const std::size_t i = static_cast<std::size_t>(phase);
  phase_wall_ms_[i] += ms;
  if (deps_.ledger == nullptr) return;
  // 按实测毫秒记 kWall。ε 下界对 kWall 豁免（见 Ledger::EpsilonFor），
  // 否则一次 0.02 ms 的调用会被抬成 1.0 ms，「按毫秒记账」退化成
  // 「按次数记账」，Gate C 的守恒比例就永远算不对。
  if (finalization) {
    deps_.ledger->ChargeFinalization(CostComponent::kWall, ms);
  } else {
    deps_.ledger->Charge(CostComponent::kWall, ms);
  }
}

GuidanceResponse KernelRuntime::RequestGuidance(
    const GuidanceRequest& request) {
  WallGuard wall(this, KernelPhase::kGuidance, false);
  ++guidance_calls_;

  GuidanceResponse response;
  if (deps_.guidance == nullptr) {
    // canonical fallback。论文 §5.2 要求这条路径存在：LLM 不可用时系统仍能跑。
    response.ok = true;
    response.used_fallback = true;
    ++guidance_fallbacks_;
    return response;
  }

  response = deps_.guidance->Send(request);
  if (!response.ok) {
    ++guidance_rejected_;
    // 失败也走 fallback，而不是把错误抛给 Solver。
    // 否则一个网络抖动就会让整轮推理失败，而论文的设计是退化到 canonical order。
    response.used_fallback = true;
    ++guidance_fallbacks_;
    return response;
  }

  // LLM 提议的规则一律降级为 kProposed。
  // 论文：「An LLM assertion alone is not evidence.」
  // 这一步必须由 Kernel 做而不是信任 Solver 转述，否则 Solver 可以把
  // LLM 的提议标成 kStatistical 甚至 kTrusted，从而绕过检验。
  for (Rule& rule : response.proposed_rules) {
    rule.reading = Reading::kProposed;
    rule.source = "llm";
  }

  // 计费：model calls 是预算向量 B 的一个分量。
  if (deps_.ledger != nullptr) {
    deps_.ledger->Charge(CostComponent::kModelCall, 1.0);
  }
  return response;
}

}  // namespace rsi::kernel
