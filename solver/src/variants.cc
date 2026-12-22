#include "rsi/solver/variants.h"

#include <utility>

#include "rsi/solver/v0.h"

namespace rsi::solver {
namespace {

using Factory = std::unique_ptr<kernel::SolverBase> (*)();

template <typename T>
std::unique_ptr<kernel::SolverBase> Make() {
  return std::make_unique<T>();
}

// name → 工厂。注册顺序即 VariantNames() 的顺序。
//
// "v0" 与 "all" 的 Policy 完全相同，但**只有 "all" 进 G1 的变体集**。
// 把两个行为一致的变体同时放进 V_b 的计算会凭空压低变体间方差
// （它们对均值的贡献相同、对离差的贡献为 0），
// 而 V_b/V_w 是 G1 的唯一判据——分母不动、分子被稀释，门槛就变严了，
// 且严得毫无道理。"v0" 保留在 CreateVariant 里只为 driver 的向后兼容
// 与「v0 是诊断夹具」这个角色，见 v0.h。
const std::vector<std::pair<const char*, Factory>>& Table() {
  static const std::vector<std::pair<const char*, Factory>> table = {
      {"all", &Make<VariantAll>},
      {"beam4", &Make<VariantBeam4>},
      {"beam1", &Make<VariantBeam1>},
      {"dedup", &Make<VariantDedup>},
      {"first_template", &Make<VariantFirstTemplate>},
      {"first3_templates", &Make<VariantFirst3Templates>},
      {"no_guidance", &Make<VariantNoGuidance>},
      {"v0", &Make<SolverV0>},
  };
  return table;
}

// G1 的变体集：Table 去掉 "v0"。
constexpr const char* kG1Variants[] = {"all",
                                       "beam4",
                                       "beam1",
                                       "dedup",
                                       "first_template",
                                       "first3_templates",
                                       "no_guidance"};

}  // namespace

std::unique_ptr<kernel::SolverBase> CreateVariant(const std::string& name) {
  for (const auto& [n, factory] : Table()) {
    if (name == n) return factory();
  }
  return nullptr;
}

std::vector<std::string> VariantNames() {
  std::vector<std::string> out;
  out.reserve(sizeof(kG1Variants) / sizeof(kG1Variants[0]));
  for (const char* n : kG1Variants) out.emplace_back(n);
  return out;
}

}  // namespace rsi::solver
