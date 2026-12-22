// PolicySolver：v0 的推理骨架 + 一组策略旋钮。
//
// 为什么要抽出来而不是让每个 G1 变体各写一份：
// **变体之间的差异必须全部来自策略，不能来自实现漂移。** 若 v0 与其余变体
// 是两份独立代码，那么它们分数的差里就混进了「哪一份先修了某个 bug」，
// 而 G1 要回答的恰恰是「策略差异有没有传导到分数」——归因被污染后，
// V_b 无论大小都说明不了问题（architecture.md §14.1 病因 (b) 的判定
// 依赖「比对各变体的实际动作序列」，两份实现连动作序列的定义都不一致）。
//
// 因此 SolverV0 也改为本类的一个特例（默认 Policy），
// 它原有的 32 条断言就是「骨架抽取没改变行为」的验证。
#ifndef RSI_SOLVER_POLICY_SOLVER_H_
#define RSI_SOLVER_POLICY_SOLVER_H_

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "rsi/kernel/solver_api.h"

namespace rsi::solver {

// 一个变体 = 一份 Policy。所有旋钮都对应 architecture.md §14.1 列出的
// 可演化面；当前只有两个轴可动，理由写在 variants.h 的注册表注释里。
struct Policy {
  // 是否使用 guidance 提议通道。
  //
  // false 时完全不发 RequestGuidance，模板集为空，于是恒产出空答案。
  // 这是 G3 的负对照（§14.1：「一个已知无效的 Solver（例如禁用全部提议
  // 通道）走完整选择流程，必须被判为不改进」）。它同时也是 G1 的一个变体：
  // 一个恒 0 的变体与其他变体之间的差，是 V_b 的下界来源。
  bool use_guidance = true;

  // 只用 guidance 返回的**前 N 条**模板。0 = 全部。
  //
  // 对应「提议通道的优先级」轴。该轴原本指 local mining 与 metadata-guided
  // LLM 之间的取舍，但本版只有一条通道（Σ_tr = ∅ 使 trusted 实例化恒空，
  // local mining 需要跨案 anchor group，见 v0.cc 的注释），
  // 因此可动的部分是「一条通道内部选哪些模板、按什么顺序」。
  std::size_t max_templates = 0;

  // 每个 anchor 最多保留多少条链。0 = 不限。
  // 对应「beam 宽度与质量阈值的取值」轴。
  std::size_t beam_cap = 0;

  // 按 head 三元组去重：同一个结论只留最先出现的那条链。
  //
  // 攻的是 v0 的过生成——基线实测 path_precision 仅 0.1099，
  // 即派生三元组里 89% 不在 golden 里，单案最多 62 条链。
  // 去重不改变 entity_coverage 的上界（顶点集只可能缩小），
  // 但会显著抬 precision，因此它是一个真实的策略权衡而不是纯粹的改进。
  bool dedup_by_head = false;
};

class PolicySolver : public rsi::kernel::SolverBase {
 public:
  // name 进 identity().solver_version，也进 provenance 与缓存 key。
  // 缓存 key 必须含版本指纹（architecture.md §6.1），否则第 n+1 代会命中
  // 第 n 代的 LLM 响应，测出的 fitness 是假的。
  PolicySolver(std::string name, Policy policy);

  Identity identity() const noexcept override;
  std::vector<std::unique_ptr<rsi::kernel::Metric>> MakeMetrics() override;
  rsi::kernel::Solution Run(rsi::kernel::SolverApi& api,
                            const rsi::kernel::Observation& observation) override;

  struct Trace {
    std::size_t templates_proposed = 0;
    // 经 max_templates 截断后**实际使用**的模板数。
    // 与 templates_proposed 的差就是被策略丢掉的提议数。
    std::size_t templates_used = 0;
    std::size_t ground_calls = 0;
    // head 的绑定成功从 Observation::facts 里读出来的次数。
    //
    // 与 ground_calls 的差值就是「退回把 root_var 绑到 anchor」的次数。
    // 这个计数必须能看见：绑错位置会让 Ground 产出 0 个应用，
    // 而 0 个应用与「图里确实没有匹配」在其余计数上完全一样，
    // 且空 Solution 平凡通过 K2，整条链路看起来是通的。
    std::size_t head_bound_from_facts = 0;
    std::size_t applications_grounded = 0;
    std::size_t applications_locally_checked = 0;
    std::size_t certify_calls = 0;
    std::size_t certificates_issued = 0;
    std::size_t chains_assembled = 0;
    // 被两个策略旋钮丢掉的链数。分开计，否则「分数变了」无法归因到
    // 是 beam 截断还是去重——而 G1 的病因 (b) 判定正需要这个归因。
    std::size_t chains_dropped_by_dedup = 0;
    std::size_t chains_dropped_by_beam = 0;
    std::size_t guidance_calls = 0;
    std::size_t guidance_fallbacks = 0;
    bool finalized_ok = false;
    std::vector<std::string> finalize_violations;
  };
  const Trace& trace() const noexcept { return trace_; }
  const Policy& policy() const noexcept { return policy_; }
  const std::string& name() const noexcept { return name_; }

 private:
  std::string name_;
  Policy policy_;
  Trace trace_;
};

}  // namespace rsi::solver

#endif  // RSI_SOLVER_POLICY_SOLVER_H_
