#include "rsi/kernel/harness.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>
#include <utility>

#include "rsi/kernel/certificate.h"
#include "rsi/kernel/k1.h"
#include "rsi/kernel/kernel_runtime.h"
#include "rsi/kernel/ledger.h"
#include "rsi/kernel/params.h"

namespace rsi::kernel {
namespace {

// Solution 的指纹。用于核对「Solver 返回的那份」与「Finalize 检查过的那份」
// 是不是同一个东西。
//
// 为什么需要这个核对：Run 的返回值与 Finalize 的入参是两个独立通道。
// Solver 可以 Finalize(A) 通过 K2、然后 return B，harness 若照返回值算 K1，
// 就等于给一份从未过契约检查的产物打分，而且从结果上完全看不出来。
//
// 比什么：只比会进入评分的量。answer.text 与 claims 决定 K2 的文本覆盖率，
// certified_chains 决定 K1 的全部分量，两个 claims_* 标志决定 K2 的第 3、4 条
// 检查是否被触发。adjudication 参与 K2 的 rival / unresolved 判定，也比。
// motif 的内部结构不比——它经证书句柄间接影响 K1，而句柄 id 已经比了。
std::string SolutionFingerprint(const Solution& s) {
  std::ostringstream os;
  os << "text=" << s.answer.text << ";u=" << s.answer.claims_unique_mechanism
     << ";f=" << s.answer.claims_full_certification << ";claims=";
  for (const Answer::Claim& c : s.answer.claims) {
    os << "[" << c.certificate.id << "," << c.text_begin << "," << c.text_end
       << "," << static_cast<int>(c.reading) << "]";
  }
  os << ";chains=";
  for (const Chain& ch : s.certified_chains) {
    os << "(" << ch.target_anchor << ":";
    for (const CertificateRef r : ch.steps) os << r.id << ",";
    os << "|" << ch.retained_motifs.size() << ")";
  }
  os << ";adj=";
  for (const AdjudicationEntry& e : s.adjudication) {
    os << "(" << e.id << "," << e.object << "," << static_cast<int>(e.kind)
       << "," << static_cast<int>(e.state) << ")";
  }
  return os.str();
}

// cost 用哪些分量。
//
// 刻意排除 kWall：它的单位是时间，其余分量是动作计数，
// 相加会得到一个两种单位混在一起的数，跨案不可比也不可解释。
// 而 cost 是字典序的第三位，只在 (entity_coverage, path_f1) 完全相等时
// 起作用，用动作计数之和已经足够打破平局。
//
// **搜索预算与预留预算的消耗都要算进来。** 只算搜索预算的话，
// 把工作挪到定稿阶段（扣 B_s）就能让 cost 键看不见，
// 于是 Improver 提升 fitness 最便宜的路径是搬运成本而不是降低成本。
double ActionCost(const RunResult& r) noexcept {
  double total = 0.0;
  for (std::size_t i = 0; i < kCostComponentCount; ++i) {
    if (i == static_cast<std::size_t>(CostComponent::kWall)) continue;
    total += r.spent[i] + r.reserve_spent[i];
  }
  return total;
}

}  // namespace

// ---------------------------------------------------------------------------
// 预算与目标函数
// ---------------------------------------------------------------------------

Budget DefaultBudget(double scale) noexcept {
  Budget b;
  // 额度按「一次 Ground 最多扩展 kMaxMatchExpansionsPerMetric 次」量级给，
  // 再留出多轮提议的余量。具体数值是实验参数，故可被 scale 整体缩放。
  b.limit[static_cast<std::size_t>(CostComponent::kGraphOp)] = 200000.0 * scale;
  b.limit[static_cast<std::size_t>(CostComponent::kModelCall)] = 32.0 * scale;
  b.limit[static_cast<std::size_t>(CostComponent::kPredicateEval)] =
      200000.0 * scale;
  b.limit[static_cast<std::size_t>(CostComponent::kCertificate)] =
      20000.0 * scale;
  b.limit[static_cast<std::size_t>(CostComponent::kInvalidation)] =
      1000.0 * scale;
  // kWall 的单位是**毫秒**（2026-12-23 起，此前是「次数」，每案固定 1.0）。
  // 额度取 30 s/案：它是一个真正的超时保护，不是难度旋钮。
  // 刻意给得宽松，否则它会先于其他分量成为约束，
  // 于是「预算变紧」与「时间不够」两件事混在一起，变体间的分差归因不到策略。
  // 实测全量 555 案共 3.1 s，单案远低于此。
  b.limit[static_cast<std::size_t>(CostComponent::kWall)] = 30000.0 * scale;
  // ε 与 B_s 比例取自 params，是 frozen 实例参数，**不随 scale 变**：
  // ε 变小会破坏终止性证明的前提，B_s 比例变了会让定稿付不起。
  // 缩放实验只该改额度，不该改这两个。
  b.min_charge_epsilon = params::kMinChargeEpsilon;
  b.finalization_reserve_ratio = params::kFinalizationReserveRatio;
  return b;
}

ObjectiveSpec DefaultObjective() noexcept {
  ObjectiveSpec o;
  o.use_coverage = true;
  // FinReflectKG 不提供 validated controls，A⁻_vis 为空 → d_ctrl 恒 unknown
  // → Q_s 恒 unknown。ValidateInstance 会拒绝 use_quality 为真且
  // controls_visible 为空的组合，所以这里必须是 false。
  o.use_quality = false;
  o.use_cost = true;
  o.use_reference_path_f1 = true;
  o.accept_valid_alternatives = true;
  return o;
}

// ---------------------------------------------------------------------------
// LoaderRegistry
// ---------------------------------------------------------------------------

LoaderRegistry& LoaderRegistry::Instance() noexcept {
  // Meyers 单例：C++11 起局部 static 的初始化是线程安全的，
  // 且构造发生在首次使用时，避免静态初始化顺序问题。
  static LoaderRegistry registry;
  return registry;
}

void LoaderRegistry::Register(std::unique_ptr<InstanceLoader> loader) {
  if (loader == nullptr) return;
  // 同名覆盖会让「注册了两个 loader」静默变成「后一个赢」，
  // 而选错 loader 的后果是 golden 与实例错配、产生无法归因的假 fitness。
  // 与 Find 不做猜测式 fallback 是同一条纪律。
  const std::string name = loader->format_name();
  for (const auto& existing : loaders_) {
    if (existing->format_name() == name) return;
  }
  loaders_.push_back(std::move(loader));
}

const InstanceLoader* LoaderRegistry::Find(
    const std::string& format_name) const noexcept {
  for (const auto& loader : loaders_) {
    if (loader->format_name() == format_name) return loader.get();
  }
  return nullptr;
}

std::vector<std::string> LoaderRegistry::format_names() const {
  std::vector<std::string> out;
  out.reserve(loaders_.size());
  for (const auto& loader : loaders_) out.push_back(loader->format_name());
  return out;
}

// ---------------------------------------------------------------------------
// IrInstanceLoader
// ---------------------------------------------------------------------------

IrInstanceLoader::IrInstanceLoader(std::string format_name,
                                   std::string case_root,
                                   const GraphIr* graph_ir,
                                   std::vector<CaseIr> cases)
    : format_name_(std::move(format_name)),
      case_root_(std::move(case_root)),
      graph_ir_(graph_ir),
      cases_(std::move(cases)) {
  index_.reserve(cases_.size());
  for (std::size_t i = 0; i < cases_.size(); ++i) {
    index_.emplace(cases_[i].case_id, i);
    if (cases_[i].excluded()) {
      ++excluded_count_;
    } else if (cases_[i].has_golden_path &&
               !cases_[i].golden_path.entities.empty()) {
      ++resolved_count_;
    }
  }
}

bool IrInstanceLoader::Load(const std::string& root, const std::string& case_id,
                            Instance* out, std::string* error) const {
  auto fail = [error](const std::string& msg) {
    if (error != nullptr) *error = msg;
    return false;
  };
  if (out == nullptr) return fail("out 为 nullptr");
  if (graph_ir_ == nullptr) return fail("loader 没有图 IR");
  if (root != case_root_) {
    // 不忽略、不猜测。用 A 案的 golden 配 B 图的顶点 id 会产生
    // 无法归因的假 fitness，而它在结果里看起来只是一个偏低的分数。
    return fail("root 与 loader 构造时的 case IR 路径不一致：传入 " + root +
                "，构造时是 " + case_root_);
  }
  const auto it = index_.find(case_id);
  if (it == index_.end()) return fail("case_id 不存在：" + case_id);
  const CaseIr& c = cases_[it->second];

  *out = Instance{};
  // provenance 只从 GraphIr::source_dir 取，不由调用方另传一遍路径：
  // 两遍路径可以不一致，而「golden 来自 A 案、图来自 B 目录」这类错配
  // 在结果里只表现为一个偏低的分数，无从归因。
  out->graph_path = graph_ir_->source_dir;
  out->graph_version = graph_ir_->graph.graph_version();
  out->metadata_path = graph_ir_->source_dir + "/format.txt";

  // Σ_tr = ∅（architecture.md §1）。statistical_rules 由 Instance 声明提供，
  // Solver 不可写；本版没有挖掘产物，故为空。
  out->trusted_rules.clear();
  out->statistical_rules.clear();
  out->validated_facts = c.validated_facts;
  out->masked_facts = c.masked_facts;
  out->ml_registry.clear();  // 无 MlModelRegistry，ML 谓词一律不可求值

  out->controls_visible = c.controls_visible;
  out->controls_test = c.controls_test;

  out->observation.anchors = c.observation_anchors;
  out->observation.facts = c.observation_facts;
  out->observation.goal_condition = c.goal_condition;
  out->question_text = c.question_text;
  out->budget = DefaultBudget();

  out->golden_answer_text = c.golden_answer_text;
  if (c.has_golden_path) {
    out->golden_path.nodes = c.golden_path.nodes;
    out->golden_path.relations = c.golden_path.relations;
    out->golden_path.provenance = c.golden_path.provenance;
    out->golden_path.entities.reserve(c.golden_path.entities.size());
    for (const CaseGoldenEntity& e : c.golden_path.entities) {
      GoldenEntity g;
      g.position = e.position;
      g.graph_name = e.graph_name;
      g.display_name = e.display_name;
      g.vertex = e.vertex;
      g.entity_type = e.entity_type;
      out->golden_path.entities.push_back(std::move(g));
    }
  }

  // frozen 实例参数。取 params 的默认值；它们属 Instance 声明，
  // 演化只能改 Solver 侧的运行期取值，不能改这里。
  out->alpha = params::kAlpha;
  out->beta = params::kBeta;
  out->quality_threshold_tau_q = params::kQualityThresholdTauQ;
  out->beam_width = params::kBeamWidth;
  out->counterexample_min_samples = params::kCounterexampleMinSamples;
  out->counterexample_rate_tau = params::kCounterexampleRateTau;
  return true;
}

std::vector<std::string> IrInstanceLoader::ListCases(const std::string& root,
                                                    std::string* error) const {
  if (root != case_root_) {
    if (error != nullptr) {
      *error = "root 与 loader 构造时的 case IR 路径不一致：传入 " + root +
               "，构造时是 " + case_root_;
    }
    return {};
  }
  if (error != nullptr) error->clear();
  std::vector<std::string> out;
  out.reserve(cases_.size());
  // 按 IR 里的原始顺序，不排序：case_id 是字符串，字典序会把 "10" 排在 "2" 前，
  // 而 split 划分与逐案诊断都依赖稳定且可预期的顺序。
  for (const CaseIr& c : cases_) out.push_back(c.case_id);
  return out;
}

std::vector<InstanceLoader::Stratum> IrInstanceLoader::StrataOf(
    const std::string& case_id) const {
  const auto it = index_.find(case_id);
  if (it == index_.end()) return {};
  std::vector<Stratum> out;
  out.reserve(cases_[it->second].strata.size());
  for (const auto& [key, value] : cases_[it->second].strata) {
    out.push_back(Stratum{key, value});
  }
  return out;
}

// ---------------------------------------------------------------------------
// DefaultHarness
// ---------------------------------------------------------------------------

RunResult DefaultHarness::RunOnce(const Instance& instance,
                                  const ObjectiveSpec& obj,
                                  SolverFactory& factory,
                                  const std::string& solver_path, bool cold) {
  // obj 在这里**不使用**，这不是遗漏。ObjectiveSpec 分两部分：
  // 第一部分（内部选择目标）作用于一次推理内部挑 incumbent，那是 Solver 的
  // 策略，而 Solver 看不到 ObjectiveSpec（它在 golden 侧头文件里，
  // R3 的 include 边界禁止）；第二部分（外部 fitness）只在 ComposeFitness 用。
  // 已知缺口：内部目标目前无处施加，需要时要经 SolverApi 传一个不含 golden
  // 的子集过去，而不是让 Solver include 本头。
  (void)obj;
  last_cold_ = cold;

  RunResult result;
  const GraphIr* ir =
      (graphs_ != nullptr) ? graphs_->GraphFor(instance) : nullptr;
  if (ir == nullptr) {
    result.completed = false;
    result.failure_reason = "GraphProvider 没有为这一案提供图";
    return result;
  }

  std::string error;
  std::unique_ptr<SolverBase> solver = factory.Create(solver_path, &error);
  if (solver == nullptr) {
    result.completed = false;
    result.failure_reason = "无法创建 Solver：" + error;
    return result;
  }

  // --- 装配 Kernel 部件。这段时间**不计入** total_wall_ms ---
  //
  // §8.2 要求「所有候选与基线用同一 wall 口径，图加载 / 服务启动 /
  // cold-start 单独报」。把 CertificateStore 与 KernelRuntime 的构造算进
  // 每案墙钟，会让 Gate C 的分母混入与被测 Solver 无关的固定开销，
  // 而那个开销不随策略变化，只会稀释比例、让 Gate C 更容易通过。
  Ledger ledger(instance.budget);
  CertificateStore store(ir->graph, instance.masked_facts,
                         instance.graph_version);

  KernelRuntime::Deps deps;
  deps.graph = &ir->graph;
  deps.symbols = &ir->symbols;
  deps.certificates = &store;
  deps.ledger = &ledger;
  deps.visible_controls = instance.controls_visible;
  deps.guidance = guidance_;
  deps.trusted_rules_empty = instance.trusted_rules.empty();
  KernelRuntime api(deps);

  // total_wall_ms 只包住一次推理本身。
  const auto t0 = std::chrono::steady_clock::now();
  const Solution returned = solver->Run(api, instance.observation);
  const auto t1 = std::chrono::steady_clock::now();
  result.total_wall_ms =
      std::chrono::duration<double, std::milli>(t1 - t0).count();

  if (api.finalize_calls() == 0) {
    // 硬故障，不是「答案为空」。K2 从未执行，此时任何 K1 分数都建立在
    // 未经契约检查的产物上。空答案与未定稿必须可区分。
    result.contract.contract_satisfied = false;
    result.contract.violations.push_back("Solver 从未调用 Finalize，K2 未执行");
    result.failure_reason = "Solver 未调用 Finalize";
    result.completed = false;
  } else {
    result.contract = api.last_finalize();
    // 评分对象取自被 Finalize 检查过的那一份，不是 returned。
    result.solution = api.finalized_solution();
    result.completed = true;
    if (api.finalize_calls() > 1) {
      result.failure_reason = "Finalize 被调用 " +
                              std::to_string(api.finalize_calls()) +
                              " 次（每次都会从 B_s 扣费），按最后一次评分";
    }
    if (SolutionFingerprint(returned) != SolutionFingerprint(result.solution)) {
      result.contract.contract_satisfied = false;
      result.contract.violations.push_back(
          "Solver::Run 返回的 Solution 与提交给 Finalize 的不是同一份");
      if (result.failure_reason.empty()) {
        result.failure_reason = "返回值与定稿值不一致";
      } else {
        result.failure_reason += "；返回值与定稿值不一致";
      }
    }
  }

  K1Inputs k1_in;
  k1_in.solution = &result.solution;
  k1_in.instance = &instance;
  k1_in.certificates = &store;
  result.k1 = ComputeK1(k1_in);

  ledger.ExportSpent(result.spent);
  ledger.ExportReserveSpent(result.reserve_spent);

  // --- 首个成功之后的花费占比 ---
  result.has_first_certificate = api.has_first_certificate();
  if (result.has_first_certificate) {
    double total = 0.0;
    double after = 0.0;
    for (std::size_t i = 0; i < kCostComponentCount; ++i) {
      // 分量组成与 ActionCost 一致（排除 kWall），理由见 harness_api.h。
      if (i == static_cast<std::size_t>(CostComponent::kWall)) continue;
      result.spent_at_first_certificate[i] = api.spent_at_first_certificate()[i];
      total += result.spent[i];
      after += result.spent[i] - api.spent_at_first_certificate()[i];
    }
    result.post_first_cert_spend_fraction = (total > 0.0) ? (after / total) : 0.0;
  }

  // --- Gate C：成本归因守恒（architecture.md §8.2）---
  //
  // 账本只在 Solver 调用 Kernel API 时扣费，所以「被记账的墙钟」=
  // 各 Kernel 阶段实测耗时之和。它与总墙钟的差就是 Solver 在 Kernel
  // 之外烧掉的时间——那部分**完全不计费**。
  //
  // 这正是 §8.2 引的 GARAgent 教训的形态：成本被记进错的桶（或干脆没记），
  // 而对着归因错误的指标做优化的自改进循环，会演化出把成本挪进不计费桶的
  // 策略，不需要 agent 有任何恶意。
  //
  // 阈值 5% 直接取自 §8.2 的原文 |Σ分量 − 总 wall| / 总 wall ≤ 5%。
  for (std::size_t i = 0; i < kKernelPhaseCount; ++i) {
    result.phase_wall_ms[i] = api.phase_wall_ms()[i];
  }
  result.kernel_wall_ms = api.kernel_wall_ms();
  // 判定逻辑抽成 EvaluateGateC 纯函数（见 harness_api.h），以便确定性地测
  // 「比例超容差但绝对未记账 < 下限」这条边界——真实墙钟落在哪个区间不可控。
  const GateCVerdict gc =
      EvaluateGateC(result.total_wall_ms, result.kernel_wall_ms);
  result.gate_c_accounted_ratio = gc.accounted_ratio;
  result.gate_c_pass = gc.pass;
  result.guidance_calls = api.guidance_calls();
  result.guidance_fallbacks = api.guidance_fallbacks();
  result.guidance_rejected = api.guidance_rejected();
  // 成本归因：让诊断能区分 graph_op 沉淀是「一次枚举爆炸」还是「多次廉价
  // 枚举累积」（总量相同、修法相反）。见 RunResult 同名字段注释。
  result.max_single_ground_graph_op = api.max_single_ground_graph_op();
  result.ground_calls = api.ground_calls();
  result.budget_exhausted = ledger.search_budget_exhausted();
  return result;
}

std::optional<FitnessKey> DefaultHarness::ComposeFitness(
    const RunResult& r, const ObjectiveSpec& obj) const {
  // 门槛不过则 K1 无意义（architecture.md §5）。
  // 返回 nullopt 而不是 0 分：调用方不得 value_or 降级，
  // 否则「跑挂了的 Solver」与「真的做得差的 Solver」不可区分。
  if (!r.contract.contract_satisfied) return std::nullopt;
  // 没有 golden 的案（被 loader 排除）不可评分。
  if (!r.k1.has_golden) return std::nullopt;

  K1Components k1 = r.k1;
  if (!obj.use_reference_path_f1) {
    // 关掉第二键而不是换顺序：字典序 entity_coverage → path_f1 → cost 是
    // 固定的（ObjectiveSpec 第二部分的注释），把 path_f1 置 0 使它恒等，
    // 等价于退化成两键序，而不动优先级。
    k1.path_f1 = 0.0;
  }
  return MakeFitnessKey(k1, ActionCost(r));
}

}  // namespace rsi::kernel
