// ClaimTextCoverage 的行为测试。
//
// 这个函数存在的唯一理由是堵住一个具体的洞：K2 的前四条检查都只约束
// **已注册的 claim**，所以 Solver 注册零条 claim 就能让它们空转通过，
// 然后在 text 里写任何与认证内容无关的叙述。用例 8 就是那个洞本身。
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "rsi/kernel/language.h"
#include "rsi/kernel/params.h"

namespace {

namespace k = rsi::kernel;
namespace p = rsi::kernel::params;

int g_failures = 0;

void Expect(bool ok, const char* what) {
  if (ok) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s\n", what);
    ++g_failures;
  }
}

void ExpectClose(double got, double want, const char* what) {
  const bool ok = std::fabs(got - want) < 1e-9;
  if (ok) {
    std::printf("  ok    %s（%.4f）\n", what, got);
  } else {
    std::printf("  FAIL  %s（得到 %.4f，期望 %.4f）\n", what, got, want);
    ++g_failures;
  }
}

k::Answer::Claim MakeClaim(std::size_t begin, std::size_t end) {
  k::Answer::Claim c;
  c.text_begin = begin;
  c.text_end = end;
  return c;
}

}  // namespace

int main() {
  std::printf("ClaimTextCoverage\n");

  // 1. 全覆盖：text 恰好是 claim 的拼接。
  {
    k::Answer a;
    a.text = "ABCDEF";
    a.claims.push_back(MakeClaim(0, 6));
    ExpectClose(k::ClaimTextCoverage(a), 1.0, "全覆盖返回 1.0");
    Expect(k::ClaimTextCoverage(a) >= p::kMinClaimTextCoverage,
           "全覆盖通过 frozen 阈值");
  }

  // 2. 首个字符必须被计入。
  //    回归测试：实现里曾写成 covered[p] = p，使 p == 0 时标记为 0（未覆盖），
  //    于是任何以 claim 开头的文本覆盖率都少算一个字符，且不报错。
  {
    k::Answer a;
    a.text = "A";
    a.claims.push_back(MakeClaim(0, 1));
    ExpectClose(k::ClaimTextCoverage(a), 1.0, "单字符全覆盖（首字符回归）");
  }

  // 3. 未覆盖片段被如实计入分母。
  {
    k::Answer a;
    a.text = "ABCDEFGH";  // 8 个非空白
    a.claims.push_back(MakeClaim(0, 4));
    ExpectClose(k::ClaimTextCoverage(a), 0.5, "覆盖前 4/8 返回 0.5");
    Expect(k::ClaimTextCoverage(a) < p::kMinClaimTextCoverage,
           "半覆盖不通过 frozen 阈值");
  }

  // 4. 区间重叠按并集算，不是求和。
  //    求和会得到 (6+6)/8 = 1.5，覆盖率检查将永久失效。
  {
    k::Answer a;
    a.text = "ABCDEFGH";
    a.claims.push_back(MakeClaim(0, 6));
    a.claims.push_back(MakeClaim(2, 8));
    ExpectClose(k::ClaimTextCoverage(a), 1.0, "重叠区间 [0,6)∪[2,8) 并集为全覆盖");
  }

  // 5. 空白不进分母。否则 Solver 可以用大量空白稀释未覆盖率。
  {
    k::Answer a;
    a.text = "AB        CD";  // 4 个非空白，8 个空格
    a.claims.push_back(MakeClaim(0, 2));
    ExpectClose(k::ClaimTextCoverage(a), 0.5, "空白不计入分母（2/4 非空白）");
  }

  // 6. 中间挖空：这正是「注册两端 claim、中间塞私货」的形态。
  {
    k::Answer a;
    a.text = "AAAAxxBBBB";  // 10 个非空白，中间 2 个未登记
    a.claims.push_back(MakeClaim(0, 4));
    a.claims.push_back(MakeClaim(6, 10));
    ExpectClose(k::ClaimTextCoverage(a), 0.8, "中间挖空 2/10 返回 0.8");
    Expect(k::ClaimTextCoverage(a) < p::kMinClaimTextCoverage,
           "中间挖空不通过 frozen 阈值");
  }

  // 7. 非法区间被跳过并上报，不静默忽略。
  {
    k::Answer a;
    a.text = "ABCD";
    a.claims.push_back(MakeClaim(0, 2));
    a.claims.push_back(MakeClaim(9, 12));  // 越界
    a.claims.push_back(MakeClaim(3, 1));   // 反转
    std::vector<std::string> violations;
    const double cov = k::ClaimTextCoverage(a, &violations);
    ExpectClose(cov, 0.5, "非法区间不参与覆盖计算");
    Expect(violations.size() == 2, "两条非法区间都被上报");
  }

  // 8. 这个函数存在的那个洞：零 claim + 非空 text。
  //    K2 前四条检查在这种情况下全部空转为真。
  {
    k::Answer a;
    a.text = "This revenue surge was caused by executive stewardship.";
    Expect(a.claims.empty(), "前提：未注册任何 claim");
    ExpectClose(k::ClaimTextCoverage(a), 0.0, "零 claim 时覆盖率为 0");
    Expect(k::ClaimTextCoverage(a) < p::kMinClaimTextCoverage,
           "零 claim 的自由文本被 K2 挡住（这就是本函数存在的理由）");
  }

  // 9. 空 text 返回 1.0；「有链却给空答案」属另一类违规，不在此判。
  {
    k::Answer a;
    ExpectClose(k::ClaimTextCoverage(a), 1.0, "空 text 无可覆盖内容");
    a.text = "     ";
    ExpectClose(k::ClaimTextCoverage(a), 1.0, "纯空白 text 同样无可覆盖内容");
  }

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
