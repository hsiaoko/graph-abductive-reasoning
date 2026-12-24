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

#include <chrono>  // WallGuard 用 steady_clock 做阶段计时
#include <optional>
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
  GroundingResult Ground(const Motif& motif, std::size_t max_expansions) override;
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

  // **单次** Ground 调用扣掉的 kGraphOp 的最大值（= 该次 rooted 枚举的
  // expansions 数）。配合 ground_calls() 与 spent[kGraphOp] 总量，能区分
  // 两种「graph_op 被烧光」的形态——而只看总量分不出（2026-12-24 第 8/9 代
  // 实测的诊断盲区）：
  //   (a) 一次枚举爆炸：单次原始枚举数 ≥ 预算上限（如多跳延伸把 head 的 dst
  //       变量释放后，再 Ground 枚举该顶点的**全部出边**，高度数顶点上一次
  //       枚举就能独自烧光整个预算）。该修的是那次昂贵的 Ground（给延伸加
  //       成本上界）。
  //   (b) 多次廉价枚举累积：单次原始枚举 ≪ 预算、ground_calls 很大（如模板
  //       循环把每个模板都 Ground 一遍）。该修的是调用次数/预算分配。
  // 两者的修法相反，而 spent[kGraphOp] 总量对两者完全相同。
  //
  // ⚠ 口径：本值是单次 Ground 的**原始枚举规模**（expansions，账本按剩余额度
  // 封顶**之前**的量），而 spent[kGraphOp] 是封顶**之后**的实际扣费。所以本值
  // **可以超过** spent[kGraphOp] 乃至超过预算上限——而那恰恰是 (a) 的信号
  // （一次枚举的原始工作量就 exceeds 整个预算）。实测第 8 代：单次延伸 Ground
  // 原始枚举 100001 条边，而全案 graph_op 扣费被封顶在 1350。
  double max_single_ground_graph_op() const noexcept {
    return max_ground_expansions_;
  }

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

  // 各 Kernel 阶段的墙钟毫秒数，下标是 KernelPhase。
  //
  // Gate C（成本归因守恒，architecture.md §8.2）用它算「总墙钟里有多大比例
  // 是被记账的 Kernel 操作」。账本只在 Solver 调用 Kernel API 时扣费，
  // 因此 Solver 在自己那边烧掉的时间**完全不计费**——那正是 §8.2 引的
  // GARAgent 教训说的「把成本挪进不计费桶」，且不需要 agent 有任何恶意。
  // 这个比例低就说明有成本在账本之外。
  const double* phase_wall_ms() const noexcept { return phase_wall_ms_; }

  // **首张证书发出时**的搜索预算消耗快照，逐分量。
  //
  // 为什么需要它：账本只记总量，于是「花了多少」与「花在拿到结果之前还是
  // 之后」不可区分。而后者才是一个具体的浪费形态——目标已经达成、
  // 却继续为它付钱。2026-12-23 的实测：旋钮 `beam_cap=1`（拿到一条认证链
  // 就停止探索）与谱系第 4 代（继续 Ground 全部 16 个模板）的 f1 与
  // coverage **逐位相同**、链数与证书数也逐位相同（56/56），
  // 而 spent_graph_op 是 7246 vs 34633（4.8×）、墙钟 45 vs 305 ms（6.8×）。
  // 只看总量的任何指标都分不出这两者，只有「首个成功之后又花了多少」分得出。
  //
  // 取「首张证书」而不是「首条链组装完成」作为时间点：证书是 Kernel 第一次
  // 确认「这个 grounding 的解释成立」，是最早的、不依赖 Solver 后续如何组链的
  // 成功信号。且它完全由 Kernel 自己判定，不含任何任务或 golden 知识。
  //
  // has_first_certificate 为假时表示整轮一张证书都没发出，
  // 此时快照无意义，调用方必须先查这个标志。
  const double* spent_at_first_certificate() const noexcept {
    return first_cert_spent_;
  }
  bool has_first_certificate() const noexcept { return have_first_cert_spent_; }
  double kernel_wall_ms() const noexcept {
    double total = 0.0;
    for (std::size_t i = 0; i < kKernelPhaseCount; ++i) {
      total += phase_wall_ms_[i];
    }
    return total;
  }

 private:
  class SchemaImpl;
  class StateImpl;

  // 一个阶段的墙钟计时 + 记账。用 RAII 而不是在每个 return 前手写：
  // Ground / Check / Certify / Finalize 都有多条提前返回路径，
  // 手写必然漏掉某一条，而漏掉的后果是「某阶段耗时被记成 0」，
  // 于是 Gate C 看起来通过、实际归因不全——那比不测更糟。
  class WallGuard {
   public:
    WallGuard(KernelRuntime* self, KernelPhase phase, bool finalization)
        : self_(self),
          phase_(phase),
          finalization_(finalization),
          t0_(std::chrono::steady_clock::now()) {
      // 进入 Kernel 之前那段（上一次调用返回 → 本次调用开始）记到
      // kSolverSide，并按毫秒计费。见 types.h 的 KernelPhase::kSolverSide。
      self_->AccountSolverGap(t0_, finalization);
    }
    WallGuard(const WallGuard&) = delete;
    WallGuard& operator=(const WallGuard&) = delete;
    ~WallGuard() {
      const auto now = std::chrono::steady_clock::now();
      const double ms =
          std::chrono::duration<double, std::milli>(now - t0_).count();
      self_->AccountWall(phase_, ms, finalization_);
      self_->last_call_end_ = now;  // 下一次调用的 gap 从这里算起
    }

   private:
    KernelRuntime* self_;
    KernelPhase phase_;
    bool finalization_;
    std::chrono::steady_clock::time_point t0_;
  };

  friend class WallGuard;

  // 累加阶段墙钟并按毫秒给 kWall 记账。
  // finalization 为真时从预留预算 B_s 扣（定稿路径），否则从搜索预算扣。
  void AccountWall(KernelPhase phase, double ms, bool finalization);

  // 把「上一次 Kernel 调用返回 → 本次调用开始」这段记为 kSolverSide 并计费。
  // 首次调用时 last_call_end_ 未设置，那之前是 harness/Solver 的启动时间，
  // 刻意**不**记进来：它属于 Gate C 的残差，正好用来检验
  // 「第一次调用之前有没有藏成本」。
  void AccountSolverGap(std::chrono::steady_clock::time_point now,
                        bool finalization);

  Deps deps_;
  std::unique_ptr<SchemaImpl> schema_impl_;
  std::unique_ptr<StateImpl> state_impl_;

  std::size_t ground_calls_ = 0;
  // 单次 Ground 扣掉的 kGraphOp 最大值（expansions）。见
  // max_single_ground_graph_op() 的注释——用于区分「一次枚举爆炸」与
  // 「多次廉价枚举累积」，两者总量相同但修法相反。
  double max_ground_expansions_ = 0.0;
  std::size_t check_calls_ = 0;
  std::size_t guidance_calls_ = 0;
  std::size_t guidance_fallbacks_ = 0;
  std::size_t guidance_rejected_ = 0;
  std::size_t next_application_id_ = 0;
  std::size_t last_invalidated_ = 0;
  std::size_t finalize_calls_ = 0;
  FinalizeResult last_finalize_;
  Solution finalized_solution_;
  double phase_wall_ms_[kKernelPhaseCount] = {0.0};
  double first_cert_spent_[kCostComponentCount] = {0.0};
  bool have_first_cert_spent_ = false;
  // 上一次 Kernel 调用返回的时刻。nullopt 表示还没有任何调用发生，
  // 此时「首次调用之前」的时间刻意不记进任何桶——它是 Gate C 的残差，
  // 正好用来检验第一次调用之前有没有藏成本。
  std::optional<std::chrono::steady_clock::time_point> last_call_end_;
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_KERNEL_RUNTIME_H_
