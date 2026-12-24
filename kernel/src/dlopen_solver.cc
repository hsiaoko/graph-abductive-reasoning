#include "rsi/kernel/dlopen_solver.h"

#include <dlfcn.h>

#include <utility>
#include <vector>

namespace rsi::kernel {
namespace {

// 主程序侧的包装类。见 dlopen_solver.h 里「关于跨模块释放的说明」。
//
// 转发而不复制：Run 的返回值与 identity 都按值传出，
// 因此包装类不持有任何推理状态，状态全在插件对象里。
class PluginSolver final : public SolverBase {
 public:
  PluginSolver(SolverBase* inner, void (*destroy)(SolverBase*))
      : inner_(inner), destroy_(destroy) {}
  ~PluginSolver() override {
    if (inner_ != nullptr && destroy_ != nullptr) destroy_(inner_);
  }
  PluginSolver(const PluginSolver&) = delete;
  PluginSolver& operator=(const PluginSolver&) = delete;

  Identity identity() const noexcept override { return inner_->identity(); }
  std::vector<std::unique_ptr<Metric>> MakeMetrics() override {
    return inner_->MakeMetrics();
  }
  Solution Run(SolverApi& api, const Observation& observation) override {
    return inner_->Run(api, observation);
  }

 private:
  SolverBase* inner_;
  void (*destroy_)(SolverBase*);
};

using CreateFn = SolverBase* (*)();
using DestroyFn = void (*)(SolverBase*);
using VersionFn = const char* (*)();
using AbiFn = unsigned (*)();

}  // namespace

DlopenSolverFactory::DlopenSolverFactory(std::string so_path)
    : so_path_(std::move(so_path)) {}

DlopenSolverFactory::~DlopenSolverFactory() {
  // 先让所有 Create 出去的包装类析构（它们会调 destroy_），再关库。
  // 顺序反了就是「库已卸载、还要调它的 destroy」，那是段错误。
  // 实际上 unique_ptr 的生命周期由调用方管，本析构只负责关库；
  // destroy_ 指针在关库后失效，因此这里清空它以防误用。
  destroy_ = nullptr;
  if (lib_ != nullptr) {
    dlclose(lib_);
    lib_ = nullptr;
  }
}

std::unique_ptr<SolverBase> DlopenSolverFactory::Create(
    const std::string& solver_path, std::string* error) {
  (void)solver_path;  // 一个 factory 对应一个 .so，见头文件注释
  auto fail = [error](const std::string& msg) {
    if (error != nullptr) *error = msg;
    return std::unique_ptr<SolverBase>{};
  };

  if (lib_ == nullptr) {
    // RTLD_NOW：加载时就解析全部符号，而不是等到首次调用。
    // 用 RTLD_LAZY 的话「插件引用了不存在的 Kernel 符号」会推迟到
    // 运行中途才炸，那时已经跑了一半案例，错误看起来像推理失败。
    //
    // RTLD_LOCAL：插件的符号不进全局命名空间。否则两个候选 .so 同时加载时
    // 会互相覆盖符号，而演化循环里 archive 可能同时持有多个个体。
    lib_ = dlopen(so_path_.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (lib_ == nullptr) {
      return fail("dlopen 失败：" + std::string(dlerror() ? dlerror() : "?") +
                  "（若报 undefined symbol，多半是主程序没加 -rdynamic，"
                  "或插件自己链了一份 Kernel——见 dlopen_solver.h 的情形 A/B/C）");
    }
    dlerror();  // 清掉残留错误，否则下面的 dlerror() 会读到旧值
  }

  // --- ABI 核对：必须在**任何虚函数调用之前** ----------------------------
  //
  // 插件经 vtable 调 SolverApi 的虚函数，槽位偏移在插件编译期定死。两侧用了
  // 不同版本的 solver_api.h 时，插件会调到**错误的函数**（例如把
  // CertifyRequest 当成 (Motif, size_t) 传给 Ground 的重载），后果是静默
  // SIGSEGV、没有任何诊断——看起来像 Solver 推理崩了，实际是构建产物不匹配。
  // 2026-12-24 真踩过一次，还因此误诊成「certificate.cc 的 -O2 UB」，
  // 花了很久才用「换提交重建驱动」的对照实验定位到真正原因。
  //
  // 缺符号也判失败而不是放行：放行等于回到「静默段错误」，而 .so 从不入库
  // （只入库 solver.cc），重建插件的成本是一次编译，远低于排查一次段错误。
  const auto abi_fn = reinterpret_cast<AbiFn>(dlsym(lib_, kSolverAbiSymbol));
  if (abi_fn == nullptr) {
    return fail(std::string("插件未导出 ") + kSolverAbiSymbol +
                "，无法核对 SolverApi 的 ABI 版本。新产出的 Solver 由契约样板"
                "（dlopen_solver.h 的 kSolverExportBoilerplate）自动带上它；"
                "本插件的源码里没有，说明它构建于 ABI 守卫之前。要重跑历史代，"
                "请在构建时把该导出追加到源码**副本**再编译——不要改入库的 "
                "solver.cc，那会让 content_hash 与 manifest 对不上、破坏溯源。"
                "（放行不核对的代价是 vtable 槽位错位时的静默段错误。）");
  }
  const unsigned plugin_abi = abi_fn();
  if (plugin_abi != kSolverApiAbiVersion) {
    return fail("SolverApi ABI 版本不匹配：插件编译时是 " +
                std::to_string(plugin_abi) + "、主程序是 " +
                std::to_string(kSolverApiAbiVersion) +
                "——两侧用了不同版本的 solver_api.h，vtable 槽位已错位，"
                "继续加载会调到错误的虚函数并静默段错误。请重建" +
                (plugin_abi < kSolverApiAbiVersion ? "插件" : "主程序（驱动）") +
                "（哪一侧的版本号旧就重建哪一侧）。");
  }

  const auto create =
      reinterpret_cast<CreateFn>(dlsym(lib_, kSolverCreateSymbol));
  if (create == nullptr) {
    return fail(std::string("插件未导出 ") + kSolverCreateSymbol +
                "：" + (dlerror() ? dlerror() : "?"));
  }
  destroy_ = reinterpret_cast<DestroyFn>(dlsym(lib_, kSolverDestroySymbol));
  if (destroy_ == nullptr) {
    return fail(std::string("插件未导出 ") + kSolverDestroySymbol +
                "（缺它就得在主程序里 delete 插件分配的对象）");
  }
  const auto version_fn =
      reinterpret_cast<VersionFn>(dlsym(lib_, kSolverVersionSymbol));
  if (version_fn == nullptr) {
    return fail(std::string("插件未导出 ") + kSolverVersionSymbol +
                "（版本号要进 provenance 与缓存 key，不能省）");
  }

  SolverBase* inner = create();
  if (inner == nullptr) return fail("rsi_solver_create() 返回 nullptr");
  version_ = version_fn() != nullptr ? version_fn() : "";

  // 每次 Create 都返回一个新的包装类，但共享同一个已加载的库句柄。
  // 因此 destroy_ 必须在 factory 析构前一直有效——见析构函数的注释。
  return std::unique_ptr<SolverBase>(new PluginSolver(inner, destroy_));
}

}  // namespace rsi::kernel
