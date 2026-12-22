// 端到端跑批：图 IR + case IR + guidance 缓存 → 逐案跑 Solver → 出 K1/K2。
//
// 这是 harness 的 CLI 入口。它同时 include golden 侧（harness.h）与 Solver 侧
// （solver/v0.h），是全项目唯一这么做的地方——include 边界（R3）约束的是
// solver/ 目录里的代码看不见 harness_api.h，而 driver 站在边界之外做装配。
// v0.cc 本身仍然只 include solver_api.h，契约检查 5 会传递性地验证这一点。
//
// 输出是一份逐案 TSV，叙述指标由 eval/answer_metrics.py 在 Python 侧算
// （理由见 kernel/include/rsi/kernel/k1.h：C++ 复刻 Python 的 Unicode \w
// 在 555 案上有 14 案不一致，为一个只报告的指标维护第二份实现不值得）。
//
// 用法（行尾不要写反斜杠，// 注释里的反斜杠会把下一行并进注释）：
//   run_cases --graph-ir data/finreflectkg/graph
//             --cases data/finreflectkg/cases.tsv
//             --guidance data/finreflectkg/guidance.tsv
//             --out /tmp/results.tsv
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "rsi/kernel/case_ir.h"
#include "rsi/kernel/graph_ir.h"
#include "rsi/kernel/guidance_cache.h"
#include "rsi/kernel/harness.h"
#include "rsi/solver/v0.h"

namespace {

namespace k = rsi::kernel;

struct Options {
  std::string graph_ir;
  std::string cases;
  std::string guidance;
  std::string out;
  std::string graph_version;
  std::string solver = "v0";
  std::size_t limit = 0;  // 0 = 不限
  std::size_t offset = 0;
  double budget_scale = 1.0;
  bool use_quality = false;
  bool cold = true;
};

void Usage(const char* argv0) {
  std::fprintf(stderr,
               "用法：%s --graph-ir DIR --cases FILE --out FILE\n"
               "      [--guidance FILE] [--graph-version NAME] [--solver NAME]\n"
               "      [--limit N] [--offset N] [--budget-scale X]\n"
               "      [--use-quality] [--warm]\n",
               argv0);
}

bool ParseArgs(int argc, char** argv, Options* o) {
  auto need = [&](int* i) -> const char* {
    if (*i + 1 >= argc) return nullptr;
    return argv[++(*i)];
  };
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const char* v = nullptr;
    if (a == "--graph-ir") {
      if ((v = need(&i)) == nullptr) return false;
      o->graph_ir = v;
    } else if (a == "--cases") {
      if ((v = need(&i)) == nullptr) return false;
      o->cases = v;
    } else if (a == "--guidance") {
      if ((v = need(&i)) == nullptr) return false;
      o->guidance = v;
    } else if (a == "--out") {
      if ((v = need(&i)) == nullptr) return false;
      o->out = v;
    } else if (a == "--graph-version") {
      if ((v = need(&i)) == nullptr) return false;
      o->graph_version = v;
    } else if (a == "--solver") {
      if ((v = need(&i)) == nullptr) return false;
      o->solver = v;
    } else if (a == "--limit") {
      if ((v = need(&i)) == nullptr) return false;
      o->limit = static_cast<std::size_t>(std::strtoull(v, nullptr, 10));
    } else if (a == "--offset") {
      if ((v = need(&i)) == nullptr) return false;
      o->offset = static_cast<std::size_t>(std::strtoull(v, nullptr, 10));
    } else if (a == "--budget-scale") {
      if ((v = need(&i)) == nullptr) return false;
      o->budget_scale = std::strtod(v, nullptr);
    } else if (a == "--use-quality") {
      o->use_quality = true;
    } else if (a == "--warm") {
      o->cold = false;
    } else {
      std::fprintf(stderr, "未知参数：%s\n", a.c_str());
      return false;
    }
  }
  return !o->graph_ir.empty() && !o->cases.empty() && !o->out.empty();
}

// v0 是进程内直接构造的手写夹具，不走 dlopen。
//
// solver_path 被忽略而不是报错：A′ 方案里演化个体是独立动态库，
// 工厂要 dlopen + 取符号，届时本类会被替换。现在就把 path 当错误会让
// 之后换成动态库时所有调用点都要改。
class V0SolverFactory final : public k::SolverFactory {
 public:
  std::unique_ptr<k::SolverBase> Create(const std::string& solver_path,
                                        std::string* error) override {
    (void)solver_path;
    if (error != nullptr) error->clear();
    return std::make_unique<rsi::solver::SolverV0>();
  }
};

// 取路径最后一段，用来给图版本起一个默认名字。
std::string Basename(const std::string& path) {
  std::size_t end = path.size();
  while (end > 0 && path[end - 1] == '/') --end;
  if (end == 0) return path;
  const std::size_t begin = path.rfind('/', end - 1);
  const std::size_t from = (begin == std::string::npos) ? 0 : begin + 1;
  return path.substr(from, end - from);
}

// 输出的一行。按字段数组拼装再 join，而不是逐段 << 加手写制表符：
// 手写制表符的写法下，某一列增减时其余列会**静默错位**，
// 而 Python 侧的 DictReader 不会报错，只会把值配到错的列名上。
// 列数从表头数出来，行拼装时核对，两边都不可能悄悄漂移。
const char* const kColumns =
    "case_id\tstatus\treason\tk2_ok\tk2_violations\thas_golden\t"
    "entity_coverage\tslots_matched\tslots_total\tslot_matched\t"
    "path_precision\tpath_recall\tpath_f1\tmatches_reference_path\t"
    "valid_alternative\tcertified_target_coverage\tanchors_certified\t"
    "anchors_total\tfitness_entity_coverage\tfitness_path_f1\tfitness_cost\t"
    "fitness_scorable\tguidance_calls\tguidance_fallbacks\tguidance_rejected\t"
    "chains\tclaims\tbudget_exhausted\tspent_graph_op\tspent_model_call\t"
    "spent_predicate_eval\tspent_certificate\tspent_invalidation\tspent_wall\t"
    "reserve_graph_op\treserve_model_call\treserve_predicate_eval\t"
    "reserve_certificate\treserve_invalidation\treserve_wall\t"
    "wall_ms\tanswer_text\tgolden_answer_text\tquestion_text\tfailure_reason";

std::size_t CountColumns(const char* header) {
  std::size_t n = 1;
  for (const char* p = header; *p != '\0'; ++p) {
    if (*p == '\t') ++n;
  }
  return n;
}

class RowWriter {
 public:
  explicit RowWriter(std::size_t columns) : fields_(columns) {}

  void Set(std::size_t index, const std::string& value) {
    if (index < fields_.size()) fields_[index] = value;
  }
  void Set(std::size_t index, double value) {
    Set(index, std::to_string(value));
  }
  // 字符串字面量必须有这个重载。少了它，`Set(i, "ok")` 会静默选中
  // Set(size_t, bool)：const char* → bool 是标准转换，优先于
  // → std::string 的用户定义转换，于是 status 列整列变成 "1"。
  // 不报错、不警告，只在结果文件里表现为某一列全是 1。
  void Set(std::size_t index, const char* value) {
    Set(index, std::string(value));
  }
  void Set(std::size_t index, std::size_t value) {
    Set(index, std::to_string(value));
  }
  // 必须显式构造 std::string：`value ? "1" : "0"` 的类型是 const char*，
  // 而 const char* → bool 是标准转换、→ std::string 是用户定义转换，
  // 重载决议会选前者，于是本函数调自己，无限递归。编译器能查出来，
  // 但只在 -Winfinite-recursion 打开时（-Wall 里有），别依赖它。
  void Set(std::size_t index, bool value) {
    Set(index, std::string(value ? "1" : "0"));
  }
  // 文本字段一律转义。答案里含制表符或换行时不转义就会顶掉整行的列结构。
  void SetEscaped(std::size_t index, const std::string& value) {
    Set(index, k::EscapeField(value));
  }

  void Write(std::ostream& os) const {
    for (std::size_t i = 0; i < fields_.size(); ++i) {
      if (i != 0) os << "\t";
      os << fields_[i];
    }
    os << "\n";
  }

 private:
  std::vector<std::string> fields_;
};

// 列下标。用具名常量而不是裸数字：39 列的文件里写错一个下标不会报错，
// 只会让某个指标出现在另一列的名字下面。
enum Col : std::size_t {
  kCaseId = 0,
  kStatus,
  kReason,
  kK2Ok,
  kK2Violations,
  kHasGolden,
  kEntityCoverage,
  kSlotsMatched,
  kSlotsTotal,
  kSlotMatched,
  kPathPrecision,
  kPathRecall,
  kPathF1,
  kMatchesRef,
  kValidAlt,
  kTargetCov,
  kAnchorsCert,
  kAnchorsTotal,
  kFitCov,
  kFitF1,
  kFitCost,
  kFitScorable,
  kGuidCalls,
  kGuidFallbacks,
  kGuidRejected,
  kChains,
  kClaims,
  kBudgetExhausted,
  kSpentFirst,  // 之后 kCostComponentCount 列是搜索预算各分量
  // 再之后 kCostComponentCount 列是预留预算 B_s 的各分量。
  // 两组都必须输出：fitness 的 cost 键把两组合起来算，
  // 只输出一组就无法从结果文件复算 cost，也就无法核对 fitness。
  kReserveFirst = kSpentFirst + k::kCostComponentCount,
};

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  if (!ParseArgs(argc, argv, &opt)) {
    Usage(argv[0]);
    return 2;
  }
  const std::size_t columns = CountColumns(kColumns);
  // 两组分量列之后还有 wall_ms / answer_text / golden_answer_text /
  // question_text / failure_reason 五列。这条核对让「加了分量忘了加列名」
  // 在启动时就失败，而不是产出一份列数不对的文件。
  const std::size_t expect = kSpentFirst + 2 * k::kCostComponentCount + 5;
  if (expect != columns) {
    std::fprintf(stderr, "列定义与表头不一致：表头 %lu 列，枚举推出 %lu 列\n",
                 static_cast<unsigned long>(columns),
                 static_cast<unsigned long>(expect));
    return 1;
  }
  const std::size_t kWallMs = kSpentFirst + 2 * k::kCostComponentCount;
  const std::size_t kAnswerText = kWallMs + 1;
  const std::size_t kGoldenText = kWallMs + 2;
  const std::size_t kQuestion = kWallMs + 3;
  const std::size_t kFailureReason = kWallMs + 4;

  // --- 1. 图 IR -----------------------------------------------------------
  k::GraphIr ir;
  std::string error;
  if (!k::LoadGraphIr(opt.graph_ir, &ir, &error)) {
    std::fprintf(stderr, "加载图 IR 失败（%s）：%s\n", ir.source_dir.c_str(),
                 error.c_str());
    return 1;
  }
  const std::string version_name =
      opt.graph_version.empty() ? ("G:" + Basename(opt.graph_ir))
                                : opt.graph_version;
  ir.graph.set_graph_version(ir.symbols.Intern(version_name));
  std::fprintf(stderr, "图：%s（%lu 顶点 / %lu 边，版本 %s）\n",
               ir.source_dir.c_str(),
               static_cast<unsigned long>(ir.graph.vertex_count()),
               static_cast<unsigned long>(ir.graph.edge_count()),
               version_name.c_str());

  // --- 2. case IR ---------------------------------------------------------
  std::vector<k::CaseIr> cases;
  if (!k::LoadCaseIr(opt.cases, &cases, &error)) {
    std::fprintf(stderr, "加载 case IR 失败：%s\n", error.c_str());
    return 1;
  }
  const std::size_t total_cases = cases.size();
  std::fprintf(stderr, "案例：%lu 条\n", static_cast<unsigned long>(total_cases));

  // --- 3. guidance 缓存（可选）-------------------------------------------
  // 必须在图 IR 之后加载：LoadGuidanceCache 要用图的符号表解析关系名与类型名，
  // 并把模板变量名（x0/x1/...）intern 进去。顺序反了会因为符号表里没有
  // 图的关系名而把整个缓存拒掉。
  std::unique_ptr<k::FileGuidanceChannel> channel;
  if (!opt.guidance.empty()) {
    k::TemplateCache cache;
    if (!k::LoadGuidanceCache(opt.guidance, ir.symbols, &cache, &error)) {
      std::fprintf(stderr, "加载 guidance 缓存失败：%s\n", error.c_str());
      return 1;
    }
    std::size_t rules = 0;
    for (const auto& entry : cache) rules += entry.second.size();
    std::fprintf(stderr, "guidance：%lu 个 goal condition / %lu 条模板\n",
                 static_cast<unsigned long>(cache.size()),
                 static_cast<unsigned long>(rules));
    channel =
        std::make_unique<k::FileGuidanceChannel>(std::move(cache), ir.symbols);
  } else {
    std::fprintf(stderr, "guidance：未提供，全部请求走 canonical fallback\n");
  }

  // --- 4. loader + harness ------------------------------------------------
  auto loader = std::make_unique<k::IrInstanceLoader>(
      "finreflectkg-ir", opt.cases, &ir, std::move(cases));
  std::fprintf(stderr, "可评分（golden 已解析）：%lu 条；被排除：%lu 条\n",
               static_cast<unsigned long>(loader->resolved_count()),
               static_cast<unsigned long>(loader->excluded_count()));
  k::LoaderRegistry::Instance().Register(std::move(loader));
  const k::InstanceLoader* registered =
      k::LoaderRegistry::Instance().Find("finreflectkg-ir");
  if (registered == nullptr) {
    std::fprintf(stderr, "loader 注册后取不回\n");
    return 1;
  }

  const k::DefaultHarness::SharedGraph graphs(&ir);
  k::DefaultHarness harness(&graphs, channel.get());
  V0SolverFactory factory;

  k::ObjectiveSpec objective = k::DefaultObjective();
  objective.use_quality = opt.use_quality;

  const std::vector<std::string> case_ids =
      registered->ListCases(opt.cases, &error);
  if (case_ids.empty()) {
    std::fprintf(stderr, "没有可跑的案例：%s\n", error.c_str());
    return 1;
  }

  std::ofstream out(opt.out, std::ios::binary);
  if (!out) {
    std::fprintf(stderr, "无法写 %s\n", opt.out.c_str());
    return 1;
  }
  out << "# tools/run_cases.cc 的输出。逐案一行，字段名见下一行。\n"
      << "# status: ok = 跑完且 K2 通过；excluded = 无 golden，未运行"
         "（仍占一行，让分母可见）；failed = 运行了但不可评分，原因见 reason\n"
      << "# 叙述指标不在这里，由 eval/answer_metrics.py 读 answer_text 与 "
         "golden_answer_text 计算\n"
      << kColumns << "\n";

  std::size_t ran = 0;
  std::size_t scorable = 0;
  std::size_t k2_pass = 0;
  std::size_t skipped_excluded = 0;
  double coverage_sum = 0.0;
  double f1_sum = 0.0;

  for (std::size_t i = 0; i < case_ids.size(); ++i) {
    if (i < opt.offset) continue;
    if (opt.limit != 0 && ran >= opt.limit) break;
    const std::string& cid = case_ids[i];
    RowWriter row(columns);
    row.Set(kCaseId, cid);

    k::Instance instance;
    if (!registered->Load(opt.cases, cid, &instance, &error)) {
      row.Set(kStatus, "failed");
      row.SetEscaped(kReason, "装载失败：" + error);
      row.Write(out);
      ++ran;
      continue;
    }
    instance.budget = k::DefaultBudget(opt.budget_scale);
    row.Set(kHasGolden, !instance.golden_path.entities.empty());

    // golden 未解析的案跑了也不可评分（ComposeFitness 会返回 nullopt）。
    // 仍然输出一行：「555 案里跑了 300 案」必须在结果文件里看得见，
    // 静默跳过会让不同实验的分母不可比。
    if (instance.golden_path.entities.empty() &&
        instance.golden_path.nodes.empty()) {
      row.Set(kStatus, "excluded");
      row.SetEscaped(kReason, "golden 路径未解析");
      row.Write(out);
      ++skipped_excluded;
      ++ran;
      continue;
    }

    std::string verr;
    if (!k::ValidateInstance(instance, objective, &verr)) {
      // 不跳过、不修正。ValidateInstance 每条检查都对应一个静默失败模式，
      // 在这里悄悄改参数等于把「配置错了」藏进分数里。
      std::fprintf(stderr, "案例 %s 未通过 ValidateInstance：%s\n", cid.c_str(),
                   verr.c_str());
      row.Set(kStatus, "failed");
      row.SetEscaped(kReason, verr);
      row.Write(out);
      ++ran;
      continue;
    }

    const k::RunResult r =
        harness.RunOnce(instance, objective, factory, opt.solver, opt.cold);
    const std::optional<k::FitnessKey> fit = harness.ComposeFitness(r, objective);
    ++ran;
    if (r.contract.contract_satisfied) ++k2_pass;
    if (fit.has_value()) {
      ++scorable;
      coverage_sum += fit->entity_coverage;
      f1_sum += fit->path_f1;
    }

    row.Set(kStatus, (r.completed && r.contract.contract_satisfied) ? "ok"
                                                                    : "failed");
    std::string violations;
    for (const std::string& v : r.contract.violations) {
      if (!violations.empty()) violations += "|";
      violations += v;
    }
    row.SetEscaped(kReason, r.failure_reason);
    row.Set(kK2Ok, r.contract.contract_satisfied);
    row.SetEscaped(kK2Violations, violations);
    row.Set(kEntityCoverage, r.k1.entity_coverage);
    row.Set(kSlotsMatched, r.k1.entity_slots_matched);
    row.Set(kSlotsTotal, r.k1.entity_slots_total);
    std::string slot_matched;
    for (const std::uint8_t b : r.k1.slot_matched) {
      slot_matched += (b != 0 ? "1" : "0");
    }
    row.Set(kSlotMatched, slot_matched);
    row.Set(kPathPrecision, r.k1.path_precision);
    row.Set(kPathRecall, r.k1.path_recall);
    row.Set(kPathF1, r.k1.path_f1);
    row.Set(kMatchesRef, r.k1.matches_reference_path);
    row.Set(kValidAlt, r.k1.valid_alternative_accepted);
    row.Set(kTargetCov, r.k1.certified_target_coverage);
    row.Set(kAnchorsCert, r.k1.anchors_certified);
    row.Set(kAnchorsTotal, r.k1.anchors_total);
    row.Set(kFitScorable, fit.has_value());
    if (fit.has_value()) {
      row.Set(kFitCov, fit->entity_coverage);
      row.Set(kFitF1, fit->path_f1);
      row.Set(kFitCost, fit->cost);
    }
    row.Set(kGuidCalls, r.guidance_calls);
    row.Set(kGuidFallbacks, r.guidance_fallbacks);
    row.Set(kGuidRejected, r.guidance_rejected);
    row.Set(kChains, r.solution.certified_chains.size());
    row.Set(kClaims, r.solution.answer.claims.size());
    row.Set(kBudgetExhausted, r.budget_exhausted);
    for (std::size_t c = 0; c < k::kCostComponentCount; ++c) {
      row.Set(kSpentFirst + c, r.spent[c]);
      row.Set(kReserveFirst + c, r.reserve_spent[c]);
    }
    row.Set(kWallMs, r.total_wall_ms);
    row.SetEscaped(kAnswerText, r.solution.answer.text);
    row.SetEscaped(kGoldenText, instance.golden_answer_text);
    row.SetEscaped(kQuestion, instance.question_text);
    row.SetEscaped(kFailureReason, r.failure_reason);
    row.Write(out);
  }
  out.close();

  if (channel != nullptr) {
    std::fprintf(stderr, "guidance 命中 %lu / 未命中 %lu\n",
                 static_cast<unsigned long>(channel->hits()),
                 static_cast<unsigned long>(channel->misses()));
    // 未命中非零意味着有案例走了 canonical fallback，此时不能声称
    // LLM 提议带来了收益。这条纪律写在 guidance_cache.h，
    // 因此必须在这里显式打印，而不是让人去翻代码才知道。
    if (channel->misses() > 0) {
      std::fprintf(stderr,
                   "⚠ 有 %lu 次未命中走了 fallback，"
                   "本轮结果不能用于声称 LLM 提议的收益\n",
                   static_cast<unsigned long>(channel->misses()));
    }
  }

  std::fprintf(stderr, "\nIR 里共 %lu 案，本次处理 %lu 案"
                       "（其中无 golden 跳过 %lu）\n",
               static_cast<unsigned long>(total_cases),
               static_cast<unsigned long>(ran),
               static_cast<unsigned long>(skipped_excluded));
  std::fprintf(stderr, "K2 通过 %lu 案；可评分 %lu 案\n",
               static_cast<unsigned long>(k2_pass),
               static_cast<unsigned long>(scorable));
  if (scorable > 0) {
    std::fprintf(stderr,
                 "可评分案上 mean entity_coverage = %.4f，mean path_f1 = %.4f\n",
                 coverage_sum / static_cast<double>(scorable),
                 f1_sum / static_cast<double>(scorable));
    // 分母必须同时报出来。只在可评分案上取 mean 会随解析率漂移，
    // 而解析率（300/555）本身就是结果口径的一部分。
    std::fprintf(stderr, "（分母是 %lu，不是 %lu；两个口径的 mean 不可比）\n",
                 static_cast<unsigned long>(scorable),
                 static_cast<unsigned long>(total_cases));
  }
  std::fprintf(stderr, "结果写入 %s\n", opt.out.c_str());
  return 0;
}
