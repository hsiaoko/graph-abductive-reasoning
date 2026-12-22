// harness_api.h 里那三个纯虚接口的具体实现，外加从 IR 到 Instance 的桥。
//
// 为什么分成 harness_api.h 与 harness.h 两个头：
//   harness_api.h 是 **frozen 契约**——Instance / ObjectiveSpec / RunResult /
//   K1Components / Harness / SolverFactory 的形状。它进 R3 的 include 边界检查，
//   改动等同一次 Kernel 版本升级。
//   harness.h 是**实现选型**：用哪个 loader、预算取多少、图怎么共享。
//   这些会随数据集与实验变，不该每次都动契约。
//
// ⚠ 本头传递包含 harness_api.h，因此同样**不得**被 solver/ 下的代码 include。
#ifndef RSI_KERNEL_HARNESS_H_
#define RSI_KERNEL_HARNESS_H_

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "rsi/kernel/case_ir.h"
#include "rsi/kernel/graph_ir.h"
#include "rsi/kernel/harness_api.h"
#include "rsi/kernel/types.h"

namespace rsi::kernel {

// ---------------------------------------------------------------------------
// 预算与目标函数的默认声明
// ---------------------------------------------------------------------------

// 每案的预算向量。ε 与 B_s 比例取自 params（frozen），
// 各分量的**额度**是实验参数：scale 线性放大全部额度，用于做预算敏感性分析。
//
// 为什么额度要给得宽松：预算在这里的作用是**保证终止**（论文 §4 的 ε > 0
// 使预算严格递减），不是充当主要难度旋钮。额度卡在刚好跑完的位置会让
// 「Solver 变强了」与「预算刚好够」在数据上不可区分——前者 fitness 上升，
// 后者 fitness 不变但 completed 变假。先用宽额度测出能力上限，
// 再单独做预算扫描，两件事分开测。
Budget DefaultBudget(double scale = 1.0) noexcept;

// FinReflectKG 用的目标函数声明。
//
// use_quality = false，理由必须写在这里而不是让实现悄悄 fallback：
// 数据集不提供 validated controls，A⁻_vis 为空 → d_ctrl 恒 unknown →
// Q_s 恒 unknown，质量分量空转。ValidateInstance 会拒绝
// 「use_quality 为真但 controls_visible 为空」的组合，因此这不是可选项。
// 参见 architecture.md §15.2 ②。
ObjectiveSpec DefaultObjective() noexcept;

// ---------------------------------------------------------------------------
// InstanceLoader：从已加载的 IR 构造 Instance
// ---------------------------------------------------------------------------

// 读 case IR + 共享一份已加载的图 IR，逐案产出 Instance。
//
// 图为什么在构造时加载一次而不是 Load 时按 root 现读：FinReflectKG 子图
// 1,203,181 条边、2.47M 顶点，555 案各读一遍是几百倍的无谓开销，
// 而所有案共用同一张 G≤t₀。
//
// root 的处理：本类的 root 在构造时就定死了（case IR 的路径），
// Load / ListCases 传入的 root 必须与之一致，否则报错而不是忽略。
// 忽略会让「用 A 图的顶点 id 去解释 B 案的 golden」这类错配静默通过，
// 产生无法归因的假 fitness——harness_api.h 对 LoaderRegistry::Find
// 也写了同一条纪律（不做猜测式 fallback）。
class IrInstanceLoader final : public InstanceLoader {
 public:
  // graph_ir 与 cases 的生命周期要求不同：
  //   graph_ir 由调用方持有，必须活过本对象（555 案共享一张图，
  //            移进来会让「再建一个 loader 读同一张图」变成一次深拷贝）。
  //   cases 移进来，因为 case IR 只有本 loader 用，且逐案索引需要它。
  IrInstanceLoader(std::string format_name, std::string case_root,
                   const GraphIr* graph_ir, std::vector<CaseIr> cases);

  std::string format_name() const noexcept override { return format_name_; }

  bool Load(const std::string& root, const std::string& case_id,
            Instance* out, std::string* error) const override;

  std::vector<std::string> ListCases(const std::string& root,
                                     std::string* error) const override;

  std::vector<Stratum> StrataOf(const std::string& case_id) const override;

  // 被排除的案例数与原因分布。排除的案仍留在 IR 里（见 CaseIr::excluded_reason），
  // 因为「排除了哪些案」直接影响所有分数的口径。
  std::size_t excluded_count() const noexcept { return excluded_count_; }

  // golden 路径解析成功（能给出 GP_ENT 的 vertex）的案例数。
  // 555 案里只有 300 案解析成功，这个比例必须随结果一起报告：
  // 只在 300 案上算的 mean 与在 555 案上算的 mean 不可比。
  std::size_t resolved_count() const noexcept { return resolved_count_; }

  const std::string& case_root() const noexcept { return case_root_; }

 private:
  std::string format_name_;
  std::string case_root_;
  const GraphIr* graph_ir_;
  std::vector<CaseIr> cases_;
  std::unordered_map<std::string, std::size_t> index_;
  std::size_t excluded_count_ = 0;
  std::size_t resolved_count_ = 0;
};

// ---------------------------------------------------------------------------
// Harness
// ---------------------------------------------------------------------------

// 默认 harness：装载实例 → 建 Kernel 部件 → 跑 Solver → 算 K1/K2。
//
// 它不持有图。图由调用方加载并借给 loader，harness 每次 RunOnce 从
// Instance::graph_path 拿不到图对象（Instance 只存路径），因此图必须
// 经 Deps 显式传入。见 GraphProvider。
class DefaultHarness final : public Harness {
 public:
  // 图的提供者。harness 不拥有图，也不负责加载它。
  //
  // 为什么要这个间接层而不是让 harness 直接持一个 const Graph*：
  // 合成图 loader（SyntheticGMarkLoader）每案一张图，FinReflectKG 全部案
  // 共享一张。把「哪张图」的决定权留给调用方，两种情况用同一个 harness。
  struct GraphProvider {
    virtual ~GraphProvider() = default;
    // 返回该案要用的图与其符号表。返回 nullptr 表示该案无法运行。
    virtual const GraphIr* GraphFor(const Instance& instance) const = 0;
  };

  // 固定返回同一张图。FinReflectKG 用这个。
  class SharedGraph final : public GraphProvider {
   public:
    explicit SharedGraph(const GraphIr* ir) : ir_(ir) {}
    const GraphIr* GraphFor(const Instance& instance) const override {
      (void)instance;
      return ir_;
    }

   private:
    const GraphIr* ir_;
  };

  // guidance 可为 nullptr，此时全部 LLM_reason 请求走 canonical fallback
  // （KernelRuntime 的既有行为）。harness 不拥有它：通道由 driver 构造
  // （FileGuidanceChannel 读缓存文件，或 Python 侧的真 LLM 客户端），
  // 因为「用哪条通道、缓不缓存」是实验配置，不是 Kernel 的一部分。
  DefaultHarness(const GraphProvider* graphs, GuidanceChannel* guidance)
      : graphs_(graphs), guidance_(guidance) {}

  // 跑一案。三条必须知道的语义：
  //
  // 1. **评分对象是 Finalize 检查过的那份 Solution，不是 Run 的返回值。**
  //    两者是独立通道：Solver 可以 Finalize(A) 过 K2 然后 return B，
  //    若 harness 在 B 上算 K1，就等于给一份从未过契约检查的产物打分。
  //    RunResult::solution 因此取自 KernelRuntime::finalized_solution()。
  //    两者不一致时写进 failure_reason 并判契约不成立。
  //
  // 2. Solver 没调 Finalize 是硬故障，不是「答案为空」。
  //    此时 K2 从未执行，contract_satisfied 置假并说明原因。
  //
  // 3. 图不可用（GraphProvider 返回 nullptr）时返回 completed = false
  //    的 RunResult，不抛异常：555 案里跳过一案比整批失败有用，
  //    但必须在 failure_reason 里留痕，否则「跑了 554 案」会静默变成
  //    「跑了 555 案」。
  RunResult RunOnce(const Instance& instance, const ObjectiveSpec& obj,
                    SolverFactory& factory, const std::string& solver_path,
                    bool cold) override;

  // 按 ObjectiveSpec 合成字典序键。
  //
  // 返回 nullopt 的两种情况：K2 未通过（门槛不过则 K1 无意义，
  // architecture.md §5：防「不推理直接猜答案」），以及 has_golden 为假
  // （被排除的案）。两者都必须显式返回 nullopt 而不是 0 分。
  std::optional<FitnessKey> ComposeFitness(const RunResult& r,
                                           const ObjectiveSpec& obj) const override;

  // cold 参数当前只记录不使用：LLM 响应缓存还没接进来。
  // 保留形参是因为它是 harness_api.h 的契约的一部分，
  // 而**接缓存时必须用它**——演化期 fitness 走热路径会让「记住答案」
  // 变成一种伪改进（architecture.md §6.1）。
  bool last_run_was_cold() const noexcept { return last_cold_; }

 private:
  const GraphProvider* graphs_;
  GuidanceChannel* guidance_;
  bool last_cold_ = false;
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_HARNESS_H_
