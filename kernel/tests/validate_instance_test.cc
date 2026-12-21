// ValidateInstance 的行为测试。
//
// 断言的是可观察契约：给定一个 Instance + ObjectiveSpec，守卫返回 true/false
// 并给出非空错误说明。不断言内部检查顺序，那是实现细节。
//
// 每条检查配一个「只破坏这一个字段」的用例。缺了这一步，一个恒返回 false 的
// 实现也能通过「合法输入被拒」之外的所有断言。
//
// 基线用 params.h 的默认值构造，因此本测试同时证明：那六个 frozen 参数的
// 暂定值确实能通过守卫。若 τ_Q 或 b_m 的暂定值与守卫规则矛盾，这里会红。
#include <cstdio>
#include <string>

#include "rsi/kernel/harness_api.h"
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

// 合法基线。controls_visible 非空，因此 use_quality 可以为真。
k::Instance MakeValidInstance() {
  k::Instance in;
  in.alpha = p::kAlpha;
  in.beta = p::kBeta;
  in.quality_threshold_tau_q = p::kQualityThresholdTauQ;
  in.beam_width = p::kBeamWidth;
  in.counterexample_min_samples = p::kCounterexampleMinSamples;
  in.counterexample_rate_tau = p::kCounterexampleRateTau;
  in.budget.min_charge_epsilon = p::kMinChargeEpsilon;
  in.budget.finalization_reserve_ratio = p::kFinalizationReserveRatio;
  in.controls_visible = {1, 2, 3};
  in.controls_test = {4, 5};
  return in;
}

// 用「改一个字段」的方式生成非法实例，避免每个用例重复整份构造。
void ExpectRejected(const char* what, void (*mutate)(k::Instance*, k::ObjectiveSpec*)) {
  k::Instance in = MakeValidInstance();
  k::ObjectiveSpec obj;
  mutate(&in, &obj);
  std::string error;
  const bool accepted = k::ValidateInstance(in, obj, &error);
  Expect(!accepted && !error.empty(), what);
  if (accepted) {
    std::printf("        守卫接受了本应拒绝的实例\n");
  } else if (error.empty()) {
    std::printf("        拒绝了但没给错误说明\n");
  }
}

}  // namespace

int main() {
  std::printf("ValidateInstance\n");

  // 合法基线必须通过。这是其余断言的前提：若基线就被拒，
  // 后面每个「拒绝」用例都可能是因为基线本身非法而通过，证明不了任何东西。
  {
    const k::Instance in = MakeValidInstance();
    const k::ObjectiveSpec obj;
    std::string error;
    const bool ok = k::ValidateInstance(in, obj, &error);
    Expect(ok, "params.h 默认值构成的基线被接受");
    if (!ok) std::printf("        %s\n", error.c_str());
  }

  // 数据集无 controls 时，use_quality = false 是合法退化，必须被接受。
  {
    k::Instance in = MakeValidInstance();
    in.controls_visible.clear();
    k::ObjectiveSpec obj;
    obj.use_quality = false;
    std::string error;
    Expect(k::ValidateInstance(in, obj, &error),
           "无 controls 且 use_quality=false 被接受（合法退化）");
    if (!error.empty()) std::printf("        %s\n", error.c_str());
  }

  ExpectRejected("beam_width == 0 被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->beam_width = 0;
  });
  ExpectRejected("n_min == 0 被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->counterexample_min_samples = 0;
  });
  ExpectRejected("epsilon <= 0 被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->budget.min_charge_epsilon = 0.0;
  });
  ExpectRejected("epsilon 为负被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->budget.min_charge_epsilon = -1.0;
  });
  ExpectRejected("reserve_ratio == 1 被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->budget.finalization_reserve_ratio = 1.0;
  });
  ExpectRejected("reserve_ratio 为负被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->budget.finalization_reserve_ratio = -0.1;
  });
  ExpectRejected("alpha + beta != 1 被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->alpha = 0.7;
  });
  ExpectRejected("beta 为负被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->alpha = 1.5;
    in->beta = -0.5;
  });
  ExpectRejected("tau_Q 出 [0,1] 被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->quality_threshold_tau_q = 1.5;
  });
  ExpectRejected("tau_ce 出 [0,1] 被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->counterexample_rate_tau = -0.1;
  });
  ExpectRejected("controls 交集非空被拒", [](k::Instance* in, k::ObjectiveSpec*) {
    in->controls_test = {3, 4};  // 3 与 visible 重叠
  });
  ExpectRejected("use_quality 为真但无 controls 被拒",
                 [](k::Instance* in, k::ObjectiveSpec*) {
                   in->controls_visible.clear();
                 });

  // 浮点容差：二进制下 0.7 + 0.3 不精确等于 1.0，
  // 用精确相等会把合法配置判成违反单纯形约束。这条断言的是「被接受」。
  {
    k::Instance in = MakeValidInstance();
    in.alpha = 0.7;
    in.beta = 0.3;
    const k::ObjectiveSpec obj;
    std::string error;
    const bool ok = k::ValidateInstance(in, obj, &error);
    Expect(ok, "alpha=0.7 / beta=0.3 被接受（单纯形约束带浮点容差）");
    if (!ok) std::printf("        %s\n", error.c_str());
  }

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
