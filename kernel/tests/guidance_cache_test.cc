// guidance 缓存读取器与 FileGuidanceChannel 的行为测试。
//
// 重点是「加载期就拒绝永远无法 ground 的模板」。这类模板若被放行，
// 每轮都会被提出、每轮都失败，日志里只看到「假设质量差」，
// 而真因是模板引用了图里不存在的符号或不受支持的谓词。
#include <cstdio>
#include <fstream>
#include <string>
#include <variant>

#include "rsi/kernel/graph.h"
#include "rsi/kernel/guidance_cache.h"

namespace {

namespace k = rsi::kernel;

int g_failures = 0;
const char* kPath = "/tmp/rsi_guidance_cache_test.tsv";

void Expect(bool ok, const char* what) {
  if (ok) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s\n", what);
    ++g_failures;
  }
}

k::SymbolTable g_sym;
k::SymbolId S(const char* n) { return g_sym.Intern(n); }

void Write(const std::string& content) {
  std::ofstream f(kPath, std::ios::binary);
  f << content;
}

void ExpectRejected(const std::string& content, const char* what,
                    const char* must_contain = nullptr) {
  Write(content);
  k::TemplateCache cache;
  std::string error;
  const bool ok = k::LoadGuidanceCache(kPath, g_sym, &cache, &error);
  bool good = !ok && !error.empty();
  if (good && must_contain != nullptr) {
    good = error.find(must_contain) != std::string::npos;
  }
  Expect(good, what);
  if (ok) {
    std::printf("        本应拒绝却加载成功了\n");
  } else {
    std::printf("        原因: %s\n", error.c_str());
  }
}

// 一个合法模板：discloses(x0,x1) 由 has_stake_in(x2,x0) 解释。
// 三变量，根为 x0。
const char* kGood =
    "# 注释\n"
    "VERSION\t1\n"
    "TEMPLATE\tt1\tdiscloses\t0\tproposed\n"
    "VAR\tt1\t0\tx0\tORG\n"
    "VAR\tt1\t1\tx1\tFIN_METRIC\n"
    "VAR\tt1\t2\tx2\tPERSON\n"
    "ATOM\tt1\t0\tedge\t2\t0\thas_stake_in\t\t\t\n"
    "HEAD\tt1\tedge\t0\t1\tdiscloses\n";

struct Symbols {
  k::SymbolId org, fin, person, discloses, stake;
  Symbols()
      : org(S("ORG")),
        fin(S("FIN_METRIC")),
        person(S("PERSON")),
        discloses(S("discloses")),
        stake(S("has_stake_in")) {}
};
Symbols g_init;  // 在任何测试前把符号表填好

}  // namespace

int main() {
  std::printf("GuidanceCache\n");

  // --- 正常加载 ----------------------------------------------------------
  {
    Write(kGood);
    k::TemplateCache cache;
    std::string error;
    const bool ok = k::LoadGuidanceCache(kPath, g_sym, &cache, &error);
    Expect(ok, "合法缓存加载成功");
    if (!ok) {
      std::printf("        %s\n", error.c_str());
      return 1;
    }
    Expect(cache.size() == 1, "一个 goal condition 分组");
    Expect(cache.count("discloses") == 1, "按名字索引到 discloses");
    const auto& rules = cache["discloses"];
    Expect(rules.size() == 1, "该组一个模板");
    Expect(rules[0].template_id == "t1", "template_id 正确");
    Expect(rules[0].pattern.query_vars.size() == 3, "3 个查询变量");
    Expect(rules[0].pattern.var_types.size() == 3, "var_types 等长");
    Expect(rules[0].pattern.var_types[0] == g_init.org,
           "x0 的类型解析成 ORG 的 SymbolId");
    Expect(rules[0].pattern.var_types[2] == g_init.person,
           "x2 的类型解析成 PERSON");
    Expect(rules[0].pattern.root_var == 0, "root_var = 0");
    Expect(rules[0].pattern.antecedent.size() == 1, "1 个前件原子");
    const auto* e =
        std::get_if<k::EdgePredicate>(&rules[0].pattern.antecedent[0].body);
    Expect(e != nullptr && e->var_src == 2 && e->var_dst == 0 &&
               e->label == g_init.stake,
           "边原子的 var_src/var_dst/label 正确");
    Expect(!rules[0].pattern.antecedent[0].negated, "negated 为假");
    const auto* h = std::get_if<k::EdgePredicate>(&rules[0].head.body);
    Expect(h != nullptr && h->var_src == 0 && h->var_dst == 1 &&
               h->label == g_init.discloses,
           "HEAD 解析正确");
    Expect(rules[0].reading == k::Reading::kProposed, "reading 为 proposed");
    Expect(rules[0].source == "llm-cache", "source 标记为 llm-cache");
  }

  // --- FileGuidanceChannel ----------------------------------------------
  {
    Write(kGood);
    k::TemplateCache cache;
    std::string error;
    k::LoadGuidanceCache(kPath, g_sym, &cache, &error);
    k::FileGuidanceChannel channel(std::move(cache), g_sym);

    k::GuidanceRequest req;
    req.kind = k::GuidanceRequest::Kind::kProposeTemplate;
    req.goal_condition = g_init.discloses;
    const auto hit = channel.Send(req);
    Expect(hit.ok && !hit.used_fallback, "命中缓存，不走 fallback");
    Expect(hit.proposed_rules.size() == 1, "返回 1 条模板");
    Expect(channel.hits() == 1 && channel.misses() == 0, "命中计数为 1");

    k::GuidanceRequest miss_req = req;
    // 不用 S() 造无效 id：S() 会 intern，把这个名字加进全局符号表，
    // 后续「符号不存在应被拒」的用例就会因为查得到而失败。
    // 测试之间不得通过全局符号表互相污染。
    miss_req.goal_condition = static_cast<k::SymbolId>(987654);
    const auto miss = channel.Send(miss_req);
    Expect(miss.ok && miss.used_fallback, "未命中时走 canonical fallback");
    Expect(miss.proposed_rules.empty(), "未命中时不返回模板（不猜近似的）");
    Expect(channel.misses() == 1, "未命中计数为 1");

    k::GuidanceRequest sched;
    sched.kind = k::GuidanceRequest::Kind::kSchedule;
    const auto sched_resp = channel.Send(sched);
    Expect(sched_resp.used_fallback,
           "非 kProposeTemplate 的请求走 fallback（缓存只存模板）");
  }

  // --- 加载期拒绝：符号不存在 -------------------------------------------
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tZZZ_no_such_goalcond\t0\tproposed\n"
      "VAR\tt1\t0\tx0\tORG\nHEAD\tt1\tedge\t0\t0\tdiscloses\n",
      "goal condition 不在图的符号表里被拒", "goal condition");
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\n"
      "VAR\tt1\t0\tx0\tORG\nVAR\tt1\t1\tx1\t不存在的类型\n"
      "HEAD\tt1\tedge\t0\t1\tdiscloses\n",
      "顶点类型不在符号表里被拒", "顶点类型");
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\n"
      "VAR\tt1\t0\tx0\tORG\nVAR\tt1\t1\tx1\tFIN_METRIC\n"
      "ATOM\tt1\t0\tedge\t0\t1\tZZZ_no_such_label\t\t\t\n"
      "HEAD\tt1\tedge\t0\t1\tdiscloses\n",
      "边标签不在符号表里被拒", "边标签");

  // --- 加载期拒绝：ML 谓词整个文件拒绝 ----------------------------------
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\n"
      "VAR\tt1\t0\tx0\tORG\nVAR\tt1\t1\tx1\tFIN_METRIC\n"
      "ATOM\tt1\t0\tml\t0\t1\tsim_model\t\t\t\n"
      "HEAD\tt1\tedge\t0\t1\tdiscloses\n",
      "ML 谓词模板使整个缓存被拒（不是静默跳过该条）", "ML 谓词");

  // --- 加载期拒绝：结构不完整 -------------------------------------------
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\n"
      "VAR\tt1\t0\tx0\tORG\nATOM\tt1\t0\tedge\t0\t0\tdiscloses\t\t\t\n",
      "缺 HEAD 被拒", "HEAD");
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\n"
      "VAR\tt1\t0\tx0\tORG\nVAR\tt1\t2\tx1\tFIN_METRIC\n"
      "HEAD\tt1\tedge\t0\t1\tdiscloses\n",
      "VAR index 不连续被拒", "不连续");
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tdiscloses\t5\tproposed\n"
      "VAR\tt1\t0\tx0\tORG\nHEAD\tt1\tedge\t0\t0\tdiscloses\n",
      "root_var 越界被拒", "root_var");
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\n"
      "VAR\tt1\t0\tx0\tORG\n"
      "ATOM\tt1\t0\tedge\t0\t7\tdiscloses\t\t\t\n"
      "HEAD\tt1\tedge\t0\t0\tdiscloses\n",
      "原子的变量下标越界被拒", "越界");
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\n"
      "VAR\tt1\t0\tx0\tORG\nHEAD\tt1\tedge\t0\t0\tdiscloses\n"
      "TEMPLATE\tt1\tdiscloses\t0\tproposed\n",
      "template_id 重复被拒", "重复");
  ExpectRejected(
      "VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\n"
      "HEAD\tt1\tedge\t0\t0\tdiscloses\n",
      "没有 VAR 记录的模板被拒", "VAR");

  // --- 加载期拒绝：格式与版本 -------------------------------------------
  ExpectRejected("TEMPLATE\tt1\tdiscloses\t0\tproposed\n",
                 "缺 VERSION 被拒", "VERSION");
  ExpectRejected("VERSION\t2\n", "版本不符被拒", "版本不符");
  ExpectRejected("VERSION\t1\nWAT\tx\n", "未知记录类型被拒", "未知记录类型");
  ExpectRejected("VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\twat\n"
                 "VAR\tt1\t0\tx0\tORG\nHEAD\tt1\tedge\t0\t0\tdiscloses\n",
                 "reading 非法被拒", "reading");
  ExpectRejected("VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\n"
                 "VAR\tt1\t0\tx0\tORG\nHEAD\tt1\tattr\t0\t0\tamount\n",
                 "HEAD 非 edge 被拒", "只支持 kind=edge");

  // --- 行号 --------------------------------------------------------------
  {
    Write("VERSION\t1\nTEMPLATE\tt1\tdiscloses\t0\tproposed\nWAT\tx\n");
    k::TemplateCache cache;
    std::string error;
    k::LoadGuidanceCache(kPath, g_sym, &cache, &error);
    Expect(error.find("第 3 行") != std::string::npos,
           "错误信息带行号");
  }

  std::remove(kPath);
  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
