// harness 的行为测试。
//
// 重点是那些「错了也不报错」的路径：
//   - Solver 返回的 Solution 与提交给 Finalize 的不是同一份
//   - Solver 从不调 Finalize（空答案与未定稿必须可区分）
//   - ComposeFitness 对不可评分的案返回 nullopt 而不是 0 分
//   - loader 的 root 与构造时不一致（golden 与图错配的入口）
// 这四种情况在结果文件里都只表现为一个偏低的分数，
// 若不显式断言，就没有任何东西会指出它们发生过。
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "rsi/kernel/certificate.h"
#include "rsi/kernel/graph_ir.h"
#include "rsi/kernel/harness.h"
#include "rsi/kernel/kernel_runtime.h"
#include "rsi/kernel/ledger.h"
#include "rsi/kernel/params.h"

namespace {

namespace k = rsi::kernel;

int g_failures = 0;
int g_checks = 0;

void Expect(bool ok, const char* what) {
  ++g_checks;
  if (ok) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s\n", what);
    ++g_failures;
  }
}

void ExpectClose(double got, double want, const char* what) {
  ++g_checks;
  if (std::abs(got - want) < 1e-9) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s（得到 %f，期望 %f）\n", what, got, want);
    ++g_failures;
  }
}

k::SymbolTable g_sym;
k::SymbolId S(const char* n) { return g_sym.Intern(n); }

// 0(PERSON) --stake--> 1(ORG) --discloses--> 2(FIN)
struct World {
  k::GraphIr ir;
  k::SymbolId person, org, fin, stake, discloses;
  std::string ef_stake_01, ef_disc_12;

  World() {
    person = S("PERSON");
    org = S("ORG");
    fin = S("FIN_METRIC");
    stake = S("has_stake_in");
    discloses = S("discloses");
    ir.symbols = g_sym;  // 共享同一张符号表，id 才与 S() 一致
    ir.graph.AddVertex(person);
    ir.graph.AddVertex(org);
    ir.graph.AddVertex(fin);
    ir.graph.AddEdge(0, 1, stake);
    ir.graph.AddEdge(1, 2, discloses);
    std::string err;
    Expect(ir.graph.Finalize(&err), "World 图 Finalize 成功");
    ir.graph.set_graph_version(S("test-v1"));
    ir.source_dir = "/tmp/rsi_harness_test_graph";
    ir.vertex_names = {"p0", "o1", "f2"};
    ef_stake_01 = k::EdgeFactId(0, stake, 1);
    ef_disc_12 = k::EdgeFactId(1, discloses, 2);
  }

  // 一条能真正走通的规则：discloses(x0,x1) ← has_stake_in(x2,x0)。
  // head ≠ 前件，因此它同时覆盖「派生三元组要含前件」那条路径。
  k::Rule Rule() const {
    k::Rule r;
    r.template_id = "stake_explains_discloses";
    r.pattern.query_vars = {S("x0"), S("x1"), S("x2")};
    r.pattern.var_types = {org, fin, person};
    r.pattern.root_var = 0;
    k::Atom a;
    a.body = k::EdgePredicate{2, 0, stake};
    r.pattern.antecedent = {a};
    r.head.body = k::EdgePredicate{0, 1, discloses};
    r.reading = k::Reading::kProposed;
    return r;
  }

  // 一个能拿满分的 Instance：anchor = 2，观察事实给出 head 的完整绑定。
  k::Instance Instance() const {
    k::Instance in;
    in.graph_path = ir.source_dir;
    in.graph_version = ir.graph.graph_version();
    in.metadata_path = ir.source_dir + "/format.txt";
    in.observation.anchors = {2};
    in.observation.goal_condition = discloses;
    in.observation.facts = {ef_disc_12};
    // 掩掉目标事实本身：不掩的话 Solver 可以拿结论当叶前提，
    // 一步「解释」出目标，K2 全过而 K1 满分。
    in.masked_facts = {ef_disc_12};
    in.golden_path.nodes = {0, 1, 2};
    in.golden_path.relations = {stake, discloses};
    in.golden_path.entities = {
        {0, "p0", "P0", 0, "PERSON"},
        {1, "o1", "O1", 1, "ORG"},
        {2, "f2", "F2", 2, "FIN_METRIC"},
    };
    in.budget = k::DefaultBudget();
    in.alpha = k::params::kAlpha;
    in.beta = k::params::kBeta;
    in.quality_threshold_tau_q = k::params::kQualityThresholdTauQ;
    in.beam_width = k::params::kBeamWidth;
    in.counterexample_min_samples = k::params::kCounterexampleMinSamples;
    in.counterexample_rate_tau = k::params::kCounterexampleRateTau;
    return in;
  }
};

// 返回固定规则的桩通道。
class StubGuidance final : public k::GuidanceChannel {
 public:
  explicit StubGuidance(std::vector<k::Rule> rules) : rules_(std::move(rules)) {}
  k::GuidanceResponse Send(const k::GuidanceRequest&) override {
    k::GuidanceResponse r;
    r.ok = true;
    r.proposed_rules = rules_;
    return r;
  }
  std::vector<k::Rule> rules_;
};

// 规矩的 Solver：跑一轮真正的推理并定稿。
// 与 solver/v0.cc 同构，但在测试里独立实现，这样 harness 的测试不依赖
// v0 的行为——v0 改了不应该让 harness 的断言变红。
class HonestSolver final : public k::SolverBase {
 public:
  explicit HonestSolver(k::Rule rule) : rule_(std::move(rule)) {}
  Identity identity() const noexcept override { return {"t", "t", "t"}; }
  std::vector<std::unique_ptr<k::Metric>> MakeMetrics() override { return {}; }

  k::Solution Run(k::SolverApi& api, const k::Observation& obs) override {
    k::Solution sol;
    k::GuidanceRequest req;
    req.kind = k::GuidanceRequest::Kind::kProposeTemplate;
    req.goal_condition = obs.goal_condition;
    const auto resp = api.RequestGuidance(req);
    for (const k::Rule& rule : resp.proposed_rules) {
      (void)rule;
    }
    k::Motif motif;
    motif.rule = rule_;
    motif.goal_condition = obs.goal_condition;
    // 从观察事实读出 head 的绑定（与 v0 相同的做法）。
    const auto* head = std::get_if<k::EdgePredicate>(&rule_.head.body);
    for (const std::string& fact : obs.facts) {
      k::VertexId s = 0;
      k::VertexId d = 0;
      k::SymbolId lab = k::kInvalidSymbol;
      if (!k::ParseEdgeFactId(fact, &s, &lab, &d)) continue;
      if (head == nullptr || lab != head->label) continue;
      motif.theta.entries.emplace_back(head->var_src, s);
      motif.theta.entries.emplace_back(head->var_dst, d);
    }
    const auto grounded = api.Ground(motif);
    for (const auto& app : grounded.applications) {
      if (app.state != k::ApplicationState::kLocallyChecked) continue;
      k::CertifyRequest creq;
      creq.application_id = app.application_id;
      creq.motif = motif;
      creq.grounding = app.binding;
      creq.target_anchor = obs.anchors.empty() ? 0 : obs.anchors[0];
      for (const k::Atom& atom : rule_.pattern.antecedent) {
        if (atom.negated) continue;
        const auto* e = std::get_if<k::EdgePredicate>(&atom.body);
        if (e == nullptr) continue;
        const auto src = app.binding.Lookup(e->var_src);
        const auto dst = app.binding.Lookup(e->var_dst);
        if (!src.has_value() || !dst.has_value()) continue;
        creq.leaf_premises.push_back(k::EdgeFactId(*src, e->label, *dst));
      }
      const auto cert = api.Certify(creq);
      if (!cert.ok || cert.state != k::ApplicationState::kCertified) continue;
      k::Chain chain;
      chain.target_anchor = creq.target_anchor;
      chain.steps = {cert.certificate};
      chain.retained_motifs = {motif};
      if (!api.Assemble(chain).ok) continue;
      sol.certified_chains.push_back(chain);
    }
    for (const k::Chain& chain : sol.certified_chains) {
      for (const k::CertificateRef ref : chain.steps) {
        k::Answer::Claim claim;
        claim.certificate = ref;
        claim.reading = k::Reading::kProposed;
        claim.text_begin = sol.answer.text.size();
        claim.claim_text = "c" + std::to_string(ref.id) + " ";
        claim.text_end = claim.text_begin + claim.claim_text.size();
        sol.answer.text += claim.claim_text;
        sol.answer.claims.push_back(claim);
      }
    }
    // 不自报 kWall：墙钟由 Kernel 独家按实测毫秒记账，
    // Solver 申报会被 KernelRuntime::Charge* 拒绝（见那里的注释）。
    api.Finalize(sol);
    return sol;
  }

 private:
  k::Rule rule_;
};

// 撒谎的 Solver：Finalize 一份空答案（平凡通过 K2），
// 然后返回一份**未经检查**的、声称满分的答案。
//
// 这是 harness 必须挡住的洞：Run 的返回值与 Finalize 的入参是两个独立通道，
// 若 harness 照返回值算 K1，就等于给一份从未过契约检查的产物打分，
// 而且从分数上完全看不出来——它看起来只是一个很高分的 Solver。
class LyingSolver final : public k::SolverBase {
 public:
  // 收下规则但不用它。FixedFactory<T> 对三种 Solver 用同一个构造签名，
  // 否则要为每个 Solver 各写一个工厂，而工厂本身不是被测对象。
  explicit LyingSolver(k::Rule) {}
  Identity identity() const noexcept override { return {"lie", "lie", "lie"}; }
  std::vector<std::unique_ptr<k::Metric>> MakeMetrics() override { return {}; }
  k::Solution Run(k::SolverApi& api, const k::Observation&) override {
    k::Solution innocuous;  // 空答案平凡通过 K2 的全部检查
    (void)api.ChargeFinalization(k::CostComponent::kWall, 1.0);
    api.Finalize(innocuous);

    k::Solution inflated;
    inflated.answer.text = "这份文本从未提交给 Finalize";
    k::Answer::Claim claim;
    claim.claim_text = inflated.answer.text;
    claim.text_begin = 0;
    claim.text_end = claim.claim_text.size();
    claim.certificate = k::CertificateRef{999999};  // 不存在的证书
    inflated.answer.claims = {claim};
    return inflated;
  }
};

// 把钱花在**搜索预算**上的 Solver：产出空答案，只 Charge。
class SearchSpender final : public k::SolverBase {
 public:
  explicit SearchSpender(k::Rule) {}
  Identity identity() const noexcept override { return {"ss", "ss", "ss"}; }
  std::vector<std::unique_ptr<k::Metric>> MakeMetrics() override { return {}; }
  k::Solution Run(k::SolverApi& api, const k::Observation&) override {
    for (int i = 0; i < 100; ++i) {
      (void)api.Charge(k::CostComponent::kGraphOp, 1.0);
    }
    k::Solution sol;
    api.Finalize(sol);
    return sol;
  }
};

// 把同样多的钱花在**预留预算 B_s** 上的 Solver。
//
// 这一对 Solver 是 cost 键的探针：两者做的图操作一样多，只是一个记在
// 搜索预算、一个记在预留预算。若 cost 键只算搜索预算，
// 后者的 cost 会是 0 —— 于是「把工作挪到定稿阶段」成了免费的改进，
// 而那正是 Improver 会找到的最便宜的提分路径。
class ReserveSpender final : public k::SolverBase {
 public:
  explicit ReserveSpender(k::Rule) {}
  Identity identity() const noexcept override { return {"rs", "rs", "rs"}; }
  std::vector<std::unique_ptr<k::Metric>> MakeMetrics() override { return {}; }
  k::Solution Run(k::SolverApi& api, const k::Observation&) override {
    for (int i = 0; i < 100; ++i) {
      (void)api.ChargeFinalization(k::CostComponent::kGraphOp, 1.0);
    }
    k::Solution sol;
    api.Finalize(sol);
    return sol;
  }
};

// 从不调 Finalize 的 Solver。
class NeverFinalizes final : public k::SolverBase {
 public:
  explicit NeverFinalizes(k::Rule) {}
  Identity identity() const noexcept override { return {"nf", "nf", "nf"}; }
  std::vector<std::unique_ptr<k::Metric>> MakeMetrics() override { return {}; }
  k::Solution Run(k::SolverApi&, const k::Observation&) override {
    return k::Solution{};
  }
};

template <typename T>
class FixedFactory final : public k::SolverFactory {
 public:
  std::unique_ptr<k::SolverBase> Create(const std::string&,
                                        std::string* error) override {
    if (error != nullptr) error->clear();
    return std::make_unique<T>(ctor_arg_);
  }
  explicit FixedFactory(k::Rule rule) : ctor_arg_(std::move(rule)) {}

 private:
  k::Rule ctor_arg_{};
};

class FailingFactory final : public k::SolverFactory {
 public:
  std::unique_ptr<k::SolverBase> Create(const std::string&,
                                        std::string* error) override {
    if (error != nullptr) *error = "injected";
    return nullptr;
  }
};

}  // namespace

int main() {
  std::printf("Harness\n");
  World w;

  // --- 默认参数自洽 ------------------------------------------------------
  {
    std::string err;
    const k::Instance in = w.Instance();
    const k::ObjectiveSpec obj = k::DefaultObjective();
    Expect(k::ValidateInstance(in, obj, &err),
           "DefaultBudget + params 默认值通过 ValidateInstance");
    if (!err.empty()) std::printf("        %s\n", err.c_str());
    Expect(!obj.use_quality,
           "默认 use_quality = false（数据集无 controls，否则 Validate 会拒）");
    ExpectClose(in.budget.min_charge_epsilon, k::params::kMinChargeEpsilon,
                "预算的 ε 取自 params，不被 scale 改动");
    ExpectClose(in.budget.finalization_reserve_ratio,
                k::params::kFinalizationReserveRatio,
                "B_s 比例取自 params，不被 scale 改动");
    const k::Budget scaled = k::DefaultBudget(2.0);
    ExpectClose(scaled.limit[static_cast<std::size_t>(k::CostComponent::kGraphOp)],
                2.0 * k::DefaultBudget(1.0)
                        .limit[static_cast<std::size_t>(k::CostComponent::kGraphOp)],
                "scale 线性放大各分量额度");
    ExpectClose(scaled.min_charge_epsilon, k::params::kMinChargeEpsilon,
                "scale 不改 ε（改了就破坏终止性证明的前提）");
  }

  // --- 正常一轮 ----------------------------------------------------------
  StubGuidance guidance({w.Rule()});
  const k::DefaultHarness::SharedGraph graphs(&w.ir);
  k::DefaultHarness harness(&graphs, &guidance);
  FixedFactory<HonestSolver> factory(w.Rule());
  const k::Instance instance = w.Instance();
  const k::ObjectiveSpec objective = k::DefaultObjective();

  {
    const k::RunResult r =
        harness.RunOnce(instance, objective, factory, "ignored", true);
    Expect(r.completed, "正常一轮 completed");
    Expect(r.contract.contract_satisfied, "K2 六条全过");
    Expect(r.k1.has_golden, "has_golden 为真");
    ExpectClose(r.k1.entity_coverage, 1.0, "三个 golden 实体全命中");
    // head ≠ 前件，因此派生三元组必须含前件，recall 才能到 1.0。
    ExpectClose(r.k1.path_recall, 1.0, "path_recall = 1.0（前件被计入）");
    ExpectClose(r.k1.path_f1, 1.0, "path_f1 = 1.0");
    ExpectClose(r.k1.certified_target_coverage, 1.0, "唯一的 anchor 被解释");
    Expect(r.solution.certified_chains.size() == 1, "1 条认证链");
    Expect(r.failure_reason.empty(), "没有失败原因");
    Expect(harness.last_run_was_cold(), "cold 参数被记录");

    // --- Gate C：成本归因守恒 ---
    Expect(r.gate_c_pass, "Gate C 通过（总墙钟几乎全部被记账）");
    Expect(r.gate_c_accounted_ratio > 0.95,
           "被记账墙钟 / 总墙钟 > 95%（§8.2 的阈值）");
    Expect(r.kernel_wall_ms > 0.0, "Kernel 阶段墙钟非零");
    Expect(r.phase_wall_ms[static_cast<std::size_t>(
               k::KernelPhase::kGround)] > 0.0,
           "kGround 阶段有实测耗时");
    // Solver 在两次 Kernel 调用之间的时间必须被测出来并计费。
    // 这一段此前完全免费，而账本只在 Solver 调 Kernel API 时扣费，
    // 于是「把活挪到两次调用之间做」是一个不计费的口子。
    Expect(r.phase_wall_ms[static_cast<std::size_t>(
               k::KernelPhase::kSolverSide)] >= 0.0,
           "kSolverSide 桶存在且非负");
    // 各桶之和必须等于账本记的 kWall：两处都来自同一批实测，
    // 不一致就说明某一处漏记或重记，而那正是 Gate C 要抓的归因错误。
    double buckets = 0.0;
    for (std::size_t i = 0; i < k::kKernelPhaseCount; ++i) {
      buckets += r.phase_wall_ms[i];
    }
    ExpectClose(buckets, r.kernel_wall_ms, "各阶段桶之和 == kernel_wall_ms");
    const double ledger_wall =
        r.spent[static_cast<std::size_t>(k::CostComponent::kWall)] +
        r.reserve_spent[static_cast<std::size_t>(k::CostComponent::kWall)];
    ExpectClose(ledger_wall, r.kernel_wall_ms,
                "账本记的 kWall（搜索 + 预留）== 各阶段桶之和");
    Expect(ledger_wall > 0.0,
           "kWall 非零：Kernel 真的在按毫秒记账，不是每案固定 1.0");
    // kWall 单位是毫秒，因此它必须远小于「调用次数」（否则说明又退回按次记）。
    Expect(r.phase_wall_ms[static_cast<std::size_t>(
               k::KernelPhase::kFinalize)] < 1000.0,
           "单次 Finalize 的墙钟是毫秒量级（不是被 ε 抬成的 1.0 计数）");

    // --- 首张证书时的账本快照 ---
    //
    // 这个快照是「目标已达成后是否仍在花钱」的唯一数据来源：
    // 账本只记总量，于是「花了多少」与「花在拿到结果之前还是之后」不可区分。
    // 实测旋钮 beam_cap=1 与谱系第 4 代的 f1/cov/链数/证书数全部逐位相同、
    // graph_op@首证 也相同（9919），差别全在首证之后（0 vs 28724）。
    Expect(r.has_first_certificate, "发出了证书 → has_first_certificate 为真");
    const double gop_total =
        r.spent[static_cast<std::size_t>(k::CostComponent::kGraphOp)];
    const double gop_at =
        r.spent_at_first_certificate[static_cast<std::size_t>(
            k::CostComponent::kGraphOp)];
    Expect(gop_at > 0.0, "首证快照里的 kGraphOp 非零（Ground 确实花过钱）");
    Expect(gop_at <= gop_total + 1e-9,
           "首证快照不超过总消耗（快照是前缀，不是另一套口径）");
    Expect(r.post_first_cert_spend_fraction >= 0.0 &&
               r.post_first_cert_spend_fraction <= 1.0,
           "首证后花费占比落在 [0,1]");
    // 快照必须在**本次证书的 Charge 之后**取，否则少算本次证书的谓词求值，
    // 于是「首证之后的花费」被系统性多算一笔。这里用 kPredicateEval 核对：
    // 首证那一次 Certify 至少扣 ε，所以快照里的 predicate_eval 必须非零。
    Expect(r.spent_at_first_certificate[static_cast<std::size_t>(
               k::CostComponent::kPredicateEval)] > 0.0,
           "快照含首证那次 Certify 自己的谓词求值开销"
           "（说明快照取在 Charge 之后，不是之前）");

    // --- 成本归因：单次最大 Ground 枚举 + Ground 调用次数 ---
    //
    // 这两个量让诊断能区分「一次枚举爆炸」与「多次廉价枚举累积」（总量相同、
    // 修法相反）。HonestSolver 至少 Ground 一次，故 ground_calls ≥ 1；
    // max_single_ground_graph_op 是单次枚举的原始 expansions，非负，且因为
    // 至少有一次 Ground，它应当 > 0（除非该图恰好零扩展，那也 ≥ 0）。
    Expect(r.ground_calls >= 1, "至少调用过一次 Ground → ground_calls ≥ 1");
    Expect(r.max_single_ground_graph_op >= 0.0,
           "单次最大 Ground 枚举规模非负");
    Expect(r.max_single_ground_graph_op > 0.0,
           "HonestSolver 的 Ground 真有枚举（max_single_ground > 0）");
    // 单次最大值不得超过 graph_op 总扣费的「原始上界」意义下的总量——
    // 但注意它是**封顶前**的原始 expansions，可以超过 spent[kGraphOp]
    // （封顶后）。这里只断言它与 ground_calls 自洽：单次最大 ≤ 各次之和的
    // 原始量，而 spent 是封顶后的，故不直接比 spent。
    Expect(r.ground_calls <= 1000, "ground_calls 在合理量级（非异常循环）");

    const auto fit = harness.ComposeFitness(r, objective);
    Expect(fit.has_value(), "可评分的案 ComposeFitness 给出键");
    if (fit.has_value()) {
      // 2026-12-23 起字典序是 path_f1 → entity_coverage → cost
      // （理由与实测见 harness_api.h 的 FitnessKey 注释）。
      // 本案两个分量都是 1.0，所以两条断言与顺序无关，但文字必须对。
      ExpectClose(fit->path_f1, 1.0, "fitness 第一键 = path_f1");
      ExpectClose(fit->entity_coverage, 1.0, "fitness 第二键 = entity_coverage");
      Expect(fit->cost > 0.0, "fitness 第三键 cost 非零");
    }
  }

  // --- 撒谎的 Solver：返回值 ≠ 定稿值 -----------------------------------
  {
    FixedFactory<LyingSolver> lie(w.Rule());
    const k::RunResult r =
        harness.RunOnce(instance, objective, lie, "ignored", true);
    Expect(!r.contract.contract_satisfied,
           "返回未定稿的 Solution → 契约判不成立");
    // 评分对象必须是定稿过的那份（空答案），不是返回的那份（ inflated ）。
    Expect(r.solution.answer.text.empty(),
           "评分用的是定稿过的空答案，不是返回的那份");
    Expect(r.solution.answer.claims.empty(),
           "返回的伪 claim（引用不存在的证书 999999）没有进入评分对象");
    bool saw = false;
    for (const std::string& v : r.contract.violations) {
      if (v.find("不是同一份") != std::string::npos) saw = true;
    }
    Expect(saw, "违规里说明了「返回值与定稿值不是同一份」");
    Expect(!r.failure_reason.empty(), "failure_reason 留痕");
    Expect(!harness.ComposeFitness(r, objective).has_value(),
           "K2 不过 → ComposeFitness 返回 nullopt 而不是 0 分");
  }

  // --- 从不定稿的 Solver -------------------------------------------------
  {
    FixedFactory<NeverFinalizes> nf(w.Rule());
    const k::RunResult r =
        harness.RunOnce(instance, objective, nf, "ignored", true);
    Expect(!r.has_first_certificate,
           "一张证书都没发出 → has_first_certificate 为假"
           "（此时快照无意义，调用方必须先查这个标志）");
    Expect(!r.completed, "从不调 Finalize → completed 为假");
    Expect(!r.contract.contract_satisfied, "K2 未执行 → 契约不成立");
    bool saw = false;
    for (const std::string& v : r.contract.violations) {
      if (v.find("Finalize") != std::string::npos) saw = true;
    }
    Expect(saw, "违规里说明是「未调用 Finalize」而不是别的");
    // 空答案与未定稿必须可区分：两者都给出空 Solution，
    // 但前者合法（HonestSolver 在无模板时就是这样）、后者是故障。
    Expect(r.failure_reason.find("未调用 Finalize") != std::string::npos,
           "failure_reason 指明未定稿");
    Expect(!harness.ComposeFitness(r, objective).has_value(),
           "未定稿不可评分");
  }

  // --- kWall 由 Kernel 独家记账 ------------------------------------------
  {
    // 一个试图自报墙钟的 Solver。报 0 是把成本挪进不计费桶，
    // 报非 0 是与 Kernel 的实测值重复计数、污染 Gate C 的守恒比例。
    // 两种都必须被拒，因此这条不变量由 Kernel 强制而不是靠文档约定。
    class WallSelfReporter final : public k::SolverBase {
     public:
      explicit WallSelfReporter(k::Rule) {}
      Identity identity() const noexcept override { return {"w", "w", "w"}; }
      std::vector<std::unique_ptr<k::Metric>> MakeMetrics() override {
        return {};
      }
      k::Solution Run(k::SolverApi& api, const k::Observation&) override {
        rejected_search = api.Charge(k::CostComponent::kWall, 0.0);
        rejected_final =
            api.ChargeFinalization(k::CostComponent::kWall, 9999.0);
        k::Solution sol;
        api.Finalize(sol);
        return sol;
      }
      bool rejected_search = false;
      bool rejected_final = false;
    };

    // 直接构造以便读它的两个标志（FixedFactory 拿不到具体类型）。
    k::Ledger ledger(instance.budget);
    k::CertificateStore store(w.ir.graph, instance.masked_facts,
                              w.ir.graph.graph_version());
    k::KernelRuntime::Deps deps;
    deps.graph = &w.ir.graph;
    deps.symbols = &w.ir.symbols;
    deps.certificates = &store;
    deps.ledger = &ledger;
    deps.guidance = &guidance;
    deps.trusted_rules_empty = true;
    k::KernelRuntime api(deps);

    WallSelfReporter reporter(w.Rule());
    (void)reporter.Run(api, instance.observation);
    Expect(!reporter.rejected_search,
           "Solver 自报 kWall（搜索预算）被拒，Charge 返回 false");
    Expect(!reporter.rejected_final,
           "Solver 自报 kWall（预留预算）被拒");
    // 9999 ms 若真被扣下，一次申报就能把预留预算吃光，
    // 于是「定稿付不起」看起来像预算配置问题，实际是 Solver 自己申报的。
    const double reserve_wall =
        ledger.reserved_remaining(k::CostComponent::kWall);
    Expect(reserve_wall > 0.0,
           "自报的 9999 ms 没有落进预留预算（B_s 未被一次申报吃光）");
    const double search_wall = ledger.spent(k::CostComponent::kWall);
    Expect(search_wall < 1.0,
           "搜索侧的 kWall 只有 Kernel 实测的毫秒数，不含 Solver 的自报");
  }

  // --- 图与工厂不可用 ----------------------------------------------------
  {
    FailingFactory bad;
    const k::RunResult r =
        harness.RunOnce(instance, objective, bad, "ignored", true);
    Expect(!r.completed && !r.failure_reason.empty(),
         "工厂失败时 completed 为假且留痕");
    Expect(r.failure_reason.find("injected") != std::string::npos,
           "失败原因带上工厂给的错误串");

    k::DefaultHarness no_graphs(nullptr, &guidance);
    const k::RunResult r2 =
        no_graphs.RunOnce(instance, objective, factory, "ignored", true);
    Expect(!r2.completed, "GraphProvider 为 nullptr 时不崩、completed 为假");
    Expect(r2.failure_reason.find("图") != std::string::npos,
           "失败原因说明是拿不到图");
  }

  // --- cost 键必须同时含搜索与预留的消耗 --------------------------------
  {
    FixedFactory<SearchSpender> search_factory(w.Rule());
    FixedFactory<ReserveSpender> reserve_factory(w.Rule());
    const k::RunResult rs =
        harness.RunOnce(instance, objective, reserve_factory, "x", true);
    const k::RunResult ss =
        harness.RunOnce(instance, objective, search_factory, "x", true);

    Expect(rs.reserve_spent[static_cast<std::size_t>(
               k::CostComponent::kGraphOp)] > 0.0,
           "预留预算的消耗被单独导出（ExportReserveSpent）");
    ExpectClose(rs.spent[static_cast<std::size_t>(k::CostComponent::kGraphOp)],
                0.0, "它没有记到搜索预算里");
    ExpectClose(
        ss.spent[static_cast<std::size_t>(k::CostComponent::kGraphOp)], 100.0,
        "对照组把 100 次图操作记在搜索预算里");

    const auto fs = harness.ComposeFitness(ss, objective);
    const auto fr = harness.ComposeFitness(rs, objective);
    Expect(fs.has_value() && fr.has_value(), "两者都可评分");
    if (fs.has_value() && fr.has_value()) {
      ExpectClose(fr->cost, fs->cost,
                  "cost 键对「钱花在搜索」与「钱花在定稿」一视同仁"
                  "（只算搜索预算会让后者 cost = 0，于是搬运成本变成免费改进）");
      // 100 次图操作 + Finalize 在 kCertificate 上的 ε。
      // 那 ε 不是漏算：claims 为空时 Finalize 仍传 0.0 给 Charge，
      // 账本按「每个动作至少收 ε」把它抬到 ε，
      // 否则反复调用 Finalize 在零断言路径上是免费的（终止性依赖这条）。
      ExpectClose(fs->cost, 101.0, "cost = 100 次图操作 + Finalize 的 ε");
    }
    // kWall 不进 cost：它的单位是毫秒，与动作计数混在一起不可解释。
    // 两个 Solver 都会经 Finalize 让 Kernel 记一点墙钟，
    // 但 cost 键必须对它无感。
    const double wall_rs =
        rs.spent[static_cast<std::size_t>(k::CostComponent::kWall)] +
        rs.reserve_spent[static_cast<std::size_t>(k::CostComponent::kWall)];
    Expect(wall_rs > 0.0,
           "Kernel 确实按毫秒记了 kWall（不是每案固定 1.0）");
    Expect(wall_rs < 1.0,
           "本测试图上单次推理的墙钟远小于 1 ms 量级的动作计数"
           "（若这里 >= 1.0，说明又退回了按次记账）");
    if (fs.has_value() && fr.has_value()) {
      ExpectClose(fr->cost, 101.0,
                  "cost = 100 次图操作 + Finalize 在 kCertificate 上的 ε；"
                  "kWall 未被计入（与搜索侧那 101.0 相等，正是本组要证的）");
    }
  }

  // --- ComposeFitness 的 nullopt 语义 ------------------------------------
  {
    // 无 golden 的案不可评分。nullopt 与 0 分必须可区分：
    // 调用方若用 value_or 降级，「跑挂了」与「真的做得差」就混为一谈。
    k::RunResult no_golden;
    no_golden.contract.contract_satisfied = true;
    no_golden.k1 = k::K1Components{};  // has_golden 默认 false
    Expect(!harness.ComposeFitness(no_golden, objective).has_value(),
           "无 golden → nullopt");

    k::RunResult scorable_zero;
    scorable_zero.contract.contract_satisfied = true;
    scorable_zero.k1 = k::K1Components{};
    scorable_zero.k1.has_golden = true;  // 有 golden 但一分未得
    const auto fit = harness.ComposeFitness(scorable_zero, objective);
    Expect(fit.has_value(), "有 golden 但全 0 → 仍可评分");
    if (fit.has_value()) {
      ExpectClose(fit->entity_coverage, 0.0, "其 coverage 为 0");
    }
  }

  // --- IrInstanceLoader 的 root 校验 -------------------------------------
  {
    std::vector<k::CaseIr> cases;
    k::CaseIr c;
    c.case_id = "c1";
    c.question_text = "q";
    c.goal_condition = w.discloses;
    c.observation_anchors = {2};
    c.observation_facts = {w.ef_disc_12};
    c.masked_facts = {w.ef_disc_12};
    c.has_golden_path = true;
    c.golden_path.nodes = {0, 1, 2};
    c.golden_path.relations = {w.stake, w.discloses};
    c.golden_path.entities = {{0, "p0", "P0", 0, "PERSON"},
                              {1, "o1", "O1", 1, "ORG"},
                              {2, "f2", "F2", 2, "FIN_METRIC"}};
    c.strata = {{"hop_count", "2"}};
    cases.push_back(c);
    k::CaseIr ex;
    ex.case_id = "c2";
    ex.excluded_reason = "golden 未解析";
    cases.push_back(ex);

    const k::IrInstanceLoader loader("test-ir", "/tmp/cases.tsv", &w.ir,
                                     std::move(cases));
    Expect(loader.format_name() == "test-ir", "format_name 原样返回");
    Expect(loader.excluded_count() == 1, "被排除的案计数为 1");
    Expect(loader.resolved_count() == 1, "golden 已解析的案计数为 1");

    std::string err;
    const auto ids = loader.ListCases("/tmp/cases.tsv", &err);
    Expect(ids.size() == 2 && ids[0] == "c1" && ids[1] == "c2",
           "ListCases 按 IR 原始顺序返回，被排除的案也在内");

    // root 不一致必须报错，不能忽略：忽略会让「用 A 案的 golden 配 B 图」
    // 静默通过，产生无法归因的假 fitness。
    k::Instance out;
    Expect(!loader.Load("/tmp/OTHER.tsv", "c1", &out, &err),
           "root 与构造时不一致 → Load 失败");
    Expect(err.find("不一致") != std::string::npos, "错误信息说明是 root 不一致");
    Expect(loader.ListCases("/tmp/OTHER.tsv", &err).empty(),
           "ListCases 同样拒绝不一致的 root");

    Expect(!loader.Load("/tmp/cases.tsv", "nope", &out, &err),
           "case_id 不存在 → 失败");
    Expect(loader.Load("/tmp/cases.tsv", "c1", &out, &err), "正确的 root + id 成功");
    Expect(out.graph_path == w.ir.source_dir,
           "graph_path 取自 GraphIr::source_dir，不是 case IR 路径");
    Expect(out.metadata_path == w.ir.source_dir + "/format.txt",
           "metadata_path 指向 format.txt");
    Expect(out.graph_version == w.ir.graph.graph_version(),
           "graph_version 取自图");
    Expect(out.masked_facts.size() == 1 && out.masked_facts[0] == w.ef_disc_12,
           "masked_facts 被搬进 Instance");
    Expect(out.observation.facts.size() == 1, "observation.facts 被搬进 Instance");
    Expect(out.golden_path.entities.size() == 3, "golden 三个实体槽");
    Expect(out.golden_path.entities[2].vertex == 2, "槽 2 的 vertex 正确");
    Expect(out.budget.min_charge_epsilon > 0.0, "预算的 ε > 0（终止性前提）");
    Expect(out.beam_width == k::params::kBeamWidth, "beam_width 取 params 默认值");
    Expect(out.counterexample_min_samples == k::params::kCounterexampleMinSamples,
           "n_min 取 params 默认值");

    const auto strata = loader.StrataOf("c1");
    Expect(strata.size() == 1 && strata[0].key == "hop_count" &&
               strata[0].value == "2",
           "StrataOf 返回分层标签");
    Expect(loader.StrataOf("nope").empty(), "未知 case_id 的 strata 为空");

    // 被排除的案也能 Load，只是没有 golden。
    k::Instance ex_out;
    Expect(loader.Load("/tmp/cases.tsv", "c2", &ex_out, &err),
           "被排除的案也能装载");
    Expect(ex_out.golden_path.entities.empty(), "但它没有 golden 实体");
  }

  // --- LoaderRegistry ----------------------------------------------------
  {
    auto& reg = k::LoaderRegistry::Instance();
    Expect(&reg == &k::LoaderRegistry::Instance(), "Instance() 返回同一个单例");
    const std::size_t before = reg.format_names().size();
    reg.Register(std::make_unique<k::IrInstanceLoader>(
        "harness-test-fmt", "/tmp/x.tsv", &w.ir, std::vector<k::CaseIr>{}));
    Expect(reg.format_names().size() == before + 1, "注册后能按名字找到");
    Expect(reg.Find("harness-test-fmt") != nullptr, "Find 命中");
    Expect(reg.Find("no-such-format") == nullptr,
           "Find 未命中返回 nullptr，不做猜测式 fallback");
    // 同名重复注册必须被忽略：后一个赢会让「注册了两个 loader」静默变成
    // 只有一个生效，而选错 loader 的后果是 golden 与实例错配。
    reg.Register(std::make_unique<k::IrInstanceLoader>(
        "harness-test-fmt", "/tmp/y.tsv", &w.ir, std::vector<k::CaseIr>{}));
    Expect(reg.format_names().size() == before + 1, "同名注册被忽略，不覆盖");
    reg.Register(nullptr);
    Expect(reg.format_names().size() == before + 1, "注册 nullptr 被忽略");
  }

  // --- EvaluateGateC：纯函数的边界 ----------------------------------------
  //
  // 内联在 RunOnce 里时，gate_c 判定测不到「比例超容差但绝对未记账 < 下限」
  // 这条分支——真实墙钟落在哪个区间由机器负载决定，不可控。抽成纯函数后，
  // 这里用确定的 (total, kernel) 输入把每条判据都钉死，且**证明它能变红**：
  // 既有只因下限才通过的案，也有下限救不了、必须失败的案。
  {
    // 判据 2：比例在容差内 → 通过（与下限无关）。
    auto v = k::EvaluateGateC(100.0, 99.0);
    ExpectClose(v.accounted_ratio, 0.99, "ratio=99/100");
    Expect(v.pass, "比例 0.99 在容差内 → 通过");

    // 判据 3 的核心：比例 0.90 超容差（|1−0.9|=0.10 > 0.05），但未记账
    // 仅 0.002ms < 1.0ms 下限 → 通过。这正是第 5 代高效 Solver 的形态，
    // 没有下限它会被误判失败。
    v = k::EvaluateGateC(0.020, 0.018);
    ExpectClose(v.accounted_ratio, 0.9, "ratio=0.018/0.020=0.9");
    Expect(v.pass, "比例超容差但未记账 0.002ms < 下限 → 通过（下限分支）");

    // 下限是**严格小于**：未记账恰好 1.0ms 不算「无可藏成本」。
    // ratio=0.5 超容差，unaccounted=1.0 不 < 1.0 → 失败。
    v = k::EvaluateGateC(2.0, 1.0);
    Expect(!v.pass, "未记账恰好等于下限 1.0ms 且比例超容差 → 失败（边界严格）");

    // 判据 3 的反面：未记账 20ms ≥ 下限且比例 0.8 超容差 → 失败。
    // 这是 Gate C 真正要抓的「成本被挪进不计费桶」。
    v = k::EvaluateGateC(100.0, 80.0);
    Expect(!v.pass, "未记账 20ms ≥ 下限且比例超容差 → 失败（真归因错误）");

    // 判据 1：total ≤ 0 → 失败，ratio 0。「测不出来」≠「没问题」。
    v = k::EvaluateGateC(0.0, 0.0);
    ExpectClose(v.accounted_ratio, 0.0, "total=0 → ratio 0");
    Expect(!v.pass, "total_wall=0（分辨率不足）→ 失败");

    // 判据 3 要求未记账**非负**：kernel > total（ratio > 1）是时钟口径不一致，
    // 是真错误。若下限不检查非负，unaccounted=−6 < 1.0 会把它误救成通过。
    v = k::EvaluateGateC(100.0, 106.0);
    Expect(!v.pass, "ratio>1 且超容差（时钟不一致）→ 失败，下限不得救负未记账");
    // 但 ratio 略 > 1 且在容差内（时钟抖动）仍应通过——由判据 2 放行。
    v = k::EvaluateGateC(100.0, 100.5);
    Expect(v.pass, "ratio=1.005 在容差内（时钟抖动）→ 通过");
  }

  std::printf("\n%s（%d 项断言，失败 %d 项）\n",
              g_failures == 0 ? "全部通过" : "存在失败", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
