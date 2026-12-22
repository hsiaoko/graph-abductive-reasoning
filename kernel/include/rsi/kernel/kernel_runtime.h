// KernelRuntime：SolverApi 的 Kernel 侧实现，把已有部件接成一个可跑的裁判。
//
// 组装关系：
//   Graph            → 图与属性的只读来源，同时充当 SchemaView 的数据源
//   EnumerateRootedMatches → Ground 的枚举核心（与 MatchQuery 共用）
//   CertificateStore → Certify / Assemble / Invalidate / Replay
//   Ledger           → Charge / ChargeFinalization / LedgerView
//   GuidanceChannel  → LLM_reason 的传输层（A′ 方案里由 Python 侧实现）
//
// 本类不含任何策略或启发式。它做的全部事情是「按规则执行并记账」，
// 这是 architecture.md §3 里 Kernel 那一格的定义。
#ifndef RSI_KERNEL_KERNEL_RUNTIME_H_
#define RSI_KERNEL_KERNEL_RUNTIME_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "rsi/kernel/certificate.h"
#include "rsi/kernel/graph.h"
#include "rsi/kernel/ledger.h"
#include "rsi/kernel/match_query_cpu.h"
#include "rsi/kernel/solver_api.h"

namespace rsi::kernel {

class KernelRuntime final : public SolverApi {
 public:
  struct Deps {
    const Graph* graph = nullptr;
    const SymbolTable* symbols = nullptr;
    CertificateStore* certificates = nullptr;
    Ledger* ledger = nullptr;

    // 可见负控制 A⁻_vis。control objection 需要它。
    // 永不传 A⁻_test：那是 R3 的边界，Kernel 自己也不能在搜索期用它。
    std::span<const VertexId> visible_controls;

    // 可为 nullptr，此时全部 guidance 请求走 canonical fallback。
    GuidanceChannel* guidance = nullptr;

    // Σ_tr 是否为空。本版为 true（architecture.md §1），
    // 用于 K2 的 readings_preserved 检查：Σ_tr 为空时任何声称 kTrusted
    // 读法的断言都是把经验规律升级成了演绎蕴含。
    bool trusted_rules_empty = true;

    MatchOptions match_options;
  };

  explicit KernelRuntime(Deps deps);
  ~KernelRuntime() override;

  KernelRuntime(const KernelRuntime&) = delete;
  KernelRuntime& operator=(const KernelRuntime&) = delete;

  // --- SolverApi ---
  const SchemaView& schema() const noexcept override;
  const LedgerView& ledger() const noexcept override;
  const StateView& state() const noexcept override;

  GroundingResult Ground(const Motif& motif) override;
  CheckResult Check(const Objection& objection) override;
  CertifyResult Certify(const CertifyRequest& request) override;
  AssembleResult Assemble(const Chain& chain) override;
  void Invalidate(const std::string& cause) override;
  bool Charge(CostComponent component, double amount) override;
  bool ChargeFinalization(CostComponent component, double amount) override;
  FinalizeResult Finalize(const Solution& solution) override;
  GuidanceResponse RequestGuidance(const GuidanceRequest& request) override;

  // 本轮被 Invalidate 撤销的证书数。写入 provenance，
  // 也是诊断「一次局部反驳的代价被放大到多大」的量。
  std::size_t last_invalidated() const noexcept { return last_invalidated_; }

  // --- 供 harness 读取的运行记录 -----------------------------------------
  //
  // 这些量 Solver 自己也能从各调用的返回值拿到，此处只是让 harness
  // 能填 RunResult（guidance 统计、ground/check 次数）。
  std::size_t ground_calls() const noexcept { return ground_calls_; }
  std::size_t check_calls() const noexcept { return check_calls_; }
  std::size_t guidance_calls() const noexcept { return guidance_calls_; }
  std::size_t guidance_fallbacks() const noexcept { return guidance_fallbacks_; }
  std::size_t guidance_rejected() const noexcept { return guidance_rejected_; }

  // Solver 到底调没调 Finalize、调了几次。
  //
  // 调 0 次是硬故障而不是「答案为空」：K2 从未执行，此时任何 K1 分数
  // 都建立在未经契约检查的产物上。harness 必须能区分这两种情况。
  std::size_t finalize_calls() const noexcept { return finalize_calls_; }
  const FinalizeResult& last_finalize() const noexcept { return last_finalize_; }

  // **被 Finalize 检查过的那份 Solution**，不是 Solver::Run 返回的那份。
  //
  // 为什么必须存这一份：Run 的返回值与 Finalize 的入参是两个独立的通道，
  // Solver 完全可以 Finalize(A) 通过 K2、然后 return B，
  // 于是 harness 在 B 上算 K1，而 K2 检查的是 A。
  // 两者在数据上无法区分，B 还能是任意未经检查的文本。
  // 评分只认 finalized_solution()，这条路径在构造上就封死了。
  // finalized_ 为假时本引用指向一个默认构造的空 Solution，
  // 调用方必须先查 finalize_calls()。
  const Solution& finalized_solution() const noexcept {
    return finalized_solution_;
  }

 private:
  class SchemaImpl;
  class StateImpl;

  Deps deps_;
  std::unique_ptr<SchemaImpl> schema_impl_;
  std::unique_ptr<StateImpl> state_impl_;

  std::size_t ground_calls_ = 0;
  std::size_t check_calls_ = 0;
  std::size_t guidance_calls_ = 0;
  std::size_t guidance_fallbacks_ = 0;
  std::size_t guidance_rejected_ = 0;
  std::size_t next_application_id_ = 0;
  std::size_t last_invalidated_ = 0;
  std::size_t finalize_calls_ = 0;
  FinalizeResult last_finalize_;
  Solution finalized_solution_;
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_KERNEL_RUNTIME_H_
