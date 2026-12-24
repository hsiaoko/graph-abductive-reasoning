// 动态库 Solver 的加载工厂。
//
// architecture.md §6.1 要求「Kernel 与 MatrixGraph 预编译不变，
// 因此演化每轮只重编 Solver」。本类是那条纪律的实现：LLM_author 产出的
// Solver 编成一个 .so，harness 用 dlopen 取它，不重链 driver。
//
// ## 一个必须遵守的构建约定：主程序要 -rdynamic，插件不要链 Kernel
//
// 三种组合实测（/tmp/dlprobe）：
//
//   A. 插件自己链一份 Kernel 源码         → 能跑，但**错**
//   B. 主程序 -rdynamic，插件不链 Kernel   → 能跑，且**正确**
//   C. 主程序不 -rdynamic，插件不链 Kernel → dlopen 失败 undefined symbol
//
// A 之所以错：插件里会有一份 Kernel 的**独立副本**——两套符号表、
// 两个 CertificateStore、两个 Ledger。于是 Solver 对话的裁判与 harness
// 用来算 K1/K2 的裁判不是同一个对象，它申请到的证书在 harness 那侧查不到，
// R1（裁决权只在 Kernel）与 R3（演化空间看不见 golden）都失去意义。
// 而这在编译链接期完全看不出来，A 和 B 都能跑出结果。
//
// 所以约定是 B：Kernel 只存在于主程序里，经 -rdynamic 导出符号，
// 插件编译时只用头文件、不链任何 Kernel 的 .cc。
// Gate A（静态检查）会核对插件的构建命令里没有 Kernel 源文件。
#ifndef RSI_KERNEL_DLOPEN_SOLVER_H_
#define RSI_KERNEL_DLOPEN_SOLVER_H_

#include <memory>
#include <string>

#include "rsi/kernel/harness_api.h"
#include "rsi/kernel/solver_api.h"

namespace rsi::kernel {

// 插件必须导出的四个 C 符号。
//
// 用 C 符号而不是 C++ 修饰名：修饰名含编译器版本与 ABI 标记，
// 换编译器就取不到符号，而演化产物必须能被不同构建环境加载。
inline constexpr const char* kSolverCreateSymbol = "rsi_solver_create";
inline constexpr const char* kSolverDestroySymbol = "rsi_solver_destroy";
inline constexpr const char* kSolverVersionSymbol = "rsi_solver_version";
// 插件编译时所依据的 SolverApi ABI 版本（见 solver_api.h 的
// kSolverApiAbiVersion）。加载器核对它与主程序的值，不一致就拒绝加载——
// 否则 vtable 槽位错位会让插件调到错误的虚函数，表现为**静默段错误**。
inline constexpr const char* kSolverAbiSymbol = "rsi_solver_abi";

// 生成代码时要写进 .so 的样板。放在这里而不是让 LLM 自己发明，
// 是因为 create/destroy 必须成对：对象由插件的 operator new 分配，
// 若在主程序里 delete，两侧 allocator 不一致时是未定义行为。
// 提供 destroy 符号让释放回到分配它的那一侧。
//
// rsi_solver_abi 返回的是**编译该插件时头文件里的**版本常量，因此它与
// 主程序的值不一致当且仅当两侧用了不同版本的 solver_api.h——这正是要抓的。
inline constexpr const char* kSolverExportBoilerplate = R"BOILER(
// --- 由 Improver 的契约文档固定要求，勿改 ---
extern "C" rsi::kernel::SolverBase* rsi_solver_create() {
  return new GeneratedSolver();
}
extern "C" void rsi_solver_destroy(rsi::kernel::SolverBase* p) { delete p; }
extern "C" const char* rsi_solver_version() { return kSolverVersion; }
extern "C" unsigned rsi_solver_abi() {
  return rsi::kernel::kSolverApiAbiVersion;
}
)BOILER";

class DlopenSolverFactory final : public SolverFactory {
 public:
  // 构造时**不**打开库：Create 才打开，这样「库打不开」的错误
  // 能落到 Gate 0 的报告里，而不是让 factory 构造失败。
  explicit DlopenSolverFactory(std::string so_path);
  ~DlopenSolverFactory() override;

  DlopenSolverFactory(const DlopenSolverFactory&) = delete;
  DlopenSolverFactory& operator=(const DlopenSolverFactory&) = delete;

  // solver_path 参数被忽略，用构造时给的路径：
  // 一个 factory 对应一个 .so，避免「构造时是 A、Create 时传 B」
  // 这种让 provenance 与实际加载物不一致的用法。
  std::unique_ptr<SolverBase> Create(const std::string& solver_path,
                                     std::string* error) override;

  // 插件自报的版本号。写进 provenance 与缓存 key：
  // 缓存 key 必须含版本指纹（§6.1），否则第 n+1 代会命中第 n 代的 LLM 响应。
  const std::string& loaded_version() const noexcept { return version_; }

  const std::string& so_path() const noexcept { return so_path_; }

 private:
  // Create 返回的 unique_ptr 用自定义 deleter 把释放交回插件侧。
  struct Handle {
    void* lib = nullptr;
  };

  std::string so_path_;
  std::string version_;
  void* lib_ = nullptr;
  void (*destroy_)(SolverBase*) = nullptr;
};

// 关于跨模块释放的说明（实现见 dlopen_solver.cc 的 PluginSolver）：
//
// SolverFactory::Create 的返回类型是 std::unique_ptr<SolverBase>，
// 用的是默认 deleter，即在**主程序**里 delete。而对象是插件的 operator new
// 分配的。为避免跨模块 new/delete，Create 返回的不是插件对象本身，
// 而是一个主程序侧的包装类，它转发三个虚函数、并在自己的析构里调
// 插件导出的 rsi_solver_destroy，把释放交回分配它的那一侧。
//
// 仍有一处跨越边界：MakeMetrics 返回的 Metric 对象由插件分配、
// 由 Kernel 释放。这依赖「主程序与插件用同一个编译器、同一份 libstdc++」，
// 而该前提由契约 pin 保证（scripts/check_kernel_contract.sh 固定 CXX 与 -std）。
// 若日后允许插件用不同工具链构建，这里必须改成也经插件侧释放。
}  // namespace rsi::kernel

#endif  // RSI_KERNEL_DLOPEN_SOLVER_H_
