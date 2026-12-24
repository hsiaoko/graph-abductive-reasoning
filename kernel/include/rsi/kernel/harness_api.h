// 评测侧接口：实例装载、K1/K2、目标函数应用。
//
// ⚠ 本头文件**不得**被 solver/ 下的任何代码 include。
// 它持有 golden label 的访问权，是 R3（演化空间不得看见 golden）的边界。
// Gate A 的静态校验会检查这条 include 边界；A′ 方案里 Python 侧的 eval/
// 经 pybind11 或 CLI 调用本接口，Solver 只拿到 solver_api.h。
//
// 分工原则（architecture.md §3）：
//   Kernel 计算，harness 决定跑什么，Instance 声明决定「什么算好」。
//   目标函数写在 Instance 里而不是代码里，因为它属 frozen 实例参数（R3），
//   必须在 search 前声明，且 Improver 不可生成 Instance 声明。
#ifndef RSI_KERNEL_HARNESS_API_H_
#define RSI_KERNEL_HARNESS_API_H_

#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "rsi/kernel/language.h"
#include "rsi/kernel/solver_api.h"
#include "rsi/kernel/types.h"

namespace rsi::kernel {

// ---------------------------------------------------------------------------
// Instance 声明
// ---------------------------------------------------------------------------

// golden 答案的一个实体，按路径位置标识。
//
// 槽数是**变长**的。实测 FinReflectKG-MultiHopQA 555 案：
//   2-hop（290 案）entities = {start, intermediate, end}              → 3 槽
//   3-hop（265 案）entities = {start, node_2, node_3, end}            → 4 槽
// 槽数分布 {3: 290, 4: 265}。
//
// 所以 position 是路径序号而不是固定枚举，entity_coverage 的分母必须是
// 该案的 entities.size()。用固定分母（例如 3）会在 4 槽案上系统性扣分，
// 用固定枚举（kStart/kIntermediate/kEnd）则根本装不下 node_2/node_3。
//
// 另一个坑：数据集的字段命名在两档之间不一致（2-hop 用 `intermediate`，
// 3-hop 用 `node_2`/`node_3`）。loader 必须把它归一化成有序列表，
// 不能按固定字段名读，否则 3-hop 案的中间实体会全部丢失。
struct GoldenEntity {
  std::size_t position = 0;  // 0 = start，entities.size()-1 = end

  // 图里的真实实体名。K1 的比对用 vertex，这个名字供报告与人工核对。
  std::string graph_name;

  // QA 数据集的展示名，**仅供报告，不可用于匹配**。
  //
  // 两者必须分开存：展示名可能是 '$1.25 Billion Revenue'、'0.4%' 这类
  // 图里根本不存在的量（实测 116/401 个 end 展示名在图里连子串都没有）。
  // 拿展示名去图里匹配正是 loader 最初只有 61.4% 命中率的原因，
  // 而且子串匹配会把 'Accrued Balance' 绑到 'non-accrued balance'。
  std::string display_name;

  VertexId vertex = kInvalidVertex;  // loader 映射后的稠密 id
  std::string entity_type;           // 顶点类型名，供诊断
};

// golden 参考路径。来自数据集标注（FinReflectKG 的 path_data），
// 或合成图的 planted reference chain。
//
// 论文对该 workload 的用法：「The reference path supplies a retrieval reference.
// An independent graph checker also accepts valid, target-linked alternatives.」
// 即参考路径是**参照**而非唯一正确答案——这直接决定了 K1 的形态。
struct GoldenPath {
  std::vector<VertexId> nodes;
  std::vector<SymbolId> relations;
  // 标注的答案实体，按槽位。可与 nodes 部分重叠但不必然相同：
  // nodes 是图里的路径顶点，entities 是答案要命中的对象。
  std::vector<GoldenEntity> entities;
  // provenance：source_file / page_id / chunk_id。
  // 论文要求对 agent 隐藏 path 与 source chunks。
  std::vector<std::string> provenance;
};

// 一个评测实例。对应论文 §2 的 I = (G≤t₀, Γ₀, Σ_tr, q, B)，
// 外加数据集相关的 validators、ML 注册、grounding 与 golden。
//
// ⚠ 本结构整体属 Instance 声明，Improver 不可生成（architecture.md §3）。
// 理由：Σ_tr 决定什么规则可信、validators 决定什么算 validated false
// （进而决定 A⁻ 与 d_ctrl），两者直接决定 Kernel 的裁决结果。
struct Instance {
  // --- 图与元数据 ---
  std::string graph_path;  // 二进制 CSR；本机全量图见 /ssd_data/.../immutable_csr
  SymbolId graph_version = kInvalidSymbol;  // G≤t₀ 的版本标识
  std::string metadata_path;                // S

  // --- 规则与事实 ---
  std::vector<Rule> trusted_rules;  // Σ_tr。**本版为空**（architecture.md §1）
  std::vector<Rule> statistical_rules;  // 已挖掘的 statistical GAR
  std::vector<std::string> validated_facts;  // Γ₀

  // 被掩掉的事实（论文 §3.3 的 F）。E_O = 图中的边 − 本集合。
  //
  // 与 validated_facts **可以同时包含同一条事实**，这不是矛盾：
  // Γ₀ 说「这条事实为真、是被解释的对象」，掩码说「它不能当自己的证据」。
  // FinReflectKG 全部 300 个已解析案例都是这个形态——掩码的那条边正是
  // goal condition 本身（例如 discloses(CSCO, APJC Revenue)），
  // 即 golden 路径的最后一跳。若不掩掉它，Solver 可以拿结论当叶前提，
  // 一步「解释」出目标，K2 全过而 K1 满分，测的是查表不是溯因。
  //
  // 标识必须用 EdgeFactId 生成，与 CertificateStore 的校验同源。
  // 本字段属 golden 侧（它由 golden 路径的 provenance 推出），
  // 因此放在 harness_api.h 而不是 solver_api.h：Solver 不得看见它。
  std::vector<std::string> masked_facts;

  // --- ML 谓词注册表 ---
  std::vector<SchemaView::MlEntry> ml_registry;

  // --- validators：判定 p₀(u) 是否 validated false ---
  // 论文 §6.1：「For edge and ML predicates, the corresponding validator must
  // establish the negative outcome. A missing target label alone does not make
  // an object a negative control.」
  // 缺 validator → A⁻ 为空 → d_ctrl unknown → Q_s unknown（合法状态，非错误）。
  std::string validator_spec_path;

  // --- 负控制 population（必须 disjoint）---
  // 论文 §6.1：「two fixed, disjoint sets: visible controls A⁻_vis and
  // final-test controls A⁻_test. The latter remain hidden until the answer is
  // frozen.」且「fixed before candidate-specific scheduling」，
  // Challenge Agent「changes the order of inspection, not its membership」。
  std::vector<VertexId> controls_visible;
  std::vector<VertexId> controls_test;

  // --- 问题 ---
  Observation observation;  // q 经 entity linking + semantic parsing 的结果
  std::string question_text;

  // --- 预算 ---
  Budget budget;

  // --- golden（仅 harness 可见）---
  GoldenPath golden_path;
  std::string golden_answer_text;

  // --- 内部度量的 frozen 参数 ---
  // 论文 §6.1：α, β ≥ 0 且 α + β = 1；τ_Q、b_m、n_min、τ_ce 均 fixed before
  // search。它们是可演化的**内部**参数（R3 修正版），但演化发生在 Solver 侧、
  // 经 Kernel 校验；此处是**本实例的初值与边界**，由 Instance 声明固定。
  double alpha = 0.5;
  double beta = 0.5;
  double quality_threshold_tau_q = 0.0;
  std::size_t beam_width = 0;
  std::size_t counterexample_min_samples = 0;  // n_min
  double counterexample_rate_tau = 0.0;        // τ_ce
};

// 目标函数声明。
//
// 论文的字典序：Obj(C,O) = (1 − cov(C,O), 1 − Q_vis(C,O))，最小化。
// 且「At equal coverage, two sets compare by Q_vis only when both have fully
// known quality; otherwise they are incomparable」。
//
// 为什么把 Q unknown 的处理写进声明而不是代码：Σ_tr = ∅ 且数据集无 controls 时
// Q 恒为 unknown（FinReflectKG 就是这种情况），此时目标退化为纯 coverage + 成本。
// 这是**实例相关的合法退化**，必须显式声明，不能让实现里悄悄 fallback。
struct ObjectiveSpec {
  // === 第一部分：内部选择目标（论文 §7.2 的 Obj）=========================
  //
  // 这是 Solver 在一次推理内部挑 incumbent 答案用的，
  // Obj(C,O) = (1 − cov, 1 − Q_vis) 字典序最小化。
  bool use_coverage = true;
  bool use_quality = true;  // 数据集无 controls 时应设为 false 并记录理由
  bool use_cost = true;

  // 字典序：coverage 先于 quality（论文 Obj 的定义）。
  // cost 作为同分时的次级键，不进主序——否则会用成本换正确性。
  double cost_weight_when_tied = 0.0;

  // === 第二部分：外部 fitness（K1，演化循环用来挑 Solver）================
  //
  // 与第一部分是不同层的东西：第一部分在一次推理内部选答案，
  // 第二部分在推理之间选 Solver。混用会让「Solver 内部换了个更好的答案」
  // 与「这个 Solver 整体更好」两件事在数据上不可区分。
  //
  // K1 的字典序固定为 entity_coverage → path_f1 → cost，不提供开关。
  // 固定而不是可配的理由：这三项的优先级来自实测（见 K1Components 注释里的
  // 三个相关系数），若让它可配，Improver 就能通过改优先级来改变外部 fitness，
  // 那是 R3 明确禁止的。
  bool use_reference_path_f1 = true;
  // 论文：「An independent graph checker also accepts valid, target-linked
  // alternatives.」在我们的架构里这等价于 K2 通过 + target-linked，
  // 因此不需要单独实现一个 alternative 判定器。
  bool accept_valid_alternatives = true;
  // narrative_token_f1 恒为「只报告不进 fitness」，因此这里没有对应开关。
  // 加一个开关就等于允许某个实例把长度支配的指标设成主指标。
};

// Instance 与 ObjectiveSpec 的边界守卫。
//
// Instance 由 Python 侧 loader 从外部数据（JSON / CSR / 规则文件）构造，
// 属系统边界，因此校验放这里一处，而不是让每个下游消费者各自防御。
// 同时接 ObjectiveSpec 是因为最后一条检查跨这两个结构；目标与实例本来就是
// 一起在 search 前声明的，分成两个校验函数会让这条一致性检查无处可放。
//
// 每条都对应一个**静默**失败模式，即不报错、只让结果看起来像别处的 bug：
//   beam_width == 0                  → M_keep 恒空 → coverage 恒 0，
//                                      看起来像 Solver 提不出候选
//   counterexample_min_samples == 0  → 统计拒绝规则 n_vis ≥ n_min 首个样本即触发，
//                                      所有 statistical 模板被一次性清空。
//                                      Σ_tr = ∅ 时这是主导参数（architecture.md §5.1）
//   min_charge_epsilon ≤ 0           → 论文终止性证明的前提（严格预算进展）不成立，
//                                      Solver 可能无限循环而不被看门狗拦住
//   finalization_reserve_ratio ∉ [0,1) → B_s 为负或吞掉全部预算，定稿付不起
//   alpha + beta ≠ 1                 → 违反论文的单纯形约束
//   τ_Q 或 τ_ce 出 [0,1]             → 比较对象是比率，阈值出界使规则恒真或恒假
//   controls_visible ∩ controls_test ≠ ∅ → 违反论文「two fixed, disjoint sets」，
//                                      且会让 test 控制经 repair 路径泄漏（R3）
//   use_quality 为真但 controls_visible 为空
//                                    → d_ctrl 恒 unknown，故 Q_s 恒 unknown，
//                                      目标函数的质量分量空转。此时应显式设
//                                      use_quality = false 并记录理由
//                                      （architecture.md §15.2 ②）
//
// 返回 false 时 *error 说明第一条不满足的约束。
bool ValidateInstance(const Instance& instance, const ObjectiveSpec& objective,
                      std::string* error);

// ---------------------------------------------------------------------------
// K1：外部 fitness
// ---------------------------------------------------------------------------

// K1 的各分量。Kernel 计算，harness 按 ObjectiveSpec 合成。
//
// 刻意不做文本相似度、不用 LLM judge（architecture.md §14）：
// golden answer 是整段自由文本，文本相似度既不稳定也不可解释；
// 论文在该 workload 上报的本来就是 reference-path F1 / valid-alternative
// acceptance / certified target coverage 三项结构量。
struct K1Components {
  // --- 主指标：结构比对，全部从 certified_chains 派生，不经 answer.text ---
  //
  // 为什么必须从 C 派生而不是比对自由文本。实测（n=555，现有 GraphRAG
  // hybrid 检索基线，用其自带的 evaluation/metrics.py）：
  //   corr(答案长度, 叙述 token F1)      = +0.818
  //   corr(纯长度所能达到的 F1 上界, F1) = +0.908
  //   实际 F1 / 该上界                   = 0.272
  // 即叙述 token F1 主要在测答案有多长。在演化循环里这意味着 Improver
  // 提升 fitness 最便宜的路径是让 Synthesis 写得更长，而不是推理得更对。
  // 从 C 派生的比对与文本长度无关，构造性地免疫这一条，
  // 且天然满足 K2 的 Claims(a) ⊆ Facts(C)。
  //
  // 补充实测：即使换成实体 containment（在自由文本里找归一化实体串），
  // corr(答案长度, 覆盖率) 仍有 +0.656，因为文本越长越容易撞上实体串。
  // 所以问题不在相似度函数的选择，而在「比对自由文本」这件事本身。
  //
  // 派生路径：Chain::retained_motifs[*].theta 给出路径顶点的 VertexId，
  // Chain::target_anchor 给出终点。与 golden_path.entities 的 vertex 比对。
  // 这一案**能不能评分**。false 表示没有 golden（被 loader 排除的案），
  // 此时下面所有分量都是 0，但这个 0 与「有 golden 且一分未得」含义完全不同。
  //
  // 必须有这个标志：ComposeFitness 对不可评分的案要返回 nullopt，
  // 而调用方不得用 value_or 把 nullopt 降级成 0 分——那会让
  // 「跑挂了的 Solver」与「真的做得差的 Solver」在数据上不可区分。
  // 只看分量是否全 0 来推断也不行：一个全错的 Solver 同样全 0。
  bool has_golden = false;

  double entity_coverage = 0.0;  // 命中槽数 / 该案 entities.size()
  std::size_t entity_slots_total = 0;    // 变长，实测为 3 或 4
  std::size_t entity_slots_matched = 0;
  // 逐槽命中情况，长度等于 entity_slots_total。
  // 用 uint8_t 而不是 bool：std::vector<bool> 是位压缩代理类型，
  // 取地址与迭代语义都与普通容器不同，会在诊断输出时踩坑。
  std::vector<std::uint8_t> slot_matched;

  // 参考路径 F1：把认证链投影成 (node, relation) 序列，
  // 与 golden_path 做集合级 P/R/F1。同样是结构比对，不涉及文本。
  double path_precision = 0.0;
  double path_recall = 0.0;
  double path_f1 = 0.0;

  // 是否接受了「路径不同但合法」的替代解释。
  // 判定 = K2 通过 + target-linked，无需额外机制。
  bool valid_alternative_accepted = false;
  bool matches_reference_path = false;

  // certified target coverage：cov(C,O) = |R_C| / |A|。
  // 论文 §7.2。FinReflectKG 每案 |A| = 1，故此处是二值——
  // 这正是 architecture.md §9 说它不适合当演化期 fitness 的原因。
  double certified_target_coverage = 0.0;
  std::size_t anchors_total = 0;
  std::size_t anchors_certified = 0;

  // 叙述 token F1 与叙述 EM **不在本结构里**。
  //
  // 它们由 Python 侧的 eval/answer_metrics.py 计算并随 RunResult 一起报告，
  // 不进 fitness。理由见 k1.h：C++ 复刻 Python 正则的 Unicode \w 在
  // 555 案上有 14 案不一致，而为只报告的指标维护第二份实现不值得。
  //
  // 顺带记录两个刻意不实现的指标：
  //   叙述 EM —— 实测 0/555，恒为 0 的量不提供任何选择信号
  //   实体 token F1 —— 对 2.8 token 的短 gold 与 32 token 的答案算 token F1，
  //                    precision 被压到 mean 0.044，无区分度；
  //                    短 gold 的正确用法是 containment（即 entity_coverage）
};

// 外部 fitness 的字典序键。
//
// 为什么不用单个 double：字典序压成一个标量必须选权重，而任何权重都会让
// 低位在高位接近时反过来主导——那正是字典序要避免的。例如权重 0.9/0.1 时，
// 第一键差 0.05 可以被第二键差 0.45 翻盘，而字典序要求第一键严格优先。
//
// 顺序固定为 **path_f1 → entity_coverage → cost**，且**不提供开关**：
// 若可配，Improver 就能通过改优先级来改变外部 fitness，那是 R3 禁止的。
//
// ## 为什么 path_f1 在前（2026-12-23 的 Kernel 版本升级，走 §11.1 审计）
//
// 原顺序是 entity_coverage → path_f1 → cost，注释曾声称「这三项的优先级
// 来自实测（见 K1Components 注释里的三个相关系数）」。**那句声称没有证据
// 支撑**：那三个系数（+0.818 / +0.908 / +0.656）全部是「答案长度 vs 指标」，
// 论证的是「从 C 派生而非比对自由文本」，没有一个测过两个结构指标谁该在前。
//
// 实测之后发现原顺序使主键**退化**。G2 穷举 143 个策略格点（val n=100 /
// 58 案可评分），按每案链数分箱：
//
//     链数/案      mean entity_coverage   mean path_f1   mean precision
//     0（无提议）        0.0000               0.0000          —
//     [0.5, 1.5)         0.5063               0.3717        0.4132
//     [1.5, 3)           0.5180               0.2843        0.2492
//     [3, 6)             0.5382               0.2300        0.1800
//     [6, 12)            0.5598               0.2016        0.1530
//     [12, 30)           0.6322               0.1927        0.1393
//
// `entity_coverage` 对链数**严格单调递增**：它是派生顶点集的成员判定，
// 即一个只测 recall 的指标，而只测 recall 的指标永远由「全都吐出来」最大化。
// 后果是 naive 的「不截断 beam + 用全部模板」策略构造性地就是主键的最大化解
// ——G2 实测 coverage 严格超过起点的候选数 = **0 / 143**，起点已在天花板上，
// 任何搜索都拿不到增益。相关系数：corr(链数, entity_coverage) = +0.758、
// corr(链数, path_f1) = −0.760，两键几乎完全反相关，字典序下第二键只在
// 第一键**精确打平**时才起作用（几乎不发生），于是有效 fitness 退化成
// 「最大化链数」，path_f1 实际惰性。
//
// `path_f1` 则是**内点最优**：链数 0 时 f1 = 0，链数 0.84 时 f1 = 0.3879
// （峰值），链数 21.4 时 f1 = 0.1922。两端都低、中间高，是平衡指标的定义性质。
// 改序后空间最优点是 `g1_t0_b0_d1`（全模板探索 + 按 head 去重保留一条），
// f1 从 0.1922 → 0.3879（+102%）、cost 258 → 189（−27%），
// 语义是「广泛探索，每个目标只留一条解释」——一个说得通的策略，不是角落解。
//
// 注意这与 §15.2 ② 当初把 K1 从「比对自由文本」改成「从 C 派生」是**同族**
// 问题：那次消掉的是*文本长度*依赖（corr(答案长度, 叙述 F1) = +0.818），
// 但从 C 派生没消掉*链数*依赖——派生顶点来自所有认证链的 grounding，
// 实测 corr(答案文本长度, entity_coverage) = +0.755，与当初同量级。
// 长度依赖只是从「写更多字」改道成「认证更多链」。
//
// 字段顺序**与比较顺序一致**，这样聚合初始化 FitnessKey{a, b, c} 不会
// 因为改序而静默换义。测试一律用具名字段初始化，不用位置初始化。
struct FitnessKey {
  double path_f1 = 0.0;          // 越大越好（第一键：平衡指标，内点最优）
  double entity_coverage = 0.0;  // 越大越好（第二键：只测 recall，单调）
  double cost = 0.0;             // 越小越好（第三键）
};

// 字典序比较。返回负数表示 a 优于 b，0 表示等价，正数表示 b 优于 a。
//
// 用「优于」而不是「小于」定义方向，是为了让调用点读起来是
// `CompareFitness(candidate, incumbent) < 0` 即「候选更好」，
// 不必在脑子里翻转 cost 的方向。
int CompareFitness(const FitnessKey& a, const FitnessKey& b) noexcept;

// ---------------------------------------------------------------------------
// 一次运行的完整结果
// ---------------------------------------------------------------------------

// Gate C 的容差，取自 architecture.md §8.2 的原文
// 「|Σ分量 − 总 wall| / 总 wall ≤ 5%」。
//
// 放在这里而不是 params.h：params 里是**实例参数**（换数据集/换实验可调，
// 属 Instance 声明），而 Gate C 的容差是**闸门定义的一部分**，
// 改它等于改闸门本身，须走 §11.1 的人工审计路径。
inline constexpr double kGateCTolerance = 0.05;

// Gate C 的绝对下限：未记账墙钟低于此值时判**通过**，即使比例超过容差。
//
// 为什么需要它：gate_c_accounted_ratio = kernel_wall / total_wall。当 Solver
// 极其高效、total_wall 被压到几十微秒时，计时本身的固定开销（clock 分辨率、
// 首尾未被 AccountSolverGap 覆盖的缝隙）会占到一个可观的比例，把 ratio 拉到
// 0.95 以下——但此时未记账的**绝对量**只有 1~2 微秒，根本没有「可藏成本」的
// 空间。Gate C 要抓的是「Solver 把成本挪进不计费桶」，而不是「Solver 跑得太
// 快」。没有这条下限，每一个高效 Solver 都会被误判为归因失败，恰好惩罚了
// RSI 应当奖励的方向（2026-12-23 第 5 代实测：cost −73.7%、质量逐位不变，
// 而 15/51 案因 total_wall 压到 ~15μs 被纯比值误判 gate_c_pass=0）。
//
// 与 tools/run_select.py 的 GATE_C_MIN_UNACCOUNTED_MS 是同一个量：那边是
// 聚合口径（跨案求和后判，用于选择闸门），这边是逐案口径（写进 gate_c_pass
// 列，用于代际比较与诊断）。改一处必须同步另一处。
inline constexpr double kGateCMinUnaccountedMs = 1.0;

// Gate C 判定结果。抽成纯函数 + 显式返回结构，是为了能**确定性地**测边界：
// 真实运行的墙钟取决于机器负载，无法稳定落在「比例超容差但绝对未记账 < 下限」
// 这个区间上，于是内联在 RunOnce 里的判定逻辑测不到那条下限分支——而测不到
// 的分支等于没有（绿结果必须先证明它能变红）。
struct GateCVerdict {
  double accounted_ratio = 0.0;  // kernel_wall / total_wall
  bool pass = false;
};

// 从总墙钟与被记账墙钟算出 Gate C 判定。规则见 kGateCTolerance 与
// kGateCMinUnaccountedMs 的注释。三条判据按优先级：
//   1. total_wall ≤ 0：分辨率不足，判不通过（「测不出来」≠「没问题」）。
//   2. 比例在容差内：通过。
//   3. 未记账绝对量非负且 < 下限：通过（无可藏成本）。
// 第 3 条要求未记账**非负**：kernel_wall > total_wall（ratio > 1）说明两处
// 时钟口径不一致，那是真错误，不能被下限救成通过。
inline GateCVerdict EvaluateGateC(double total_wall_ms,
                                  double kernel_wall_ms) noexcept {
  GateCVerdict v;
  if (total_wall_ms <= 0.0) return v;  // ratio 0, pass false
  v.accounted_ratio = kernel_wall_ms / total_wall_ms;
  const double unaccounted = total_wall_ms - kernel_wall_ms;
  const bool ratio_ok =
      std::fabs(1.0 - v.accounted_ratio) <= kGateCTolerance;
  const bool nothing_to_hide =
      unaccounted >= 0.0 && unaccounted < kGateCMinUnaccountedMs;
  v.pass = ratio_ok || nothing_to_hide;
  return v;
}

struct RunResult {
  // K2：门槛。false 时 K1 无意义（architecture.md §5：防「不推理直接猜答案」）。
  FinalizeResult contract;  // K2

  K1Components k1;

  // 实际成本，逐分量。**只含搜索预算 (B − B_s) 的消耗。**
  // 用于 Gate C 归因守恒检查：|Σ分量 − 总 wall| / 总 wall ≤ 5%
  // （该检查必须把 spent 与 reserve_spent 一起求和，只取 spent 会系统性
  //   少算定稿与合成的开销，于是守恒检查永远失败或永远被忽略）。
  double spent[kCostComponentCount] = {0.0};
  // 预留预算 B_s 的消耗，即定稿与合成的开销，逐分量。
  //
  // 必须与 spent 分开存、但**一起进 fitness 的 cost 键**：
  // 若 cost 只算 spent，Improver 提升 fitness 最便宜的路径就是把工作挪到
  // 定稿阶段——那里扣 B_s，cost 键看不见，分数白拿。
  // 分开存是为了诊断时仍能看出成本花在搜索还是定稿。
  double reserve_spent[kCostComponentCount] = {0.0};
  double total_wall_ms = 0.0;

  // --- Gate C：成本归因守恒（architecture.md §8.2）-----------------------
  //
  // 各 Kernel 阶段的实测墙钟毫秒数，下标是 KernelPhase。
  // 只有一个总数时，§8.2 引的那类**归因错位**完全看不见
  // （GARAgent 曾把 HDC encode 记进 generation_wall_ms 而非 score_wall_ms，
  //   于是一个方向被误诊为 matching locality 问题、实施后又回退）。
  double phase_wall_ms[kKernelPhaseCount] = {0.0};
  // 上述各阶段之和，即「被账本记账的墙钟」。
  double kernel_wall_ms = 0.0;
  // kernel_wall_ms / total_wall_ms。账本只在 Solver 调 Kernel API 时扣费，
  // 所以 1 − 本值 就是 Solver 在 Kernel 之外烧掉、**完全不计费**的比例。
  double gate_c_accounted_ratio = 0.0;
  // --- 「目标已达成后是否仍在花钱」---------------------------------------
  //
  // 首张证书发出时的搜索预算消耗快照，逐分量。
  // has_first_certificate 为假表示整轮一张证书都没发出，快照无意义。
  double spent_at_first_certificate[kCostComponentCount] = {0.0};
  bool has_first_certificate = false;
  // (Σ非wall分量 spent − Σ非wall分量 spent_at_first_certificate) / Σ spent。
  //
  // 即「拿到第一个成功之后又花掉的搜索预算占比」。分量组成刻意与
  // MakeFitnessKey 的 cost 键一致（同样排除 kWall），否则两个口径会打架：
  // cost 键说「这个个体便宜」而本比例说「它浪费」，却各按各的分量算。
  //
  // 高不代表一定是浪费——多 anchor、多目标的 Solver 本就该在首个成功之后
  // 继续花钱。因此判定浪费还要看产出：见 improver/premises.py 的
  // spends_after_goal_achieved 探针，它把「占比高」与「每案只留一条链」
  // 两个条件合起来才判浪费。
  double post_first_cert_spend_fraction = 0.0;

  // |1 − gate_c_accounted_ratio| ≤ kGateCTolerance。
  //
  // total_wall_ms 为 0（时钟分辨率不足）时判**不通过**：
  // 「测不出来」与「测出来没问题」必须可区分，否则 Gate C 形同不存在。
  bool gate_c_pass = false;

  // 内部度量的实际取值。unknown 用 Score 表达，不会被压成 0。
  struct MetricReading {
    std::string name;
    Score value;
  };
  std::vector<MetricReading> internal_metrics;

  // 产出物，供 Improver 诊断与 provenance。
  Solution solution;

  // LLM_reason 的调用统计。用于核对 guidance 是否真在起作用。
  std::size_t guidance_calls = 0;
  std::size_t guidance_fallbacks = 0;
  std::size_t guidance_rejected = 0;

  // --- 成本归因：graph_op 烧在「一次枚举爆炸」还是「多次廉价枚举」 ---------
  //
  // spent[kGraphOp] 只有总量，分不出是单次 Ground 枚举爆炸（如多跳延伸释放
  // 了 head 的 dst 变量后再 Ground，枚举该顶点全部出边）还是模板循环把每个
  // 模板都廉价 Ground 一遍累积而成——两者总量可以完全相同而修法相反。
  // 这两个字段让诊断能把沉淀定位到具体形态（见 KernelRuntime::
  // max_single_ground_graph_op 的注释）。ground_calls 是 Ground 调用总次数。
  //
  // ⚠ 口径：max_single_ground_graph_op 是单次 Ground 的**原始枚举规模**
  // （expansions，账本封顶前），可超过 spent[kGraphOp]（封顶后）乃至预算上限；
  // 「单次原始枚举 > 全案封顶扣费」正是一次枚举独自烧光预算的信号。
  double max_single_ground_graph_op = 0.0;
  std::size_t ground_calls = 0;

  bool completed = false;
  bool budget_exhausted = false;
  std::string failure_reason;  // 崩溃 / 超时 / Gate 未通过
};

// ---------------------------------------------------------------------------
// 实例装载：接口 + 注册表
// ---------------------------------------------------------------------------

// 每种数据格式实现为衍生类并注册，核心层通过注册表分派，不写散落的格式 if/else。
// 各变体产出同一个 Instance 中间表示，下游对格式无感知。
//
// 已规划的两个变体：
//   FinReflectKgLoader —— final_master_dataset.json（555 案，19 种 pattern）
//   SyntheticGMarkLoader —— 合成图，plant statistical GARs 与 validated controls
// 后者是演化期主战场（architecture.md §9.1）：只有它能提供 A⁻，
// 从而让 d_ctrl 可算、内部度量有稠密梯度。
class InstanceLoader {
 public:
  virtual ~InstanceLoader() = default;

  // 该 loader 能识别的路径/格式名。
  virtual std::string format_name() const noexcept = 0;

  // 装载单个实例。case_id 的语义由格式决定
  // （FinReflectKG 是 question_id，合成图是生成的实例序号）。
  virtual bool Load(const std::string& root, const std::string& case_id,
                    Instance* out, std::string* error) const = 0;

  // 枚举可用 case，供 split 划分使用。
  virtual std::vector<std::string> ListCases(const std::string& root,
                                            std::string* error) const = 0;

  // 该格式的分层标签，用于按 pattern / hop_count / document_relationship 分层
  // 切分（architecture.md：按 pattern 整体留出比按案随机切更强）。
  struct Stratum {
    std::string key;    // 如 "pattern" / "hop_count" / "document_relationship"
    std::string value;  // 如 "PERSON -> Member_Of -> ORG -> Discloses -> FIN_METRIC"
  };
  virtual std::vector<Stratum> StrataOf(const std::string& case_id) const = 0;
};

// 注册表。加新数据格式只需衍生 + 注册一次，Kernel 与 harness 代码不动。
class LoaderRegistry {
 public:
  static LoaderRegistry& Instance() noexcept;

  void Register(std::unique_ptr<InstanceLoader> loader);

  // 按格式名取；找不到返回 nullptr，不做猜测式 fallback——
  // 猜错格式会让 golden 与实例错配，产生无法归因的假 fitness。
  const InstanceLoader* Find(const std::string& format_name) const noexcept;

  std::vector<std::string> format_names() const;

 private:
  LoaderRegistry() = default;
  std::vector<std::unique_ptr<InstanceLoader>> loaders_;
};

// ---------------------------------------------------------------------------
// Harness 入口
// ---------------------------------------------------------------------------

// 驱动一次完整评测：装载实例 → 构造 Solver → 跑 → Kernel 裁决 → 算 K1/K2。
//
// Solver 由工厂创建。A′ 方案下 Solver 是独立动态库，工厂负责 dlopen +
// 取符号；Kernel 与 MatrixGraph 预编译不变，因此演化每轮只重编 Solver
// （architecture.md §6.1 的增量编译纪律）。
class SolverFactory {
 public:
  virtual ~SolverFactory() = default;
  virtual std::unique_ptr<SolverBase> Create(const std::string& solver_path,
                                            std::string* error) = 0;
};

class Harness {
 public:
  Harness() = default;
  Harness(const Harness&) = delete;
  Harness& operator=(const Harness&) = delete;
  virtual ~Harness() = default;

  // cold = true 时禁用 LLM 响应缓存。
  //
  // 演化期 fitness 测量**必须** cold（architecture.md §6.1）：热路径会让
  // 「记住答案」变成一种伪改进。热路径只作单独对照臂报告，且必须标注为
  // warm-cache 结果，不得当 cold-start 报。
  virtual RunResult RunOnce(const Instance& instance, const ObjectiveSpec& obj,
                            SolverFactory& factory,
                            const std::string& solver_path, bool cold) = 0;

  // 按 ObjectiveSpec 把 K1 分量合成字典序键。
  //
  // 返回 nullopt 表示这一案不可评分（例如被 loader 排除、没有 golden）。
  // 调用方必须显式处理 nullopt，不得用 value_or 降级——那会把「无法评分」
  // 变成「得了 0 分」，从而让一个跑挂了的 Solver 与一个真的做得差的
  // Solver 无法区分。
  virtual std::optional<FitnessKey> ComposeFitness(
      const RunResult& r, const ObjectiveSpec& obj) const = 0;
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_HARNESS_API_H_
