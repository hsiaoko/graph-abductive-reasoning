// case IR 读取器的行为测试。
//
// 重点是 TSV 特有的失败形态：一个未转义的制表符会让某一行的列数错位，
// 而错位可能要到很后面才表现出来。因此每条错误都必须带行号，
// 且错误信息要提示「多半是未转义的制表符」这个最常见的原因。
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "rsi/kernel/case_ir.h"

namespace {

namespace k = rsi::kernel;

int g_failures = 0;
const char* kPath = "/tmp/rsi_case_ir_test.tsv";

void Expect(bool ok, const char* what) {
  if (ok) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s\n", what);
    ++g_failures;
  }
}

void Write(const std::string& content) {
  std::ofstream f(kPath, std::ios::binary);
  f << content;
}

bool Load(std::vector<k::CaseIr>* out, std::string* error) {
  return k::LoadCaseIr(kPath, out, error);
}

void ExpectRejected(const std::string& content, const char* what,
                    const char* must_contain = nullptr) {
  Write(content);
  std::vector<k::CaseIr> out;
  std::string error;
  const bool ok = Load(&out, &error);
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

// 一个合法的 3 槽案 + 一个合法的 4 槽案 + 一个被排除的案。
// 转义字段刻意含制表符、换行与反斜杠。
const char* kGood =
    "# 注释行\n"
    "VERSION\t1\n"
    "CASE\t1\t问题\\t含制表符\t答案\\n含换行\t\n"
    "GOAL\t1\t7\n"
    "ANCHOR\t1\t42\n"
    "OBS_FACT\t1\te(1,2,3)\n"
    "MASKED\t1\te(1,2,3)\n"
    "VALIDATED\t1\te(9,8,7)\n"
    "CTRL_VIS\t1\t5\n"
    "CTRL_TEST\t1\t6\n"
    "GP_NODE\t1\t0\t10\n"
    "GP_NODE\t1\t1\t11\n"
    "GP_NODE\t1\t2\t12\n"
    "GP_REL\t1\t0\t100\n"
    "GP_REL\t1\t1\t101\n"
    "GP_ENT\t1\t0\tcharles h. robbins\tCharles H. Robbins\t10\tPERSON\n"
    "GP_ENT\t1\t1\tcsco\tCSCO\t11\tORG\n"
    "GP_ENT\t1\t2\tapjc revenue\tAPJC Revenue\t12\tFIN_METRIC\n"
    "GP_PROV\t1\t0\tCSCO_10k_2022.pdf|page_111|chunk_1\n"
    "GP_PROV\t1\t1\tCSCO_10k_2024.pdf|page_76|chunk_4\n"
    "STRATUM\t1\tpattern\tPERSON -> Discloses -> FIN_METRIC\n"
    "STRATUM\t1\thop_count\t2\n"
    "CASE\t2\t四槽案\t答案\t\n"
    "GOAL\t2\t7\n"
    "GP_ENT\t2\t0\ta\tA\t20\tORG_REG\n"
    "GP_ENT\t2\t1\tb\tB\t21\tORG\n"
    "GP_ENT\t2\t2\tc\tC\t22\tSEGMENT\n"
    "GP_ENT\t2\t3\td\tD\t23\tFIN_METRIC\n"
    "CASE\t3\t被排除的案\t\t消歧后仍有 4 个候选\n";

}  // namespace

int main() {
  std::printf("CaseIr\n");

  // --- 正常加载 ----------------------------------------------------------
  {
    Write(kGood);
    std::vector<k::CaseIr> cases;
    std::string error;
    const bool ok = Load(&cases, &error);
    Expect(ok, "合法文件加载成功");
    if (!ok) {
      std::printf("        %s\n", error.c_str());
      return 1;
    }
    Expect(cases.size() == 3, "三个案");
    Expect(cases[0].case_id == "1", "case_id 正确");
    Expect(!cases[0].excluded(), "excluded_reason 为空时 excluded() 为假");
    Expect(cases[2].excluded(), "excluded_reason 非空时 excluded() 为真");

    // 转义往返
    Expect(cases[0].question_text == "问题\t含制表符",
           "制表符被正确反转义");
    Expect(cases[0].golden_answer_text == "答案\n含换行",
           "换行被正确反转义");
    Expect(cases[0].excluded_reason.empty(),
           "空的 excluded_reason 保持为空（连续制表符间的空字段不被吞掉）");

    // 变长槽：3 槽与 4 槽都要能装
    Expect(cases[0].golden_path.entities.size() == 3, "案 1 有 3 个实体槽");
    Expect(cases[1].golden_path.entities.size() == 4,
           "案 2 有 4 个实体槽（固定三槽模型会丢掉这一案的中间实体）");
    Expect(cases[0].golden_path.entities[2].graph_name == "apjc revenue",
           "graph_name 是图里的真实名");
    Expect(cases[0].golden_path.entities[2].display_name == "APJC Revenue",
           "display_name 另存，不与 graph_name 混");
    Expect(cases[0].golden_path.entities[2].vertex == 12, "vertex id 正确");
    Expect(cases[0].golden_path.entities[1].position == 1, "position 正确");

    Expect(cases[0].golden_path.nodes.size() == 3, "3 个路径顶点");
    Expect(cases[0].golden_path.relations.size() == 2, "2 个路径关系");
    Expect(cases[0].golden_path.provenance.size() == 2, "2 条 provenance");
    Expect(cases[0].goal_condition == 7, "goal_condition 正确");
    Expect(cases[0].observation_anchors.size() == 1 &&
               cases[0].observation_anchors[0] == 42,
           "observation anchor 正确");
    Expect(cases[0].controls_visible.size() == 1 &&
               cases[0].controls_test.size() == 1,
           "两个控制集分别加载");
    Expect(cases[0].controls_visible[0] != cases[0].controls_test[0],
           "两个控制集不相交（由 loader 保证，此处核对未被读串）");
    Expect(cases[0].strata.size() == 2, "2 个分层标签");
    Expect(cases[0].strata[1].first == "hop_count" &&
               cases[0].strata[1].second == "2",
           "分层标签的键值正确");

    // 被排除的案没有 golden path
    Expect(!cases[2].has_golden_path, "被排除的案没有 golden path");
    Expect(cases[2].excluded_reason == "消歧后仍有 4 个候选",
           "排除原因被完整读回");
  }

  // --- UnescapeField 单独测 ----------------------------------------------
  {
    Expect(k::UnescapeField("a\\tb") == "a\tb", "UnescapeField 还原制表符");
    Expect(k::UnescapeField("a\\\\b") == "a\\b", "UnescapeField 还原反斜杠");
    Expect(k::UnescapeField("a\\\\tb") == "a\\tb",
           "原文里的反斜杠加 t 不被误当成制表符（链式 replace 会错在这里）");
    Expect(k::UnescapeField("") == "", "空串还原为空串");
    Expect(k::UnescapeField("trailing\\") == "trailing\\",
           "末尾孤立反斜杠不越界读");
  }

  // --- 版本 --------------------------------------------------------------
  ExpectRejected("CASE\t1\tq\ta\t\n", "缺 VERSION 被拒", "VERSION");
  ExpectRejected("VERSION\t2\nCASE\t1\tq\ta\t\n", "版本不符被拒", "版本不符");
  ExpectRejected("VERSION\tx\nCASE\t1\tq\ta\t\n", "版本非整数被拒");
  ExpectRejected("# 只有注释\n", "只有注释的文件被拒", "VERSION");

  // --- 顺序与结构 --------------------------------------------------------
  ExpectRejected("VERSION\t1\nGOAL\t1\t7\n", "记录出现在 CASE 之前被拒",
                 "CASE 行之前");
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\t\nCASE\t1\tq2\ta2\t\n",
                 "case_id 重复被拒", "重复");
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\t\nGOAL\t1\t7\nGOAL\t1\t8\n",
                 "一案两个 GOAL 被拒", "只允许一个");
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\t\nWAT\t1\tx\n",
                 "未知记录类型被拒", "未知记录类型");

  // --- 列数与转义 --------------------------------------------------------
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\n", "CASE 列数不足被拒", "5 列");
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\t\nANCHOR\t1\t42\t99\n",
                 "ANCHOR 列数过多被拒", "未转义的制表符");

  // --- 数值与连续性 ------------------------------------------------------
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\t\nANCHOR\t1\tabc\n",
                 "非整数顶点 id 被拒", "不是整数");
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\t\nANCHOR\t1\t12abc\n",
                 "半截数字被拒（strtol 会静默解析成 12）", "不是整数");
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\t\nGP_NODE\t1\t0\t10\n"
                 "GP_NODE\t1\t2\t11\n",
                 "GP_NODE position 不连续被拒", "不连续");
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\t\nGP_ENT\t1\t1\ta\tA\t1\tT\n",
                 "GP_ENT position 不从 0 开始被拒", "不连续");
  ExpectRejected("VERSION\t1\nCASE\t1\tq\ta\t\nGP_NODE\t1\t-1\t10\n",
                 "负 position 被拒", "为负");

  // --- 行号 --------------------------------------------------------------
  {
    Write("VERSION\t1\nCASE\t1\tq\ta\t\nCASE\t2\tq\ta\t\nANCHOR\t9\t1\n");
    std::vector<k::CaseIr> out;
    std::string error;
    Load(&out, &error);
    Expect(error.find("第 4 行") != std::string::npos,
           "错误信息带行号（几十万行的文件里没有行号等于没有信息）");
  }

  // --- 文件不存在 --------------------------------------------------------
  {
    std::vector<k::CaseIr> out;
    std::string error;
    Expect(!k::LoadCaseIr("/tmp/不存在的文件.tsv", &out, &error) &&
               !error.empty(),
           "文件不存在时明确报错");
  }

  std::remove(kPath);
  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
