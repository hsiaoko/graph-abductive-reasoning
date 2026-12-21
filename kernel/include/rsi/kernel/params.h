// 本版的 frozen 实例参数默认值。
//
// 论文要求这些量「fixed before search」：α、β（§6.1 的 Q_s 权重）、τ_Q 与 b_m
// （§6.3 的质量阈值与 beam 宽度）、n_min 与 τ_ce（§6.2 的统计模板拒绝规则）、
// ε 与 B_s 比例（§4 的账本下界与定稿预留）。论文草稿里它们全是 XX 占位符，
// 所以此处给出暂定值与推导理由。
//
// 地位说明：这些**不是** Kernel 的不变量，而是实例参数。按 architecture.md §3
// 它们属 Instance 声明，Improver 不可生成；按 R3 演化可以改内部阈值，但改的
// 是 Solver 侧的运行期取值，且必须在 search 前声明、经 Kernel 校验。
// 修改本文件的默认值等同一次 Kernel 版本升级，须走 §11.1 的人工审计路径。
//
// 容量上限（kMaxMetrics 等）不在这里，在 metric.h，因为它们在那儿被执行。
// 一处决定一个来源，不重复。
#ifndef RSI_KERNEL_PARAMS_H_
#define RSI_KERNEL_PARAMS_H_

#include <cstddef>

namespace rsi::kernel::params {

// --- Q_s = α·a_obs + β·d_ctrl 的权重 --------------------------------------
//
// 论文只约束 α, β ≥ 0 且 α + β = 1，未给值。等权是无先验时的中性选择：
// 没有任何证据支持偏向观察对齐或负控制分离中的任一方。
//
// Σ_tr = ∅ 且数据集无 validated controls 时 d_ctrl 恒为 unknown，
// 此时应把 Instance::use_quality 设为 false（ValidateInstance 会强制这条），
// 而不是把 β 调成 0 —— 后者会让「质量不可用」与「质量不重要」在数据上不可区分。
inline constexpr double kAlpha = 0.5;
inline constexpr double kBeta = 0.5;

// --- τ_Q：进入 M_keep 的最低质量 ------------------------------------------
//
// 取 0.2，依据是论文 §6.1 自己给的算例：
//   "one topology match that satisfies X scores 0.25"
// 即「只有一个匹配、且该匹配满足 X」这种最弱支持度的 motif 得 0.25。
// τ_Q 设在它下方一点，就能让最小支持的 motif 进入 beam，同时挡住
// a_obs == 0（无 rooted 拓扑匹配）的候选。
//
// 这个值是从论文算例推出来的，不是随手取的；若日后改动 a_obs 的
// 平方支持项 t_Q²，τ_Q 必须重新推导。
inline constexpr double kQualityThresholdTauQ = 0.2;

// --- b_m：每个 rooted goal 保留的 motif 数上限 -----------------------------
//
// 取 4。下界必须 ≥ 2：论文把 certified rival 当一等公民
// （"A certified rival exposes underdetermination rather than error"），
// beam 宽度为 1 时系统在结构上就不可能同时保留两条解释同一目标的链，
// 那会让 rival objection 永远无法被满足。
// 上界受预算约束，4 在合成图上足够探索分支而不显著抬升成本。
//
// 注意 ValidateInstance 拒绝 b_m == 0：那会让 M_keep 恒空、coverage 恒 0，
// 表现为「Solver 提不出候选」，是一类静默失败。
inline constexpr std::size_t kBeamWidth = 4;

// --- 统计模板拒绝规则：n_vis ≥ n_min 且 c_vis/n_vis > τ_ce -----------------
//
// Σ_tr = ∅ 之后这是**唯一**的模板淘汰路径（proposed deductive 模板一个反例即拒，
// 而 commonsense 来源的模板几乎必然有反例），因此这两个参数从边缘变为主导
// （architecture.md §5.1）。
//
// n_min = 20：低于约 20 个已检验前提匹配时，比率 c_vis/n_vis 的噪声太大，
// 单个反例就能把比率推到 5% 以上，不足以支撑「拒绝整个模板并移除其全部 motif」
// 这种高影响裁决。论文也要求这是 statistical rejection 而非 logical refutation，
// 因此样本量门槛是语义要求，不只是工程保守。
//
// τ_ce = 0.1：反例率超过 10% 才拒绝。取 0.1 是为了容忍真实数据里的
// 标注噪声与边界情形，同时仍能挡住「几乎到处都触发」的过泛模板。
//
// 两者都必须做敏感性分析（论文 Exp-6 已列），暂定值不作为结论。
inline constexpr std::size_t kCounterexampleMinSamples = 20;
inline constexpr double kCounterexampleRateTau = 0.1;

// --- K2 文本覆盖率阈值 ----------------------------------------------------
//
// Answer::text 的非空白字符中，被已注册 Claim 的 [text_begin, text_end)
// **区间并集**覆盖的比例下限。用并集而不是各区间长度之和，因为 claim 区间
// 允许重叠，求和会超过 1 从而让覆盖率检查失效。
//
// 取 1.0，即 text 必须恰好是各 claim_text 的拼接（可含空白）。
// 理由：任何小于 1 的阈值都留下一段无证书支撑的自由文本，而那一段正好是
// 「注册少量 claim 拿满 K2、再在空白处塞一句 causation 断言」的落点。
// 0.9 的容差在 75 token 的答案上约等于 7 个 token，足够塞进一句实质断言。
//
// 代价：Synthesis 必须逐条 claim 生成并记录偏移，连接词要放进某条 claim 的
// claim_text 里，不能游离在外。这与论文「These conditions constrain
// natural-language generation by the same output contract」一致。
//
// 已知风险：若实践中 LLM 频繁产出游离的连接词导致 K2 大面积失败，
// 会浪费演化预算。届时下调此值属 params 变更（等同一次 Kernel 版本升级），
// 且必须同时引入「未覆盖片段不得含数字或实体名」这类结构约束来补偿。
// 目前没有 Solver，没有数据，所以先取安全值。
inline constexpr double kMinClaimTextCoverage = 1.0;

// --- 账本：ε 与 B_s 比例 ---------------------------------------------------
//
// ε = 1.0：论文 §4 要求 ledger 对每个动作至少收取 ε > 0，从而预算严格递减、
// 保证终止。取 1.0 是为了让「动作数」与「图操作分量」在数值上直接可比，
// 便于 Gate C 的归因守恒检查。ε 必须 > 0，否则终止性证明的前提不成立。
inline constexpr double kMinChargeEpsilon = 1.0;

// B_s 比例 = 0.1：预留 10% 给定稿与合成。论文 §4 要求 reserve 保证搜索预算
// 耗尽后仍付得起 finalization 与 synthesis。10% 的依据是定稿路径的动作数
// 远小于搜索路径（一次答案生成 + 一轮证书组装 + K2 检查），
// 但需要覆盖 Synthesis 的一次 LLM_reason 调用，该调用是定稿路径里最贵的。
inline constexpr double kFinalizationReserveRatio = 0.1;

}  // namespace rsi::kernel::params

#endif  // RSI_KERNEL_PARAMS_H_
