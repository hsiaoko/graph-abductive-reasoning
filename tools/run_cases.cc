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
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "rsi/kernel/case_ir.h"
#include "rsi/kernel/graph_ir.h"
#include "rsi/kernel/guidance_cache.h"
#include "rsi/kernel/harness.h"
#include "rsi/kernel/dlopen_solver.h"
#include "rsi/solver/variants.h"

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
  // 随机抽取 sample 个案来跑，seed 决定抽到哪些。0 = 跑全部。
  //
  // 这不是为了省时间（555 案只要 3 秒），而是 G1 需要它：
  // 整条流水线是确定性的，同一变体重复跑 5 次结果逐字相同，
  // 于是 run 间方差恒为 0，V_b/V_w 无从计算。architecture.md §8.3
  // 本来就把评测集大小设成设计变量（S1 小集 / S2 中集用于选择），
  // 所以「抽到哪些案」正是选择过程真实面对的噪声来源。
  std::size_t sample = 0;
  unsigned long seed = 0;

  // 分量级预算覆盖。0 = 用 DefaultBudget 的值。
  //
  // 为什么不用 --budget-scale：单一 scale 会同时缩放 kModelCall，
  // 而一次 guidance 调用固定花 1.0，把它的额度缩到 1 以下会让提议通道
  // 直接失效——于是「预算变紧」与「提议通道被关掉」两件事混在一起，
  // 变体间的分差再也归因不到策略上。
  double limit_graph_op = 0.0;
  double limit_predicate_eval = 0.0;
  double limit_certificate = 0.0;
  double limit_model_call = 0.0;

  // 答案文本的截断长度。0 = 不截断。
  //
  // 不截断时一个「全吐」变体能产出十万条链、答案文本几十 MB，
  // 单个 TSV 字段直接撑爆（Python csv 默认上限 131072 字节，
  // 读的时候报 field larger than field limit）。
  // 截断后叙述类指标（eval/answer_metrics.py）在该文件上**无效**，
  // 因此截断长度会写进文件头，且 answer_text_len 单独给一列——
  // 长度是真值，文本只是诊断用的前缀。
  std::size_t truncate_answer = 0;

  // 任意 Policy，形如 "beam_cap=4,dedup_by_head=1,max_templates=3"。
  // 非空时忽略 --solver 的注册名，直接构造一个 PolicySolver。
  //
  // 选择循环必须在**整个策略空间**里搜，不能只在 7 个手写变体名里挑：
  // 只挑注册名的话，「随机变异」退化成「在 7 个里抽签」，
  // 那测的是我手写的这几个点好不好，不是搜索空间有没有坡度。
  std::string policy_spec;

  // 动态库 Solver 的路径（LLM_author 的产物）。非空时优先于 --solver/--policy。
  std::string solver_so;

  // 只跑这个文件里列出的 case_id（每行一个）。
  //
  // 选择循环要求 val 与 test **不相交**，且 test 全程只评一次、
  // 对 proposer 不可见（architecture.md §8.1 第 6 条、§8.3 的 S3）。
  // 把池子显式落成文件而不是靠 --sample 的 seed 隐式划分，
  // 是为了让「这一轮到底评了哪些案」可审计：seed 划分一旦改了抽样代码
  // 就会漂移，而两个池子悄悄重叠会让 test 分数变成 val 分数，
  // 那正是 AIDE² 把选择分数藏起来要防的事。
  std::string case_ids_file;
};

void Usage(const char* argv0) {
  std::fprintf(stderr,
               "用法：%s --graph-ir DIR --cases FILE --out FILE\n"
               "      [--guidance FILE] [--graph-version NAME] [--solver NAME]\n"
               "      [--limit N] [--offset N] [--budget-scale X]\n"
               "      [--sample N --seed S] [--use-quality] [--warm]\n"
               "      [--limit-graph-op X] [--limit-predicate-eval X]\n"
               "      [--limit-certificate X] [--limit-model-call X]\n"
               "      [--truncate-answer N]\n"
               "      [--policy beam_cap=4,dedup_by_head=1,max_templates=3]\n"
               "      [--solver-so PATH]\n"
               "      [--case-ids-file PATH]\n"
               "      Solver 变体名见 rsi::solver::VariantNames()\n",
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
    } else if (a == "--sample") {
      if ((v = need(&i)) == nullptr) return false;
      o->sample = static_cast<std::size_t>(std::strtoull(v, nullptr, 10));
    } else if (a == "--seed") {
      if ((v = need(&i)) == nullptr) return false;
      o->seed = std::strtoul(v, nullptr, 10);
    } else if (a == "--limit-graph-op") {
      if ((v = need(&i)) == nullptr) return false;
      o->limit_graph_op = std::strtod(v, nullptr);
    } else if (a == "--limit-predicate-eval") {
      if ((v = need(&i)) == nullptr) return false;
      o->limit_predicate_eval = std::strtod(v, nullptr);
    } else if (a == "--limit-certificate") {
      if ((v = need(&i)) == nullptr) return false;
      o->limit_certificate = std::strtod(v, nullptr);
    } else if (a == "--limit-model-call") {
      if ((v = need(&i)) == nullptr) return false;
      o->limit_model_call = std::strtod(v, nullptr);
    } else if (a == "--truncate-answer") {
      if ((v = need(&i)) == nullptr) return false;
      o->truncate_answer =
          static_cast<std::size_t>(std::strtoull(v, nullptr, 10));
    } else if (a == "--solver-so") {
      if ((v = need(&i)) == nullptr) return false;
      o->solver_so = v;
    } else if (a == "--policy") {
      if ((v = need(&i)) == nullptr) return false;
      o->policy_spec = v;
    } else if (a == "--case-ids-file") {
      if ((v = need(&i)) == nullptr) return false;
      o->case_ids_file = v;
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

// 按名字从变体注册表取 Solver。进程内直接构造，不走 dlopen。
//
// solver_path 被忽略而不是报错：A′ 方案里演化个体是独立动态库，
// 工厂要 dlopen + 取符号，届时本类会被替换。现在就把 path 当错误会让
// 之后换成动态库时所有调用点都要改。
//
// 名字解析失败必须在**这里**失败，不能退回某个默认变体：
// 猜错名字会让「跑了 beam1」静默变成「跑了 all」，
// 而两者分数不同，报告里看不出任何区别。
// 解析 "k=v,k=v" 形式的 Policy 说明。
//
// 未知键必须报错而不是忽略：忽略会让「beam_cap=4」被误写成「beamcap=4」时
// 静默变成默认值 0（= 不限），于是你以为在测窄 beam、实际在测全吐，
// 而分数看起来完全正常。
bool ParsePolicySpec(const std::string& spec, rsi::solver::Policy* out,
                     std::string* error) {
  *out = rsi::solver::Policy{};
  std::size_t begin = 0;
  while (begin <= spec.size()) {
    const std::size_t comma = spec.find(',', begin);
    const std::string item =
        spec.substr(begin, comma == std::string::npos ? std::string::npos
                                                      : comma - begin);
    begin = (comma == std::string::npos) ? spec.size() + 1 : comma + 1;
    if (item.empty()) continue;
    const std::size_t eq = item.find('=');
    if (eq == std::string::npos) {
      *error = "policy 项缺 '='：" + item;
      return false;
    }
    const std::string key = item.substr(0, eq);
    const std::string val = item.substr(eq + 1);
    const auto as_num = [&]() -> double {
      return std::strtod(val.c_str(), nullptr);
    };
    if (key == "use_guidance") {
      out->use_guidance = as_num() != 0.0;
    } else if (key == "max_templates") {
      out->max_templates = static_cast<std::size_t>(as_num());
    } else if (key == "beam_cap") {
      out->beam_cap = static_cast<std::size_t>(as_num());
    } else if (key == "dedup_by_head") {
      out->dedup_by_head = as_num() != 0.0;
    } else {
      *error = "未知的 policy 键：" + key +
               "（可用：use_guidance / max_templates / beam_cap / dedup_by_head）";
      return false;
    }
  }
  return true;
}

// 变体的规范名。选择循环用它当 archive 的个体标识与去重键，
// 因此必须与 Policy 一一对应：两个不同 Policy 得到同一个名字，
// archive 里就会出现「同名不同行为」的个体，谱系随之失真。
std::string CanonicalPolicyName(const rsi::solver::Policy& p) {
  return "g" + std::to_string(p.use_guidance ? 1 : 0) + "_t" +
         std::to_string(p.max_templates) + "_b" + std::to_string(p.beam_cap) +
         "_d" + std::to_string(p.dedup_by_head ? 1 : 0);
}

class VariantFactory final : public k::SolverFactory {
 public:
  std::unique_ptr<k::SolverBase> Create(const std::string& solver_path,
                                        std::string* error) override {
    (void)solver_path;
    if (!spec_.empty()) {
      return std::make_unique<rsi::solver::PolicySolver>(name_, policy_);
    }
    auto solver = rsi::solver::CreateVariant(name_);
    if (solver == nullptr && error != nullptr) {
      *error = "未知的 Solver 变体名：" + name_;
    }
    return solver;
  }
  explicit VariantFactory(std::string name) : name_(std::move(name)) {}
  VariantFactory(std::string name, rsi::solver::Policy policy)
      : name_(std::move(name)),
        policy_(policy),
        spec_("non-empty") {}

 private:
  std::string name_;
  rsi::solver::Policy policy_{};
  std::string spec_;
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
    "wall_ms\tanswer_text_len\tanswer_text_truncated\tanswer_text\t"
    "golden_answer_text\tquestion_text\tfailure_reason\t"
    "gate_c_pass\tgate_c_accounted_ratio\tkernel_wall_ms\t"
    "has_first_certificate\tpost_first_cert_spend_fraction\t"
    "graph_op_at_first_cert\tgraph_op_after_first_cert\t"
    "max_single_ground_graph_op\tground_calls\t"
    "phase_ground_ms\tphase_check_ms\tphase_certify_ms\tphase_assemble_ms\t"
    "phase_invalidate_ms\tphase_finalize_ms\tphase_guidance_ms\t"
    "phase_solver_side_ms";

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
// 列下标，**严格按 kColumns 的表头顺序**。用具名常量而不是裸数字：
// 57 列的文件里写错一个下标不会报错，只会让某个指标出现在另一列的名字下面，
// 而 Python 侧的 DictReader 照样解析成功。
//
// 末尾的 kColumnCount 是终止符，使「总列数」由枚举自己推出，
// 再与 CountColumns(kColumns) 核对——两边任何一处增删列而对不上时，
// 启动即失败，不会产出一份列数不对的文件。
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
  kSpentFirst,     // 之后 kCostComponentCount 列是搜索预算各分量
  // 两组分量都必须输出：fitness 的 cost 键把两组合起来算，
  // 只输出一组就无法从结果文件复算 cost，也就无法核对 fitness。
  kReserveFirst = kSpentFirst + k::kCostComponentCount,
  kWallMs = kReserveFirst + k::kCostComponentCount,
  kAnswerLen,
  kAnswerTrunc,
  kAnswerText,
  kGoldenText,
  kQuestion,
  kFailureReason,
  // --- Gate C：成本归因守恒 ---
  kGateCPass,
  kGateCRatio,
  kKernelWallMs,
  kHasFirstCert,
  kPostFirstCertFrac,
  kGraphOpAtFirstCert,
  kGraphOpAfterFirstCert,
  // --- 成本归因：graph_op 沉淀是「一次枚举爆炸」还是「多次廉价枚举」 ---
  kMaxSingleGroundGop,
  kGroundCalls,
  kPhaseFirst,     // 之后 kKernelPhaseCount 列是各阶段墙钟
  kColumnCount = kPhaseFirst + k::kKernelPhaseCount,
};

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  if (!ParseArgs(argc, argv, &opt)) {
    Usage(argv[0]);
    return 2;
  }
  const std::size_t columns = CountColumns(kColumns);
  // 表头列数与枚举终止符必须一致。不一致说明有人加了列名忘了加枚举
  // （或反之），后果是某个指标写进另一列的名字下面，
  // 而 Python 侧的 DictReader 照样解析成功、不报错。
  if (columns != kColumnCount) {
    std::fprintf(stderr, "列定义与表头不一致：表头 %lu 列，枚举推出 %lu 列\n",
                 static_cast<unsigned long>(columns),
                 static_cast<unsigned long>(kColumnCount));
    return 1;
  }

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
  // 三者都在回答「跑哪个 Solver」，优先级 so > policy > 注册名。
  // 同时给多个时**必须报错**而不是静默选一个：静默选择会让日志里的
  // 变体名与实际跑的东西不符，而分数看起来完全正常。
  const int given = (opt.solver_so.empty() ? 0 : 1) +
                    (opt.policy_spec.empty() ? 0 : 1) +
                    (opt.solver == "v0" ? 0 : 1);
  if (given > 1) {
    std::fprintf(stderr,
                 "--solver-so / --policy / --solver 只能给一个（给了 %d 个）\n",
                 given);
    return 2;
  }
  std::unique_ptr<k::SolverFactory> factory_ptr;
  VariantFactory factory(opt.solver);
  std::string canonical = opt.solver;
  std::unique_ptr<k::DlopenSolverFactory> dlopen_factory;
  if (!opt.solver_so.empty()) {
    dlopen_factory = std::make_unique<k::DlopenSolverFactory>(opt.solver_so);
    factory_ptr = std::move(dlopen_factory);
    // 名字在加载后才知道（插件自报），先用文件名占位。
    canonical = "so:" + opt.solver_so;
  }
  if (!opt.policy_spec.empty()) {
    rsi::solver::Policy parsed;
    if (!ParsePolicySpec(opt.policy_spec, &parsed, &error)) {
      std::fprintf(stderr, "%s\n", error.c_str());
      return 2;
    }
    canonical = CanonicalPolicyName(parsed);
    factory = VariantFactory(canonical, parsed);
    factory_ptr.reset();
    std::fprintf(stderr, "策略：%s → %s\n", opt.policy_spec.c_str(),
                 canonical.c_str());
  }

  k::ObjectiveSpec objective = k::DefaultObjective();
  objective.use_quality = opt.use_quality;

  std::vector<std::string> case_ids = registered->ListCases(opt.cases, &error);
  if (case_ids.empty()) {
    std::fprintf(stderr, "没有可跑的案例：%s\n", error.c_str());
    return 1;
  }

  if (!opt.case_ids_file.empty()) {
    std::ifstream pool(opt.case_ids_file);
    if (!pool) {
      std::fprintf(stderr, "无法打开 --case-ids-file %s\n",
                   opt.case_ids_file.c_str());
      return 1;
    }
    std::set<std::string> wanted;
    std::string line;
    while (std::getline(pool, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (!line.empty()) wanted.insert(line);
    }
    // 保 IR 原序，不按池子文件的顺序：IR 顺序是全量跑与子集跑共用的口径，
    // 换序会让两次实验的逐案对齐错位。
    std::vector<std::string> kept;
    kept.reserve(case_ids.size());
    for (const std::string& id : case_ids) {
      if (wanted.count(id) != 0) kept.push_back(id);
    }
    // 池子里有而 IR 里没有的 id 必须报出来。静默丢弃会让「test 池 100 案」
    // 实际只评了 60 案，而分母写的是 100。
    if (kept.size() != wanted.size()) {
      std::fprintf(stderr,
                   "⚠ --case-ids-file 有 %lu 个 id，IR 里只匹配到 %lu 个\n",
                   static_cast<unsigned long>(wanted.size()),
                   static_cast<unsigned long>(kept.size()));
    }
    case_ids.swap(kept);
    std::fprintf(stderr, "案例池：%s（%lu 案）\n", opt.case_ids_file.c_str(),
                 static_cast<unsigned long>(case_ids.size()));
    if (case_ids.empty()) {
      std::fprintf(stderr, "案例池与 IR 无交集，没有可跑的案\n");
      return 1;
    }
  }

  // --sample 与 --limit/--offset 互斥。三者都在挑「跑哪些案」，
  // 叠加起来的语义没人说得清，而说不清的口径会让两次实验不可比。
  if (opt.sample != 0 && (opt.limit != 0 || opt.offset != 0)) {
    std::fprintf(stderr, "--sample 不能与 --limit/--offset 同时使用\n");
    return 2;
  }
  if (opt.sample != 0 && opt.sample < case_ids.size()) {
    // 洗牌下标而不是案号：案号是字符串，字典序会把 "10" 排在 "2" 前，
    // 直接 shuffle 案号再排序会破坏与全量跑的可比性。
    std::vector<std::size_t> idx(case_ids.size());
    for (std::size_t i = 0; i < idx.size(); ++i) idx[i] = i;
    // mt19937 的算法由标准规定，同一 seed 在任何实现上给出同一序列，
    // 因此抽样可复现。换成 rand() 或依赖 unordered 容器迭代序就不可复现了。
    std::mt19937 rng(static_cast<std::uint32_t>(opt.seed));
    std::shuffle(idx.begin(), idx.end(), rng);
    idx.resize(opt.sample);
    std::sort(idx.begin(), idx.end());
    std::vector<std::string> picked;
    picked.reserve(idx.size());
    for (const std::size_t i : idx) picked.push_back(case_ids[i]);
    case_ids.swap(picked);
    std::fprintf(stderr, "抽样：%lu 案（seed=%lu）\n",
                 static_cast<unsigned long>(case_ids.size()), opt.seed);
  }

  std::ofstream out(opt.out, std::ios::binary);
  if (!out) {
    std::fprintf(stderr, "无法写 %s\n", opt.out.c_str());
    return 1;
  }
  out << "# tools/run_cases.cc 的输出。逐案一行，字段名见下方表头行。\n"
      << "# solver=" << (dlopen_factory != nullptr
                             ? ("so:" + dlopen_factory->loaded_version())
                             : canonical)
      << "  seed=" << opt.seed
      << "  sample=" << (opt.sample == 0 ? "all" : std::to_string(opt.sample))
      << "  budget_scale=" << opt.budget_scale
      << "  cold=" << (opt.cold ? 1 : 0)
      << "  case_ids_file=" << (opt.case_ids_file.empty() ? "all"
                                                          : opt.case_ids_file)
      << "\n"
      << "# 预算额度 graph_op/pred_eval/cert/model_call = "
      << k::DefaultBudget(opt.budget_scale)
             .limit[static_cast<std::size_t>(k::CostComponent::kGraphOp)]
      << "/" << opt.limit_predicate_eval << "/" << opt.limit_certificate << "/"
      << opt.limit_model_call << "（0 表示用默认值）\n"
      << "# truncate_answer=" << opt.truncate_answer
      << (opt.truncate_answer != 0
              ? "  ⚠ 答案文本被截断，叙述类指标在本文件上无效"
              : "")
      << "\n"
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
    // 分量级覆盖。ε 与 B_s 比例**不可覆盖**：ε 变小会破坏终止性证明的前提，
    // B_s 比例变了会让定稿付不起，两者都属 params 的 frozen 实例参数。
    auto override_limit = [&instance](k::CostComponent c, double v) {
      if (v > 0.0) {
        instance.budget.limit[static_cast<std::size_t>(c)] = v;
      }
    };
    override_limit(k::CostComponent::kGraphOp, opt.limit_graph_op);
    override_limit(k::CostComponent::kPredicateEval, opt.limit_predicate_eval);
    override_limit(k::CostComponent::kCertificate, opt.limit_certificate);
    override_limit(k::CostComponent::kModelCall, opt.limit_model_call);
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

    k::SolverFactory& used = factory_ptr != nullptr ? *factory_ptr : factory;
    const k::RunResult r =
        harness.RunOnce(instance, objective, used, canonical, opt.cold);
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
    const std::string& text = r.solution.answer.text;
    const bool truncated =
        opt.truncate_answer != 0 && text.size() > opt.truncate_answer;
    // 长度写**真值**，文本只写前缀。截断后叙述类指标失效，
    // 但「答案有多长」这个量本身是 G1 诊断过生成的关键，不能一起丢。
    row.Set(kAnswerLen, text.size());
    row.Set(kAnswerTrunc, truncated);
    row.SetEscaped(kAnswerText,
                   truncated ? text.substr(0, opt.truncate_answer) : text);
    row.SetEscaped(kGoldenText, instance.golden_answer_text);
    row.SetEscaped(kQuestion, instance.question_text);
    row.SetEscaped(kFailureReason, r.failure_reason);
    row.Set(kFailureReason + 1, r.gate_c_pass);
    row.Set(kFailureReason + 2, r.gate_c_accounted_ratio);
    row.Set(kFailureReason + 3, r.kernel_wall_ms);
    row.Set(kHasFirstCert, r.has_first_certificate);
    row.Set(kPostFirstCertFrac, r.post_first_cert_spend_fraction);
    const double gop_at =
        r.spent_at_first_certificate[static_cast<std::size_t>(
            k::CostComponent::kGraphOp)];
    row.Set(kGraphOpAtFirstCert, gop_at);
    row.Set(kGraphOpAfterFirstCert,
            r.spent[static_cast<std::size_t>(k::CostComponent::kGraphOp)] -
                gop_at);
    // 成本归因：单次最大 Ground 扣费 + Ground 调用次数。诊断用这两者把
    // graph_op 沉淀区分为「一次枚举爆炸」（max ≈ 总量）与「多次廉价枚举
    // 累积」（max ≪ 总量、calls 大），两者修法相反。
    row.Set(kMaxSingleGroundGop, r.max_single_ground_graph_op);
    row.Set(kGroundCalls, static_cast<double>(r.ground_calls));
    for (std::size_t ph = 0; ph < k::kKernelPhaseCount; ++ph) {
      row.Set(kPhaseFirst + ph, r.phase_wall_ms[ph]);
    }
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
