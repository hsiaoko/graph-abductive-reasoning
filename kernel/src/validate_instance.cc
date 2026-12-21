#include "rsi/kernel/harness_api.h"

#include <cmath>
#include <unordered_set>

namespace rsi::kernel {
namespace {

// 单纯形约束的比较容差。α、β 由 loader 从配置读入，二进制浮点相加
// 可能得到 0.9999999999999999，用精确相等会把合法配置判成非法。
constexpr double kSimplexTolerance = 1e-9;

}  // namespace

// 每条检查对应一个静默失败模式，理由逐条写在头文件声明处。
// 顺序刻意从「最可能让整轮实验白跑」到「最局部」：beam 与 n_min 会让
// 所有实例的结果都无意义，而 disjoint 违规只影响 d_ctrl 一项。
bool ValidateInstance(const Instance& instance, const ObjectiveSpec& objective,
                      std::string* error) {
  auto fail = [error](const char* msg) {
    if (error != nullptr) *error = msg;
    return false;
  };

  if (instance.beam_width == 0) {
    return fail("beam_width == 0：M_keep 恒空，coverage 恒 0，"
                "会表现为 Solver 提不出候选");
  }

  if (instance.counterexample_min_samples == 0) {
    return fail("counterexample_min_samples (n_min) == 0：统计拒绝规则 "
                "n_vis >= n_min 在首个样本即触发，所有 statistical 模板会被一次性清空");
  }

  if (instance.budget.min_charge_epsilon <= 0.0) {
    return fail("min_charge_epsilon <= 0：论文终止性证明要求每个动作至少收取 "
                "ε > 0，否则预算不严格递减，Solver 可能无限循环");
  }

  if (!(instance.budget.finalization_reserve_ratio >= 0.0) ||
      !(instance.budget.finalization_reserve_ratio < 1.0)) {
    return fail("finalization_reserve_ratio 不在 [0,1)：B_s 为负或吞掉全部预算，"
                "定稿与合成付不起");
  }

  if (instance.alpha < 0.0 || instance.beta < 0.0) {
    return fail("alpha 或 beta 为负：违反论文 alpha, beta >= 0");
  }

  if (std::fabs(instance.alpha + instance.beta - 1.0) > kSimplexTolerance) {
    return fail("alpha + beta != 1：违反论文 Q_s 的单纯形约束");
  }

  if (instance.quality_threshold_tau_q < 0.0 ||
      instance.quality_threshold_tau_q > 1.0) {
    return fail("quality_threshold_tau_q 不在 [0,1]：Q_s 的已知值域是 [0,1]，"
                "阈值出界会让比较恒真或恒假");
  }

  if (instance.counterexample_rate_tau < 0.0 ||
      instance.counterexample_rate_tau > 1.0) {
    return fail("counterexample_rate_tau 不在 [0,1]：c_vis/n_vis 是比率，"
                "阈值出界会让拒绝规则恒真或恒假");
  }

  // 论文 §6.1：A⁻_vis 与 A⁻_test 必须 fixed 且 disjoint。
  // 交集非空会让 test 控制经 repair 路径泄漏，直接违反 R3。
  if (!instance.controls_visible.empty() && !instance.controls_test.empty()) {
    const std::unordered_set<VertexId> visible(instance.controls_visible.begin(),
                                               instance.controls_visible.end());
    for (const VertexId v : instance.controls_test) {
      if (visible.count(v) != 0) {
        return fail("controls_visible 与 controls_test 有交集：违反论文 "
                    "two fixed, disjoint sets，且会让 test 控制经 repair 路径泄漏");
      }
    }
  }

  // use_quality == true 但无可见负控制时，d_ctrl 恒为 unknown，
  // 由 CombineLinear 的传播规则 Q_s 也恒为 unknown，目标函数的质量分量空转。
  // 论文规定 unknown 不当 0，所以这不是错误而是合法退化，但必须显式声明，
  // 否则「质量不可用」与「质量不重要」在数据上不可区分。
  if (objective.use_quality && instance.controls_visible.empty()) {
    return fail("use_quality 为真但 controls_visible 为空：d_ctrl 恒为 unknown，"
                "Q_s 恒为 unknown。应显式设 use_quality = false 并记录理由");
  }

  return true;
}

}  // namespace rsi::kernel
