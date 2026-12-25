# 系统架构

> 定稿日期：2026-12-21。本文是 `agent/rsi` 项目的架构基准，由 2026-12-20 ~ 12-21 的多轮讨论收敛而成。
> 规格来源：`docs/paper.pdf`（《Budgeted Abductive Reasoning for Graph Data Agents》，SageGraph）。
> 领域背景：`docs/rsi-survey.md`（RSI 调研）、`docs/rsi-pattern-dgm.md`（DGM 代码级模式拆解）。
> 本文取代 `docs/rsi-design.md`（已标废）。

---

## 1. 项目定位

用 **RSI（递归自我改进）架构**实现论文里的**预算化溯因推理**系统。

- 不是修改论文，不是演化 GARAgent 已有的组件，不修改 GARAgent 源码。
- 与 GARAgent 的区分：GARAgent 研究 **deductive** reasoning（闭包唯一、有精确 ground truth）；本项目研究 **abductive** reasoning（多解、无单一真值、certified rival 是一等公民）。
- 本版默认 **Σ_tr = ∅**（无可信规则）。论文显式支持该退化配置：`If Σ_tr is empty, this channel returns no candidate; the other two channels remain available.`
- 因此本版实际形态是：**溯因搜索 + 步骤级合法性校验**，无演绎蕴含保证。

---

## 2. 系统图

```
                    ┌──────────────────────────────┐
                    │  Fixed LLM（权重 + 解码冻结）  │
                    │  · LLM_author  离线，不计入 B  │
                    │  · LLM_reason  在线，计入 B    │
                    └──────┬───────────────┬───────┘
              修改 Improver │               │ 被 Solver 按配置调用
                           ▼               ▼
        ┌──────────────────────┐   ┌──────────────────────────┐
        │  Improver   (可演化)  │──►│  Solver      (可演化)     │
        │  诊断 / 产出 / archive│   │  提议 · 攻击 · 合成 · 控制 │
        └──────────▲───────────┘   └────────────┬─────────────┘
                   │ fitness 只能来自这里         │ 候选（永远只是候选）
        ┌──────────┴───────────────────────────▼────────────┐
        │  Kernel  (frozen，人工审计，独占裁决)               │
        │  匹配 · 谓词 · 派生 · 证书 · 裁决状态机 · 账本       │
        │  Metric 注册表 + capability 隔离 · replay          │
        │  K1 golden 贴近度    K2 输出契约可重放性            │
        └──────────▲────────────────────────────────────────┘
                   │ 只读，Improver 不可碰
        ┌──────────┴────────────────────────────────────────┐
        │  Instance 声明：G≤t₀ · S · Γ₀ · Σ_tr(=∅) ·         │
        │  validators · ML 注册 · B · grounding · golden      │
        └───────────────────────────────────────────────────┘
```

---

## 3. 四个部件

| 部件 | 职责 | 可变性 |
|---|---|---|
| **Kernel** | 一切「可从数据计算」的事：模式匹配、谓词求值、事实派生、证书组装、三态裁决、账本、replay、K1/K2、Metric 注册表的静态校验与 capability 隔离 | ❌ 冻结（**仅人工可改**，见 §11） |
| **Instance 声明** | 数据集相关的一切：`G≤t₀`、metadata `S`、`Γ₀`、`Σ_tr`、validators、ML 模型注册、预算 `B`、grounding 输出（entity linking + semantic parsing，论文 `whose output we take as given`）、golden labels（分 train/val/test） | 换数据集时换；**Improver 不可生成** |
| **Solver** | 一切「需要猜测」的事：三通道提议、五类 objection 构造与排序、答案合成、双队列控制器 Λ、内部度量实例与内部阈值 | ✅ 全代码由 LLM 生成 |
| **Improver** | 诊断失败 → 产出新 Solver（代码 / 新 metric / 新阈值）→ 维护 archive 与 provenance | ✅（第一版冻结，见 §10） |

**Kernel / Solver 分界原则（一句话）**：

> Kernel 拥有所有**可从数据计算**的东西；Solver 拥有所有**需要猜测**的东西。

**为什么 Instance 声明不可由 Improver 生成**：`Σ_tr` 决定什么规则可信、validator 决定什么算 `p₀(u) is validated false`（进而决定 `A⁻` 与 `d_ctrl`）。两者直接决定 Kernel 的裁决结果。让 Improver 写它们 = 让考生出考卷。Σ_tr = ∅ 已堵死其中最危险的一条，剩余风险面为 `Γ₀`、validators、ML 注册。

---

## 4. 四条不变量

| | 内容 | 依据 |
|---|---|---|
| **R1** | 裁决权只在 Kernel。LLM 的输出永远是候选。 | `An LLM assertion alone is not evidence.` / `model confidence cannot reject a candidate.` / `Evaluation owns every verdict.` |
| **R2** | Improver 的 fitness 只能来自 Kernel 的客观测量，不能是 LLM 自评。 | RSI 领域教训：反馈与留出分数方向一致率仅 53.1% |
| **R3** | 演化**可以**改内部度量与内部阈值；**不可**改外部 fitness；且演化空间内任何东西**不得看见 golden label**。 | 边界是「不能碰标签」，不是「不能碰度量」 |
| **R4** | 裁决记录 D 不进 fitness。 | `The record D ... does not alter the objective: finding more refutations is not itself a better answer.` |

R3 的执行机制是 **capability 隔离**：metric 与 Solver 拿到的 ctx 里根本不含 golden，不靠约定。

R4 防的是一个溯因特有的退化方向：若 fitness 含「发现更多反驳/竞争解释」，演化压力会立刻把系统推向「多挑刺」——coverage 不涨但 D 很热闹。演绎系统里不存在这个问题（无 rival 概念）。

**R1 在运行时仍成立**：LLM_reason 提假设，但 `A proposed rule is only a candidate with predicates and bindings to check.`。§5.2 的 fallback（LLM guidance 用尽或禁用则退回 canonical order）必须保留——它既是健壮性保证，也是一个天然对照臂。

---

## 5. Kernel 的两个标准

| | 检查内容 | 性质 |
|---|---|---|
| **K1 主指标** | **从 `certified_chains` 派生**的结构比对，字典序 `entity_coverage` → `path_f1` → cost。必须接受 valid target-linked alternatives | 分数（外部 fitness） |
| **K1 附带** | `narrative_token_f1`，用与 `GraphRAG/src/graphrag/evaluation/metrics.py` 相同的归一化与算法 | **只报告，不进 fitness** |
| **K2** | `Claims(a) ⊆ Facts(C)`；**`answer.text` 的非空白字符被已注册 claim 的区间并集覆盖 ≥ `kMinClaimTextCoverage`**；C 中每条链的证书能被 independent replay checker 重放；D 结构完整；读法未被升级（statistical / model-relative 不得变成 entailment / causation） | **门槛，pass/fail，不进分数** |

**K2 的文本覆盖率检查是必需的，因为其余四条会空转为真。** 那四条都只约束**已注册的 claim**，所以 Solver 注册零条 claim 就能让它们平凡通过，然后在 `text` 里写任何与认证内容无关的叙述，而 K1 照样拿分。有了 `Claim::text_begin/text_end` 与覆盖率检查，「文本里存在未登记断言」才成为可机器判定的事。

阈值取 **1.0**，即 `text` 必须恰好是各 `claim_text` 的拼接（可含空白）。任何小于 1 的阈值都留下一段无证书支撑的自由文本，而 0.9 的容差在 75 token 答案上约等于 7 个 token，足够塞进一句实质断言（例如把 statistical 读法说成 causation）。

覆盖率按**区间并集**算，不是各区间长度之和。区间允许重叠，求和会超过 1 从而让检查永久失效。空白不进分母，否则可以用大量空白稀释未覆盖率。两条都已用负向测试验证断言有牙。

代价是 Synthesis 必须逐条 claim 生成文本并记录偏移，连接词要放进某条 `claim_text` 里而不能游离在外。论文本来就要求这一点：`These conditions constrain natural-language generation by the same output contract used by the independent replay checker`。

**K1 为什么从 C 派生而不是比对 `answer.text`**：这是实测出来的，不是设计偏好。详见 §15.2 ②。核心数字是在 555 案既有基线上 `corr(答案长度, 叙述 token F1) = +0.818`，且实际 F1 只有「纯长度所能达到的上界」的 27.2%。直接比对自由文本会让演化压力走向「把答案写长」。改从 `Chain::retained_motifs[*].theta` 与 `Chain::target_anchor` 派生后，长度依赖被构造性消掉，且天然满足 K2。

`entity_coverage` 的分母必须按案计算，因为**实体槽是变长的**：2-hop 案 3 槽（`start`/`intermediate`/`end`），3-hop 案 4 槽（`start`/`node_2`/`node_3`/`end`），实测分布 `{3: 290, 4: 265}`。固定分母 3 会在 4 槽案上系统性扣分。详见 §15.2 ②。

K1 的字典序**不提供开关**。若可配，Improver 就能通过改优先级来改变外部 fitness，那是 R3 禁止的。

**为什么 K2 必需**：只有 K1 时，演化必然找到捷径——跳过整个 propose–challenge–certify 流程，让 LLM_reason 直接根据 question 猜答案。在 555 案金融 QA 上靠常识蒙对一部分是完全可能的，而 K1 会**奖励**它。

K2 的四条来自论文 Synthesis 的答案一致性检查，且论文明说这些条件 `constrain natural-language generation by the same output contract used by the independent replay checker`。

**K1 与 K2 的配合还有一层作用**：正因为 K2 要求每条断言都有证书支撑，`narrative_token_f1` 这个被长度支配的指标才**可以安全地报告**——一个靠堆砌 gold 措辞抬高 F1 的 Solver 会因为断言无证书而卡在 K2。反过来说，如果没有 K2，答案相似度根本不能当 fitness 用。

**LLM judge（语义等价判定）的位置：只报告，不进 fitness，且对 Improver 不可见。**

动机是真实的。golden 是 75 token 的叙述，而 Solver 产出的是从认证链渲染出的结构化解释，两者**措辞几乎不可能重合**，token 重叠类指标测不到语义等价。用 LLM 判「两个答案语义是否相同」确实能补上这一点。

但把它放进 fitness 会引入一个更大的洞：**judge 的输入是 `answer.text`，而 `answer.text` 由可演化的 Solver 生成。** 演化面直接控制评判者的输入。Improver 不需要改推理，只需要学会 judge 偏好的措辞。这与「让考生改考卷」同构，只是改的是答卷文风。judge 本身还带随机性，同一对答案重复判定可能不同结果，555 案 × 5 次重复 × N 代演化会把噪声放大进选择过程。

因此分工是：

| | 用途 | Improver 可见性 |
|---|---|---|
| `entity_coverage` → `path_f1` → cost | fitness，驱动演化 | 可见 |
| K2（含文本覆盖率） | 门槛，pass/fail | 可见 |
| **LLM judge 语义等价** | **只报告**，用来审计「结构 fitness 是否真的在测我们关心的东西」 | **不可见** |

这与论文处理 `Q_test` 的方式同构（`This score is not stored in Λ and never feeds back to Improve`），也与 §8.3 的 S3 规则同构（分数对 proposer 不可见）。judge 因此成为**校验 proxy 的元指标**：若 `entity_coverage` 在涨而 judge 一致率在跌，说明结构 fitness 测错了东西，而修 fitness 属 Kernel 变更（§11.1 人工路径），不是演化能做的事。

若日后决定把 judge 放进 fitness，最低要求是这五条，缺一条就不该放：

1. judge 的模型、prompt、解码参数全部冻结在 Kernel 侧，Improver 不可改
2. judge 的输入只有 `(gold_answer, answer.text)`，不含链、不含可被 Solver 塑形的问题表述
3. **先测 judge 自身的噪声地板**：同一对答案重复 k 次，若 run-to-run 差异不小于要选择的效应量，那就是在用噪声做选择
4. 负对照：已知错误的答案必须低分，gold 的改写必须高分。做不到就说明它没在测语义
5. K2 仍然作为硬门槛保留

第 3 与第 4 条都是可测的，且必须在启用前测完。

### 5.1 Σ_tr = ∅ 下 Kernel 能保证什么

**能验**（客观、可判定）：
- 匹配 h 是否真的是 Q 在 G 中的同态，且与 θ 一致
- 每个谓词是否真的成立（属性 / 边 / ML / similarity）
- 证书 DAG 是否无环、是否 target-linked、叶是否都属于 `E_O`（掩码后证据）
- 反例见证 `h⁻` 是否真满足 X 且 `p₀(h⁻)` validated false
- 账本每个分量

**不能验**：结论是否为真。`chase(G, ∅, Γ₀) = Γ₀`，没有非平凡闭包可比对。

Theorem 2 的三句话在 Σ_tr = ∅ 下的状态：

| Theorem 2 | 状态 |
|---|---|
| 每条解释性断言在其**声明读法**下有认证支持 | ✅ 成立（读法永远是 statistical 或 model-relative） |
| 只用 trusted 规则与精确证据的链，终端事实从叶前提演绎可得 | ❌ **空转**，前件永不满足 |
| 每条实例级反驳都有已检验的反例见证 | ✅ 成立 |

**对外表述口径**：只能说 conditional validity + 读法如实，**不得宣称演绎正确**。论文本身也写明 `Surviving finitely many challenges proves neither truth nor causation.`

---

## 6. 全代码生成下的安全边界

已定：**Solver 整个代码由 LLM 生成**（不是「frozen 骨架 + 扩展点」）。

这个选择的好处：**不需要预先猜对未来会在哪里变化**。骨架方案要求现在就列全所有变化维度，列漏了永远补不上。

代价是安全边界被压缩到三个点，它们现在是**唯一**的防线：

1. **Kernel 对外的 API**。Solver 内部随便写，但跟 Kernel 说话的方式固定：提交候选 motif → 拿回 grounded applications；请求检查 → 拿回 witness；提交链 → 拿回证书与裁决；申报成本 → 记账。这是 R1 的执行位置。
2. **输出契约 `(a, C, D)` 的格式**。这是 K2 的执行位置。
3. **Metric 接口的槽位**（见 §7）。实现随便写，接口不能变——否则「UNKNOWN 禁止当 0」与 capability 隔离无法保证。

> **一句话边界**：Solver 可以任意重写「怎么提议、怎么攻击、怎么合成、怎么调度」，不能重写「什么算通过」。

同理，五类 objection（premise / binding / counterexample / control / rival）是 **Kernel 会检查的集合**。Solver 能发明新的构造与排序方式，但**不能发明第六类**——那需要 Kernel 支持，属于 §11 的人工改 Kernel 路径。

### 6.1 由此产生的四个硬要求

**一、沙箱从可选变成必需。**
骨架方案里非法变更「不可表达」，沙箱可省。全代码生成下什么都写得出来，只能靠隔离：

- **必须让 golden label 文件在 Solver 的运行环境里根本不存在**，Kernel 作为独立服务
- 静态 allowlist（禁 import、禁文件访问）留作**便宜的第一道过滤**，不作为安全保证
- 参考 DGM：`build_dgm_container` → 打 patch → 跑 → 拷出 `model_patch.diff` → `cleanup_container`

**二、个体 = 初始 Solver + 有序 patch 链，不是每轮重写整个代码。**
「整个代码让 LLM 生成」指**产物形态**，不是**每轮从头生成**。若每轮重写，会同时失去：diff 能力、谱系归因、回滚、以及**已发现的好改动**（下一代从白纸开始，积累全丢）。

必须抄 DGM 的 base-commit 技巧：先把父代状态 `git commit` 成 base，再让 agent 改，然后 `diff` 出本次变更 → 每个 patch 是最小可组合单元，链条可增量回放。

**三、便宜的存活闸门在评测之前。**
全代码生成下最常见的失败不是「策略差」，是「跑不起来」。

**四、缓存 key 必须带版本号。**
`(goal condition, schema fingerprint, solver_version_hash, prompt_version_hash)`。
GARAgent 现状只按 goal 哈希（`jev_guide.md`：`The cache key is based on the goal, not the complete rule set, prompt, or model configuration`）。演化循环里这会让第 n+1 代读到第 n 代的 LLM 响应，**fitness 直接变假**，且假得很隐蔽。
冷/热必须分开报：`A warm prefix cache or response cache must not be presented as cold-start performance.` 演化期 fitness 统一走**冷路径**。

---

## 7. Metric 注册表（Improver 增删指标的唯一入口）

初始 metric 库 = 论文 §6.1 的 `a_obs` + `d_ctrl` + `Q_s = α·a_obs + β·d_ctrl`，实现为下述接口的实例。**α、β 论文里是 XX 占位符，须自定并在 search 前声明。**

```
Metric:
  name, version
  level        : application | motif | chain | chain-set
  requires     : [rooted_matches(H_Q) | predicate_eval(H_X) | population
                  | validator | certificate_dag | ledger_counters]
  population   : vis | test | declared-subset      # test 类隐藏至答案冻结
  compute(ctx) : -> Real[0,1] | UNKNOWN | error    # 三值
  unknown_rule : 何时必须返回 UNKNOWN（显式声明，不可省略）
  cost         : 消耗哪些账本分量
  role         : admission_gate | scoring | tie_break | feedback_only
  combinable   : 是否可进 Q_s 线性组合
```

槽位全部来自论文已有约束，不是新发明：

| 槽位 | 论文依据 |
|---|---|
| `level` | `These states apply at different levels`；`Q_s(C,O)` 与 `Q_s(μ,O)` 分别定义在 chain 与 motif 上 |
| `requires` | `a_obs` 需 `H_Q`/`H_X`；`d_ctrl` 需 population V + validator + **root 重绑定**（`The root binding in θ is removed for this computation; all other bindings remain unchanged`） |
| `population` | `A⁻_vis` / `A⁻_test` 必须 disjoint，test 隐藏至答案冻结 |
| `cost` | `Every match expansion and condition check is charged` |
| `unknown_rule` | `If matching is incomplete for any required anchor, the aggregate score is unknown; a zero score requires exhaustive matching`；`Without validated controls, d_ctrl is unknown, not zero` |
| `role` | `Target linkage gates scoring, and validation gates admission`；`Parsimony breaks ties`；`Quality annotations and pruning flags change none of these states` |

**Kernel 强制四件事**：

1. **静态校验**：`requires` 里的原语必须是 Kernel 暴露的；不得引用 golden label；`population = test` 只能配 `role = final_only`
2. **capability 隔离**：ctx 里不传 golden（R3 的执行机制）
3. **三值传播**：任一 UNKNOWN → 整体 UNKNOWN，**禁止当 0**（`Unknown quality is not treated as zero`）
4. **计费真实**：申报的 cost 分量必须真被账本收取

**容量上限**（依据 arXiv:2510.04399：可学习性保持要求 policy 可达族容量有界）：

- metric 总数 ≤ K
- 组合权重在有界单纯形（论文已是 `α, β ≥ 0, α + β = 1`）
- 每个 metric 的计算成本有声明上界（附录 B：`We cap rooted-match expansions and predicate checks at XX`）
- `role = admission_gate` 的 metric 另设更小上限（门槛类最危险）

外部 fitness 始终一维（K1）+ 字典序成本，所以内部目标再复杂，存活与否仍由简单外部信号决定。

**新 metric 的接受前置条件**：逐 metric 消融显示它有影响（论文 Exp-2：`remove one measure at a time to expose undetected failure modes`）。无影响的不留——只增容量不增信息，纯粹是过拟合风险。

**修改主体要说准**：是 **Improver** 改，不是 Solver 自己改，也不是 Kernel 改。

```
Kernel 反馈（K1 + K2 + 账本 + 失败轨迹）
  → Improver 读 → 提出新 metric / 改权重阈值 → 新 Solver patch → 再过 Kernel
```

**「改进度量」与「背答案」的分界线**：Improver 只能看到 **train split** 上的 golden 反馈；test split 全程不可见且只评一次。

---

## 8. 演化循环与闸门

### 8.1 循环

```
1  Improver_v{n} + LLM_author  →  Solver_v{n}（以 patch 形式落在父代之上）
2  Gate 0/A/B 静态与存活校验                        不过 → 淘汰，不进评测
3  Solver_v{n} 跑 train 实例 → Kernel 裁决 + 记账 → K2 门槛 → K1 分数
4  Gate C/D → 聚合 fitness，与现役做配对检验 + 负对照 → 接受/拒绝 → archive（keep_all）
5  LLM_author 读诊断与账本 → 改 Improver → v{n+1}   【第一版冻结此步】
6  val 用于选择，test 全程只评一次
```

### 8.2 闸门顺序（便宜的在前）

```
Gate 0  能否 import / 编译
Gate A  静态 allowlist：无 golden 引用、无自带裁决逻辑、只经 Kernel API
Gate B  smoke：跑一个小实例，Kernel 能否正常裁决
────────── 以上都很便宜，不过就淘汰，不进正式评测 ──────────
Gate C  成本归因守恒：|Σ分量 − 总 wall| / 总 wall ≤ 5%
Gate D  分级评测 S1 → S2 → S3
```

**Gate C 的必要性有本组内部证据**：GARAgent `learned_cost_optimization.md` 记录过一次误诊——`SelectionPriorityForCandidate` 在 `GenerateStar` 内被调用，HDC encode 成本被记进 `generation_wall_ms` 而非 `score_wall_ms`，导致把一个方向诊断为「matching locality」问题、实施后又回退。

> **对着归因错误的指标做优化的自改进循环，会演化出把成本挪进不计费桶的策略——这是结构性 reward hacking，不需要 agent 有任何恶意。**

同时强制口径一致：所有候选与基线用同一 wall 口径，图加载 / 服务启动 / cold-start 单独报。

### 8.3 分级评测

| 级 | 内容 | 用途 |
|---|---|---|
| **S1** | 小集 | proposer 可读，用于生成与诊断 |
| **S2** | 中集 | 选择用（val） |
| **S3** | 留出集 | **只评一次，分数对 proposer 不可见** |

依据：AIDE² 把选择分数完全藏起来后，reward hacking 从 55% 降到 32%。

### 8.4 archive

- 默认 `keep_all`：连退化的子代也留（Darwinian 而非 hill-climbing；当下退化的改动可能是通往更高分的踏脚石）
- 每个个体落盘：patch 链、诊断记录、各 Gate 结果、账本、provenance
- 选择用外部 fitness（K1 + 成本），**永远可算**（见 §9 的撤回说明）
- 失败变更与负面结果留档（GARAgent 已有 `Failed direction (removed)` 的先例）

---

## 9. 溯因（而非演绎）带来的四条后果

| | GARAgent（演绎） | 本项目（溯因） |
|---|---|---|
| 答案唯一性 | 闭包唯一（`chase terminates and is confluent`） | **多解**，certified rival 是一等公民 |
| ground truth | `chase(G,Σ,Γ₀)` 可完整比对 | **无单一真值**；只有合成图 planted reference chains 或标注 reference path |
| 正确性 | 可判定 | 拆两半：validity 可判定（Kernel）／quality 只能比较 |
| fitness 信号 | 机器计数，客观稠密 | K1 贴近度（永远可算）+ 内部 Q（常 unknown） |
| 失败的含义 | 没推出 = 失败 | 没解释 = gap；解释错 = refuted；**解释得平凡 = 合法但低质** |

**后果一：合成 gMark 图是结构性必需，不是补充实验。**
溯因在真实图上没有「这个解释对不对」的真值；Σ_tr = ∅ 后也不能退回闭包。论文的 plant GARs → 执行得 reference chains → 六类候选 (a)–(f) → component labels + pairwise preferences，是唯一能造出**密集内部梯度**的地方。

**后果二（修正后的准确表述）：内部质量机制在 FinReflectKG 上空转。**
无 validated controls → `d_ctrl` unknown → `Q_s` unknown → 论文的 `Improve` 只能按 coverage 换人，没法按质量换人。
**这不会让演化停滞**（外部 K1 永远可算），但会让 Improver 改进质量机制时**拿不到内部反馈**，只能靠 555 案的粗粒度总分间接猜。
→ 合成图的作用是**提供一门能批改的课**：plant controls → `d_ctrl` 可算 → 质量机制真的转起来。

**后果三：D 绝不进 fitness**（已列为 R4）。

**后果四：Kernel 只保证步骤合法，不保证结论为真**（见 §5.1）。

### 9.1 数据分工

| | 用途 | 理由 |
|---|---|---|
| **合成 gMark** | 演化期主战场 | plant statistical GARs + validated controls → 内部度量可算、信号稠密、可无限生成、难度可控；**不受 Σ_tr = ∅ 影响** |
| **FinReflectKG-MultiHop（555 案）** | 留出与最终验收 | golden 真实、抗污染；但 coverage 二值稀疏（每案 `|A|=1` → `cov ∈ {0,1}`）、无 controls，**不适合当演化期 fitness** |

---

## 10. 两个 LLM 调用点

| | LLM_author | LLM_reason |
|---|---|---|
| 何时运行 | 演化轮之间，离线 | 推理循环内，每实例、可能每轮 |
| 输入 | 上一代 Solver 的表现统计 + 失败轨迹 + 账本 | schema/metadata S、declared inventory、proposal statistics、Evaluation outcomes |
| 输出 | 新 Solver patch / 新 metric / 新阈值 | 候选规则模板、guidance record γ、答案文本 |
| 计入 B？ | **不计**（演化成本单独记账） | **计入**（`B bounds graph operations, model calls, and elapsed time`） |
| 权重 | 冻结 | 冻结 |
| 调用方式 | **第一版也冻结** | **可演化——Improver 的主要产物之一** |

可以是同一模型 ID，但必须是两个独立的、分开记账的调用点。DGM 用了不同模型（o1 诊断 + Claude 执行），因为诊断要强推理、执行要强工具使用。

**LLM_reason 在论文里的三处**：metadata-guided LLM proposal（§5.1）、LLM-guided search policies 的三种调度与 γ（§5.2）、Synthesis 生成答案文本（§4）。Challenge Agent 的 rival objection 间接经 §5 同一通道。
**Observation Agent 不是 LLM 调用点**——`entity linking and graph semantic parsing, whose output we take as given`，属 Instance 声明。

**「模型冻结」≠「知识冻结」**：论文已有三个在权重之外累积知识的机制，且可审计、可回滚、可跨数据集携带——模板缓存（按 goal condition `g` 而非按数据集）、template-level rejection 记录、failed-candidate 缓存 + 裁决记录 D + 轨迹 π。

**将来若要权重级改进**（第二阶段）：冻结 LLM 生成 → Kernel 校验通过的成功案例 → 蒸馏进小模型（LoRA）。**蒸馏模型的输出仍必须过 Kernel。** GARAgent 已有同类基础设施（`PolicyTrace` / `ProofDatasetBuilder` / `RelevanceTrainer`）。

**放开 Level 2 的判据**：Level-1 在留出数据集上稳定跑出 retained gain，**且**负对照始终被判为不改进。两条不成立时，Level-2 只会放大噪声。

---

## 11. 谁写什么

| 产物 | 谁写 | 何时 |
|---|---|---|
| Kernel | **人** | 一次，审计后冻结；新要求时手动改并升版本 |
| Instance 声明 | 人 / 独立数据流程 | 换数据集时 |
| 初始 Improver | **人** | 一次（第一版 Level-2 冻结） |
| Solver 初始版 | LLM_author 借助 Improver | 演化第 0 代 |
| Solver 后续版 | LLM_author，**以 patch 形式** | 每轮 |
| 新 metric / 新阈值 | LLM_author（作为 Solver patch 的一部分） | 每轮 |
| Improver 后续版 | LLM_author | **第一版不做** |
| 推理时的候选与答案 | LLM_reason | 每次推理，计入 B |

**Improver 不是「输入需求、输出代码」的程序**，而是 LLM_author 写代码时用的**那一整套支架**：

- **契约文档**：Kernel API 形状、输出契约、禁止事项、已知的坑。对应 DGM 的 `coding_agent_summary`（其中护栏全是踩坑长出来的：禁 `while True`、工具要通用、别硬编码路径、依赖写进 requirements.txt 统一装）。**这份文档本身可演化**，是 Improver 最容易被改进的部分。
- **诊断器**：读失败轨迹 + 账本 → 产出一条 issue。对应 DGM 的 `diagnose_problem`（更强模型、结构化 JSON 输出、解析失败重试）。
- **archive + 选择策略**：谱系、provenance、`keep_all`。
- **沙箱执行器**：建容器、回放 patch 链、跑、收 diff、清理。

**人手写的只有 Kernel 与初始 Improver。Solver 一行都不手写。推理时不写代码**——CLI 跑一个实例只做推理，产出 `(a, C, D)`；写代码只发生在演化轮之间。

**上表「Solver 一行都不手写」约束的是演化谱系里的个体，不含测试夹具。** 端到端打通阶段需要一个手写的参照 Solver（`kernel-api.md` §6 第 3 步），理由是可诊断性：如果唯一的 Solver 是 LLM 生成的，端到端失败时无法判断是 Kernel 错还是 Solver 错。它不进 archive、不参与演化、不当作第 0 代。第 0 代仍由 LLM_author 借助 Improver 产出。

**截至 2026-12-21，Improver 与 Solver 都还不存在**（`improver/` 与 `solver/` 目录均未创建），全部已写代码属 Kernel，即上表第一行「人手写、审计后冻结」那一格。这是设计如此：Kernel 是信任根，按 R1 它不能由演化产出。

### 11.1 人工改 Kernel 的三条纪律

Kernel「冻结」指**演化空间改不了它**，不是人不能改。需要新 objection 类型、新裁决语义、新证书结构时，走的就是「人改 Kernel → 升版本 → 重新审计」这条设计好的路径。

1. **版本化**：每次 run 的 manifest 记 Kernel 版本号。不同 Kernel 版本下的 fitness **不可比**。
2. **改完重跑基线**：archive 里旧代分数全部作废，须在同一 Kernel 版本下重跑现役基线。
3. **记录理由**：特别警惕一种无意行为——为了让当前 Solver 通过而放宽 K2。这不是作弊，是人之常情，所以变更理由必须落盘。

---

## 12. 三级证据与本项目怎么测

| 证据级 | 测法 |
|---|---|
| **task gain** | 单个 Solver 在 S2 上优于现役 |
| **retained gain** | 该 Solver 在**从未参与生成与选择**的 S3 上仍优于现役，且跨数据集迁移 |
| **improver gain** | 相同预算下，`Improver_vN`（已在 k 个数据集上经历过失败-再演化）产出的 Solver 显著优于 `Improver_v0`（初始）产出的 Solver，**在同一个从未见过的数据集上** |

第三条是本项目唯一的 RSI 主张所在。前两条只到 persistent self-improvement。

**跨数据集的三档**：
1. 同 schema 换子集（inter-year / cross-company）→ Improver 应零改动复用
2. 换到不同 schema 的真实数据集 → **能**。引擎是通用的（论文形式化本身 schema-agnostic：`G=(V,E,L,FA)`、Ω 可数无限、GAR `Q[x̄](X→p₀)`、instance `I=(G≤t₀,Γ₀,Σ_tr,q,B)`），数据集通过 Instance 声明进来，不通过引擎代码
3. 换到需要新推理语义的数据集（第六类 objection、不同裁决规则）→ **不能**，走 §11.1 人工改 Kernel

**新数据集的机制是「失败驱动的再演化」**，不是预先为每个数据集生成引擎：

```
新数据集 → 用现有最佳 Solver 跑 → Kernel 报告失败实例 + 账本
        → Improver 读失败 → 写新 Solver → Kernel 再验 → 接受/拒绝
```

---

## 13. 模块划分

```
kernel/     graph · match · predicate(+validator registry) · derive
            certificate · adjudicate · metric(registry+primitives+isolation)
            ledger · replay · fitness(K1,K2)
solver/     observe · hypothesize(3 通道) · challenge(5 类 objection)
            synthesize · controller(Λ, Select, Transition, Assemble,
            Invalidate, Improve) · metrics_impl
improver/   contract(契约文档) · diagnose · propose · archive(lineage+provenance)
            sandbox(容器执行器)
eval/       populations(4 划分) · splits(golden train/val/test)
            stats(配对检验+负对照) · harness(S1/S2/S3 分级)
data/       synthetic(gMark 生成器 + planted GARs + controls) · finreflectkg
```

---

## 14. 实验纪律（继承论文与 GARAgent 既有约定）

- **预注册**：主指标、留出切分、检验方法、负对照，在跑演化前写死并 commit。依据：`EXPERIMENT_PLAN.md` 的「已完成的实验不 retroactively 改判据；新增实验先冻结 goal、训练隔离和对照，再运行」
- **配对检验**：同实例同 seed 配对；Wilcoxon signed-rank（重尾非正态）+ permutation test
- **重复**：每个随机实验 5 次；先案内平均，再跨案报 95% 区间；run-level variation 单独报，不当独立案内证据
- **负对照**：一个已知无效的 Solver 走完整选择流程，**必须被判为不改进**；若被判为改进，检验流程失效，全部结论作废
- **平庸对照**：必须打过 (i) 手写启发式、(ii) 同空间随机/网格搜索、(iii) 直接训一个分类器。否则「演化」没有存在理由
- **不用 LLM-as-judge** 评策略质量——有客观 golden 与 Kernel 校验，用 judge 是自找 reward hacking

### 14.1 Improver 的前置门槛（G1 / G2 / G3）

**这三道门槛必须在写 Improver 之前通过。** 理由是 improver gain 是整个项目唯一的 RSI 主张，而它恰恰是文献里最缺干净证据的一层（§12）。在没有任何证据表明「Solver 空间里存在可爬的坡度」之前投入建 Improver，是把最大的赌注押在最没验证过的假设上。

依赖顺序：`SyntheticGMarkLoader` → 第一个能跑的 Solver → **G1** → G2 与 G3 → 才建 Improver。

#### G1 Solver 变体方差检验

**做法**：手写 4–5 个刻意不同的 Solver 变体，差异维度取自 §3 里 Solver 拥有的可演化面。

- 提议通道的优先级（local mining 优先 vs metadata-guided LLM 优先）
- objection 的排序（按预期早暴露缺陷 vs 按成本升序）
- 攻防预算切分（Q⁺ / Q⁻ 的比例）
- beam 宽度与质量阈值的取值
- 模板缓存的复用策略

每个变体在合成图上跑 k ≥ 5 次，测 K1 的 `entity_coverage`。

**判据**：变体间方差必须显著大于同变体的 run 间方差。设变体间方差为 `V_b`、run 间方差为 `V_w`，要求 **`V_b / V_w ≥ 3`**。低于此值说明差异被噪声淹没，选择压力无从建立。

**若 `V_b ≈ 0`，不要直接放弃，先诊断是哪一种**，因为三者的处置完全不同：

| 病因 | 怎么查 | 处置 |
|---|---|---|
| (a) 任务饱和，所有变体都接近上限 | 看 K1 的绝对值是否已接近 1 | 换更难的数据集或加大难度分布 |
| (b) Solver 类表达力不足，变体差异没传导到行为 | 比对各变体的实际动作序列（账本 + 轨迹） | 扩大 Solver 的可演化面 |
| (c) K1 不敏感，指标分辨不出差异 | 看 K1 分布是否退化（全 0 或全 1） | 换指标或换 population |

不诊断就放弃会错过真正的原因。GARAgent 有过先例：`Random derived ≈ Det (+0.9%)` 曾被当作「策略无用」，但真实结论是**那一层**无用，而 search direction 那一层有 −88% 的空间。

**成本**：不需要 LLM_author，不需要演化循环，不需要 archive。这是所有门槛里最便宜的。

#### G2 随机变异对照（与 G1 同期跑，复用同一套 harness）

Improver 的最简版本用「随机变异 + 保留最优」，**不调大模型**。

**判据**：若随机搜索在相同预算下能拿到 LLM 驱动 Improver 的大部分增益，则「LLM 驱动的 Improver」没有存在理由，项目退化为超参搜索。

这是 §14「平庸对照」第 (ii) 条的具体化，也是 RSI 论文最常见的拒稿理由，必须早做而不是留到审稿阶段。

#### G3 负对照

一个已知无效的 Solver（例如禁用全部提议通道）走完整选择流程，**必须被判为不改进**。若被判为改进，说明检验流程本身失效，G1 与 G2 的结论全部作废。

---

## 15. 决策记录

| 日期 | 决定 | 理由 / 提出者 |
|---|---|---|
| 12-20 | 项目定位＝用 RSI 架构实现论文的 reasoning，全新代码库，不改 GARAgent、不改论文 | 用户两次纠正 |
| 12-21 | 架构＝Kernel + Solver + Improver + Fixed LLM | 用户提 Solver+Improver；助手补 Kernel |
| 12-21 | 裁决权从 Solver 抽进 Kernel | 否则 verifier 在演化空间内部，可放宽自身裁决刷分（reward tampering） |
| 12-21 | Instance 声明不可由 Improver 生成 | Σ_tr 与 validator 直接决定裁决结果 |
| 12-21 | 本版 Σ_tr = ∅ | 用户决定；论文显式支持；顺带堵死篡改 Σ_tr 的刷分路径 |
| 12-21 | Kernel 标准＝K1 golden 贴近度 + K2 输出契约可重放 | 用户提 K1；助手补 K2（防「不推理直接猜答案」） |
| 12-21 | **R3 修正**：演化可改内部度量与阈值，不可改外部 fitness，不得见 golden | 用户指出内部衡量基于 observation 且 Improver 要能加新指标 |
| 12-21 | Solver **全代码由 LLM 生成**（否决「骨架+扩展点」） | 用户决定；好处是不必预先猜变化维度 |
| 12-21 | 第一版只做 Level-1（Improver 改 Solver），Level-2 冻结 | 嵌套评估成本高；先确认 fitness 信号可信 |
| 12-21 | 演化期用合成 gMark，FinReflectKG 只做留出验收 | 后者 coverage 二值稀疏、无 controls |
| 12-21 | 语言方案 **A′**：Kernel + Solver 用 C++20，Improver + eval + data 用 Python | 用户选 A（全 C++）后问「会有什么问题」；助手列七条（§15.3），提出 A′ 把 LLM 交互与统计隔离到 Python，用户采纳 |
| 12-21 | 图计算与并行能力由 `third_party/MatrixGraph` 子模块提供 | 用户指定；SSH URL 添加，pin `heads/main @ 78261e1e` |
| 12-21 | Kernel API 契约定稿（五个头文件 + 契约探针） | 第一个构建目标；它是唯一冻结的表面，定错要全量返工 |
| 12-21 | K1 从认证链派生，不比对 `answer.text` | 实测 `corr(答案长度, 叙述 token F1) = +0.818`，直接比对文本会让演化优化冗长度。见 §15.2 ② |
| 12-21 | golden 实体槽改为变长位置，删除固定三值枚举 | 实测 3-hop 案用 `node_2`/`node_3`，槽数 4；固定枚举装不下。见 §15.2 ② |
| 12-21 | K2 增第五条：答案文本覆盖率，阈值 1.0 | 前四条只约束已注册 claim，注册零条即空转通过，`text` 可写任何内容。用户提「用大模型判语义」时暴露此洞 |
| 12-21 | **LLM judge 只报告、不进 fitness、对 Improver 不可见** | judge 输入由可演化的 Solver 生成，放进 fitness 等于让演化面控制评判者。作为审计 proxy 的元指标保留。见 §5 |
| 12-21 | FinReflectKG loader 按 **provenance join**，不按实体名匹配 | 名字匹配上限仅 67.1%，且子串匹配会产生语义反转（`Accrued Balance` → `non-accrued balance`）；provenance join 全量验证 **814/826 = 98.5%**。见 §15.2 ④ |
| 12-21 | 建 Improver 前必须过 **G1/G2/G3** 三道门槛 | improver gain 是本项目唯一的 RSI 主张，却是文献里最缺干净证据的一层；且 GARAgent 自己的 learned policy 实测是 cost > benefit。见 §14.1 |

### 15.1 已撤回的判断（保留以免重犯）

| 撤回内容 | 为什么错 |
|---|---|
| 「换数据集需三条前提，适配层是新架构部件」 | 论文形式化本身 schema-agnostic，所谓适配层就是已定义的 Instance 声明 `I=(G≤t₀,Γ₀,Σ_tr,q,B)`。用户用更简单的心智模型质疑后核对规格，确认过度设计 |
| 「unknown / incomparable 候选会让演化停滞」 | 混淆了两层选择：内部 `Q_vis`（会 unknown，`Pending` 是正常状态）与外部 archive 选择（用 K1，**永远可算**）。演化循环是「招生」，只看统考分 |
| 「α / β / τ_Q / b_m 必须全部冻结」 | 它们是**内部**参数，属可演化范围。冻结的应是外部 fitness 与 golden 可见性 |
| 「合成图的作用是提供 ground truth」 | golden 已提供真值；合成图的真实作用是**提供内部度量的可计算性**（plant controls → `d_ctrl` 可算 → 内部有稠密梯度） |
| 「K1 = reference-path F1，因为文本相似度既不稳定也不可解释」 | 结论方向对，**理由是猜测**。实测后形态改了：主指标是从认证链派生的 `entity_coverage`，reference-path F1 降为字典序第二位，叙述 token F1 保留但只报告。真正的依据是 `corr(答案长度, 叙述 F1) = +0.818`，见 §15.2 ② |
| 「MatrixGraph 只有纯拓扑子图同构，不含谓词与截断语义」 | 只 grep 了 `*subiso*` 就下结论，漏掉 GAR 子系统。`GARDeduce` 已覆盖三种谓词、同态匹配与 cap 截断语义，见 `kernel-api.md` §7 |
| 「golden 的实体槽是固定三个 start / intermediate / end」 | 实测 3-hop 案（265 个）用的是 `node_2` / `node_3`，槽数为 4。固定枚举装不下，固定分母 3 会系统性扣分。且用错误模型测出的长度相关性偏低（+0.592，修正后 +0.656），**低估了问题严重性**。这条错误已进过一次 commit，需 loader 测试固化为断言 |

### 15.2 已解决的原未决项（2026-12-21 核实）

**① 待核实卡点：FinReflectKG 的 goal condition 分布 → 挖掘通道可用。**

实测 `GraphRAG/data/FinReflectKG-MultiHopQA/final_master_dataset.json`（555 案）：

| | 数量 |
|---|---|
| 不同 `pattern` | **19** |
| 不同末端关系 | **2**（FIN_METRIC 546 / FIN_INST 9） |
| 不同首关系 | 8 |
| 只出现 1 次的 pattern | **0**（min = 2） |
| 出现 ≥5 次的 pattern | 17 个，覆盖 **550/555** 案 |
| pattern 频次 | max 68 / 中位 33 |

19 种 pattern **全部**以 `... -> Discloses -> FIN_METRIC` 结尾。按论文口径 `V_g = {v ∈ A | (v,g) ∈ F}`：`g` 取目标关系则 `V_g ≈ 555`；取完整 pattern 则 `V_g ∈ [2, 68]`。**两种口径下 `|V_g| ≥ n_mine` 都成立**，原担忧（退化成只剩 LLM 提议一条通道）被证伪。

附带结论：**该 benchmark 的多样性在路径形状，不在目标。** 因此 test split 应**按 pattern 整体留出**（held-out 的是从未见过的路径形状），比按案随机切更强，且正好对上论文 Exp-5 的 `we hold out logical patterns, relation types, derivation depths`。天然分层还有 `hop_count`（2:290 / 3:265）与 `document_relationship`（intra 270 / inter_same 231 / inter_cross **54**，末层很小，注意统计功效）。

**② K1「贴近 golden」的具体度量 → 从认证链派生的结构比对为主，叙述 F1 只报告不进 fitness。**

初稿结论是「用 reference-path F1，不用文本相似度」，理由是「文本相似度既不稳定也不可解释」。**那条理由是猜测，没有数据。** 2026-12-21 在既有评测输出上实测后，方向对但依据与形态都要改。

先找到既有实现。`GraphRAG/src/graphrag/evaluation/metrics.py` 是 SQuAD 风格的 EM + token F1（归一化为小写、去标点、去 a/an/the、合并空格），`scripts/run_agq.py:142` 确认 `gold_answer` 取的就是数据集里那段长叙述 `answer` 字段。另有 `scripts/evaluate_covered.py` 的 `evaluate_answer`，但它自己注明是粗略启发式（「后续可以替换为 LLM 评估或语义相似度」），不是正式指标。

在 `outputs/eval_hybrid_all_1024.json`（555 案全量预测，现有 hybrid 检索基线）上实测：

| 候选指标 | mean | corr(答案长度, 指标) | 判定 |
|---|---|---|---|
| 叙述 token F1 | 0.1942 | **+0.818** | 只报告，不进 fitness |
| 叙述 EM | **0.0**（0/555） | — | 不实现 |
| 实体 token F1（对 2.8 token 短 gold） | 0.044 | +0.325 | 不实现，precision 被压死 |
| 实体覆盖率（containment，**变长槽修正后**） | 0.3818 | **+0.656** | 概念上对，但**不能在自由文本上算** |

叙述 F1 的补充测量：`corr(纯长度所能达到的 F1 上界, 实际 F1) = +0.908`，实际值只有该上界的 **27.2%**；median 0.2258、max 0.5714、171/555 案为 0；gold 平均 75 token（median 74，max 141），预测平均 32 token。max 0.5714 与「32 token 全落在 75 token gold 里」的理论上限 0.598 几乎重合，说明**观测到的最高分基本就是长度比的天花板，不是推理质量的体现**。

结论：叙述 token F1 主要在测答案有多长。在演化循环里这意味着 Improver 提升 fitness 最便宜的路径是让 Synthesis 写得更长，而 +0.818 说明这条路有效。

**但换成实体 containment 也没解决**，corr 仍有 +0.656，因为自由文本越长越容易撞上实体串。所以问题不在相似度函数的选择，而在「比对自由文本」这件事本身。解法是从 C 派生：`Solution` 已有 `certified_chains`，`Chain` 带 `retained_motifs`，motif 带 `theta` 绑定（VertexId），`Chain::target_anchor` 给出终点，与 `GoldenPath::entities` 的 VertexId 比对即可。长度依赖被构造性消掉，且天然满足 K2 的 `Claims(a) ⊆ Facts(C)`。

**实体槽是变长的，且数据集字段命名在两档之间不一致**（这条我第一版搞错了，已修正并同步到代码）：

| hop_count | 案数 | `entities` 字段 | 槽数 |
|---|---|---|---|
| 2 | 290 | `start` / `intermediate` / `end` | 3 |
| 3 | 265 | `start` / `node_2` / `node_3` / `end` | 4 |

槽数分布 `{3: 290, 4: 265}`。按位置的正确命中率是 0.422 / 0.308 / 0.440 / 0.362（位置 3 仅 265 案）。

因此 `entity_coverage` 的分母必须是该案的 `entities.size()`。用固定分母 3 会在 4 槽案上系统性扣分；用固定枚举 `{kStart, kIntermediate, kEnd}` 则**根本装不下** `node_2`/`node_3`。loader 必须把字段归一化成有序列表，不能按固定字段名读。

修正前后 mean 几乎相同（0.3818 vs 0.380）纯属巧合，但分布不同：0 分案 196（错误模型 226）、满分案 49（错误模型 87）、stdev 0.3382。**错误模型低估了长度相关性**（+0.592 → 修正后 +0.656），即低估了问题的严重性。

落定的 K1 形态：

- **主指标（进 fitness，字典序）**：`entity_coverage` → `path_f1` → cost。全部从 C 派生。
- **次指标（只报告）**：`narrative_token_f1`，用与 `metrics.py` 完全相同的归一化与算法，目的是与既有基线的 0.1942 可比。
- **不实现**：叙述 EM（0/555）、实体 token F1（0.044）。
- K1 的字典序**不提供开关**。若可配，Improver 就能通过改优先级来改变外部 fitness，那是 R3 禁止的。

`valid-alternative acceptance` 仍不需要单独实现：它等价于 K2 通过 + target-linked。论文 `An independent graph checker also accepts valid, target-linked alternatives` 说的就是这件事。

顺带修掉一处结构混淆：`ObjectiveSpec` 此前把论文的内部选择目标 `(1−cov, 1−Q_vis)` 与外部 fitness K1 混在同一结构里且无标注。两者是不同层的东西（前者在一次推理内部选答案，后者在推理之间选 Solver），已在结构里分段并注明。

**③ 技术栈与语言 → A′。**

| 层 | 语言 |
|---|---|
| Kernel + Solver（推理时执行） | **C++20**，Solver 编成独立 `.so`，禁 `.cu` |
| Improver + eval + data（演化时执行） | **Python** |

切分标准是「这段代码什么时候跑」。纯 A（全 C++）被否决的七条理由见 §15.3；A′ 保留了 A 的全部好处（Kernel 直吃 MatrixGraph 的 C++/GPU 路径、类型系统贯穿推理语义），同时把 LLM 交互与统计挪到 Python。

图计算与并行能力由 `third_party/MatrixGraph` 提供（子模块，`heads/main @ 78261e1e`）。MatrixGraph **无 Python 绑定**（`tools/python/` 是辅助脚本，全仓库无 `PYBIND11_MODULE`）。

> **更正（2026-12-21，同日）**：本节初稿断言「MatrixGraph 的子图同构（LFTJ / WOJ）是纯拓扑匹配，不含论文需要的属性谓词、跨边比较、rooted 约束与 incomplete→unknown 语义」。**这条断言错了**，原因是只 grep 了 `*subiso*` 就下结论，漏掉了 MatrixGraph 的 GAR 子系统。实测更正见 `docs/kernel-api.md` §7。结论反过来：`GARDeduce` 已覆盖论文四种谓词里的三种、同态匹配、以及 cap 截断语义，Kernel 要补的比原以为的少得多。

构建前置已实测解决（**无需 sudo，不需要跑 `dependencies.sh`**）：

- 嵌套子模块（yaml-cpp / gflags / oneTBB / googletest）已 init。三个 HTTPS URL 在本机 `gnutls_handshake` 失败，改用**子模块局部** config 显式写 SSH URL 解决（未动全局 git config）。注意 `insteadOf` 写在 MatrixGraph 自己的 local config 里**不生效**，嵌套子模块的 clone 读的是上层仓库的 config。
- **CUDA 12.6 的 nvcc 拒绝 gcc 14**（`gcc versions later than 13 are not supported`），而 MatrixGraph README 要求 g++-14 当 host compiler。两者直接矛盾。GARAgent 的构建缓存显示它实际用 `/usr/local/gcc-12.4`，不是 14。本机改用 **g++-13**（13.3.0）configure 成功。
- `CUDA_ARCHITECTURES` 从默认 `sm_70` 改为 **86**（4× RTX 3090）。
- 可用的 configure 命令：
  ```bash
  cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCUDA_ARCHITECTURES=86 \
        -DCMAKE_CXX_COMPILER=g++-13 -DCMAKE_CUDA_HOST_COMPILER=g++-13 -DTEST=OFF
  ```

**④ FinReflectKG 的 loader 必须按 provenance join，不能按实体名匹配。**

数据实况（全部实测）。原始 KG 在 `/ssd_data/zhuxk/graphs/KG/FinReflectKG/`，是 HuggingFace 风格仓库，`data/` 下 **103 个 parquet 分片、约 1.6 GB、17.51M 三元组**（743 家 S&P 500 公司、2014–2024、CC-BY-NC-4.0）。parquet 有 **17 列**：`triplet_id, entity, entity_type, relationship, target, target_type, start_date, end_date, extraction_type, ticker, year, source_file, page_id, chunk_id, chunk_text, triplet_length, chunk_text_length, has_context`。

**`GARAgent/tools/prepare_finreflectkg.py` 只读了 3 列**（`entity`/`relationship`/`target`），丢掉 14 列，其中被丢掉的正是论文需要的全部：

| 被丢弃的列 | 论文里对应什么 |
|---|---|
| `entity_type` / `target_type` | 顶点标签 L。19 种 QA pattern 全部带类型标注（`PERSON -> Has_Stake_In -> ORG -> ...`），没有类型就无法做模式匹配 |
| `start_date` / `end_date` | 版本化图 `G≤t₀` 的时间界 |
| `source_file` / `page_id` / `chunk_id` | 证书要求的 provenance，以及 `GoldenPath.provenance` |
| `ticker` / `year` | 论文 Exp-5 要求的 inter-year 与 cross-company 划分 |

所以 loader **必须直接读 parquet**，不能复用现成 CSR。`/ssd_data/zhuxk/graphs/KG/finreflectkg/immutable_csr/` 那份虽然带顶点标签（`label/0.bin`，4 字节/顶点）与边关系（`edge_attr/relationship.bin`，4 字节/边），但没有日期、provenance、ticker、year，且 `graphs/0.bin` 是 8.08 字节/边（非整倍数，格式未文档化），逆向它不如直接读 parquet。

**按实体名匹配不可行**，实测 555 案的 808 个不同实体名对全量图（2,477,375 个实体）：

| 归一化规则 | 命中 |
|---|---|
| 原样小写 | 486 / 808 = 60.4% |
| 再加去标点 | +10 |
| 合计 | **496 / 808 = 61.4%** |

按槽位拆开，问题全在 `end`（被解释的目标）。401 个不同 `end` 名：精确小写命中 155（38.7%）、单复数变体可修 114（28.4%）、唯一子串匹配 4、歧义子串匹配 12（候选数中位 **71**、最多 **596**）、**图中完全不存在 116（28.9%）**。加单复数归一后上限 269/401 = **67.1%**。

而那 4 个「唯一子串匹配」是**有害的**，不是可用的：

```
'Accrued Balance'      → 'non-accrued balance'
'Estimated Fair Value' → 'non-estimated fair value'
```

子串匹配把 golden 目标绑到**语义相反**的实体上，且不报错。这是会静默污染整个评测的那类错误，比匹配失败更危险。

完全不存在的 116 个，样本是 `$1.25 Billion Revenue`、`0.4%`、`91+ Still Accruing`、`2017 Net Paid Claims`。**这些是给人看的量，不是图实体。** 说明 QA 数据集的 `entities` 字段是展示名，与图里的实体名从来不是同一套东西。

**正解是按 provenance join。** `path_data.hop_N_rel` 带 `source_file` / `page_id` / `chunk_id`，parquet 正好有这三列。实测 question 1（pattern `PERSON -> Has_Stake_In -> ORG -> Discloses -> FIN_METRIC`）：

```
hop_1 (CSCO_10k_2022.pdf, page_111, chunk_1) → 4 条三元组，其中
    'charles h. robbins' (PERSON) --has_stake_in--> 'csco' (ORG)      ← 第一跳
hop_2 (CSCO_10k_2024.pdf, page_76, chunk_4) → 7 条三元组，其中
    'csco' (ORG) --discloses--> 'apjc revenue' (FIN_METRIC)           ← 第二跳
```

两跳都精确复原，且拿到的就是图里的真实实体名。555 案共引用 **826 个不同 provenance key**。

**全量验证结果**：扫描全部 103 个 parquet 分片后，826 个 key 中 **814 个找到对应三元组（98.5%）**，缺失 12 个（1.5%）。缺失样本形如 `('DUK_10k_2022.pdf', 'page_221', 'chunk_6')`、`('CMCSA_10k_2022.pdf', 'page_90', 'chunk_4')`、`('MET_10k_2024.pdf', 'page_169', 'chunk_2')`。

这 12 个缺失意味着对应案例的某一跳无法复原，按上面第 3 条后果处理：**显式排除并计数，不用模糊匹配兜底**。1.5% 的排除率可接受，但排除清单必须落盘，因为「哪些案被排除」会直接影响所有分数的口径。

**loader 实现后的最终结果（2026-12-22）**：555 案中 **300 案可解析（54.1%）**，255 案带原因排除。

构图产物（子图按 555 案涉及的 68 个 ticker 抽取）：

| 项 | 值 |
|---|---|
| 顶点 | 491,139 |
| 边 | 1,203,181 |
| 符号 | 8,542 |
| 保留三元组行数 | 2,585,388 |
| provenance key | 814 / 826 命中 |
| 顶点类型标注冲突 | **69,701**（约 14% 的顶点） |

实现过程中被数据否掉的三个直觉，每个都对应一次实测：

1. **不能按 `hop_i ↔ rel_i` 逐位对应。** 实测错位率 9.5%（129/1359），其中 hop_2 最糟达 18%。案 3 的 pattern 是 Regulates / Has_Stake_In / Discloses，但 hop_2 的 chunk 只有 `discloses`，`has_stake_in` 出现在 hop_3 的 chunk 里。改为**把该案全部 provenance chunk 合并成池、在池里搜链**后，可解析率从 11%（63/555）升到 43.8%。合并池的理论上界是 88.5%（491/555 案的 pattern 全部关系都在池中）。
2. **顶点类型不能当硬约束。** 69,701 处标注冲突意味着约 14% 的顶点类型不可信。当硬约束会因标注噪声杀掉正确的链：类型硬约束 193 案 → 类型软加分 253 案。
3. **实体名归一化必须做到全词单复数。** 仅小写只能对上 34.6% 的 end 槽；加去标点与合并空格到 41.3%；仅末词单复数到 67.7%（可解析 243 案）；**全词单复数**把可解析推到 **300 案**。

全词归一的过度归一风险已量化：子图 491,139 个实体中，仅末词归一碰撞率 5.10%，全词 5.41%，只多 0.31 个百分点，换来 10.3 个百分点的解析率。碰撞样本是 `'united state' <- ['united state', 'united_states']` 这类同一概念的不同写法，是想要的合并而非错误。**风险边界**：归一化只用于链消歧打分，最终顶点 id 用胜出链上的精确图名查 `vertex_index`，因此碰撞最多导致在多条候选链里选错，不会把 golden 绑到错误的 vertex id 上。

链消歧的打分是「展示名命中数 × 10 + 类型命中数 × 1」。展示名权重远高于类型，因为展示名是标注者直接写的、指向确定实体，而类型是自动抽取的。接受条件是打分存在唯一最大值、命中数 > 0、且 **end 槽必须匹配**（end 是被解释的目标实体，它错了整案就错了）。

255 案的排除原因分布：

| 原因 | 案数 |
|---|---|
| 打分并列，拒绝猜测 | 124 |
| 该位置在池中无可行候选 | 123 |
| end 槽与展示名不符 | 8 |

**这 300 案是当前可用的全部。** 按论文要求拆四个 population 后每份约 75 案，统计功效有限。这直接影响 G1 的重复次数设计与 §14 的配对检验：`V_b / V_w ≥ 3` 那个判据在 n≈75 上需要更多重复才能稳定。若日后需要更大样本，出路是补全那 255 案（需要更强的消歧，例如用 `chunk_text` 做证据），或换到 BioKG / PharmKG8k / DBpedia50。

消歧规则（同一 chunk 有多条三元组时）：按该跳 pattern 的关系名（小写化）过滤，再按链连续性（上一跳的 target 必须是下一跳的 source）过滤，最后用 QA 的展示名做校验。question 1 上，`has_stake_in` 有 2 个候选（`charles h. robbins` / `r. scott herr`），由 `entities.start` 唯一确定；`discloses` 有 4 个候选（`america revenue` / `emea revenue` / `apjc revenue` / `total revenue`），由 `entities.end` 小写后唯一确定。

对 loader 设计的三条后果：

1. `GoldenPath.nodes` / `entities` 的 VertexId 来自 provenance join 的结果，**不来自** QA 的 `entities` 字符串。后者只用作消歧与校验。
2. `GoldenEntity.name` 应存**图里的真实名**（`apjc revenue`），QA 展示名（`APJC Revenue`）另存一栏供报告，两者不能混。
3. join 不上的案必须**显式排除并计数**，不能用模糊匹配兜底。模糊匹配会产生上面那种语义反转的静默错误。


### 15.3 纯 A（全 C++）被否决的七条理由

保留以免日后重提。按严重性排序：

1. **C++ 的 UB 会静默污染 fitness**（最严重）。Python 的失败是响的（抛异常），C++ 的失败可能不崩不报只算错：少枚举几个 rooted match → `a_obs` 偏高 → 错误候选被选中；环检测漏一条边 → K2 误判通过；账本计数器未初始化 → Gate C 看起来正常。**三种都不报错，只会让选择偏向错误方向且事后无法归因。**
2. **LLM 交互在 C++ 里是最难的一块**，恰好与「只需单独处理 LLM 内容」的直觉相反：HTTP 要 libcurl、JSON 要 nlohmann、流式/重试/退避/异常安全全手写，而「模型没按格式吐 JSON」是每轮都会遇到的常态（DGM 的 `diagnose_problem` 带 `max_attempts=3` 递归重试正是为此）。
3. **编译时间进内层循环**。可用三条纪律压住：Solver 禁 `.cu`（绕开 nvcc）、Kernel + MatrixGraph 预编译成静态库、Solver 编成独立 `.so` 每轮只重编它。
4. **LLM 生成 C++ 的失败率高、反馈回环长**。DGM 专设 `is_compiled_self_improve` 闸门说明「编译不过」是常态；C++ 的模板/链接错误信息对 LLM 远难消化，Gate 0 淘汰率上升直接乘在 LLM_author 的 token 成本上。
5. **静态 allowlist 在 C++ 里难做**：要处理宏、模板、条件编译、链接期符号，一个藏在宏里的 `#include` 就能绕过。安全更依赖容器级隔离，「非法变更不可表达」这道便宜防线消失。
6. **patch 链的 diff 质量差**：声明与定义分离使一个逻辑改动散在 `.h`/`.cpp` 两处，头文件改动级联重编，直接影响谱系归因——而那是 improver gain 的证据基础。
7. **评测与数据侧生态摩擦**：baseline（AbductiveKGR / DARK / HypoAgent / FalsifyAgent / RoG）几乎都是 Python；gMark 生成器、分层 split、Wilcoxon、permutation test 在 Python 是 scipy 一两行。

A 的三个真实好处（A′ 全部保留）：Kernel 直吃 MatrixGraph 的 C++/GPU 路径零胶水；类型系统贯穿 Kernel 与 Solver，使论文的 `Each interface carries a checkable data object, not conversation` 由**编译器强制**而非约定；与既有代码资产（GARAgent 的 `core/matching`、`core/gar/eval.h`、`MatchBackend`）同栈。

### 15.4 仍未决

- **Metric 容量上限**：`kMaxMetrics = 8`、`kMaxAdmissionGateMetrics = 2` 为暂定值（`kernel/include/rsi/kernel/metric.h`）。
- **α、β 初值**（论文为 XX 占位符，`Instance` 里暂用 0.5/0.5）。
- **τ_Q、b_m、n_min、τ_ce**（`Instance` 里目前全是 0 占位）。Σ_tr = ∅ 后 `n_min`/`τ_ce` 从边缘参数变成**主导参数**（模板淘汰全走统计路径），须 search 前冻死并做敏感性分析（论文 Exp-6）。
- **`SolverApi` 与 `GuidanceApi` 是否合并**：目前是两个基类（mixin），因为 C++ 无法在已定义类里追加纯虚函数而不破坏 ABI。若 ABI 尚未对外冻结，合并更干净。见 `docs/kernel-api.md` §4.2。
- **SageGraph 是否已有其他实现**：仅在 GARAgent 仓库范围内确认无 abduction/challenge/certificate 代码；全局搜索因超时未完成。
- **MatrixGraph 构建前置：已解决**，见 §15.2 ③ 的更正块。要点是无需 sudo、用 g++-13 而非 README 要求的 g++-14、`CUDA_ARCHITECTURES=86`。
- **Kernel 匹配层要不要 CPU 后端**：`GARDeduce` 是 GPU-only（`core/task/` 下所有 deduce 文件都在 `gpu_task/`，无 CPU 实现）。CPU 侧的等价物是 `gar::reason::ChaseEngine`，但它在 **GARAgent 里**，不在 MatrixGraph 里。合成小图上 GPU 启动开销可能占主导，且无 GPU 时无法跑测试。三个选项：(a) 只走 GPU，测试也用 GPU；(b) 自己写一个 CPU 匹配后端（`MatchQuery` 是接口，后端可插拔，符合你「并行后端可插拔、切换后端不改算法代码」的原则）；(c) 依赖 GARAgent 的 ChaseEngine（需你确认能否把它当依赖引用，架构只说了不改它的源码）。**我按 (b) 推进**，理由是它不引入外部仓库依赖，且小图与单元测试本来就该能在 CPU 上跑；若日后 profiling 显示 CPU 后端是瓶颈再加 GPU 路径。

### 15.5 harness 建成与第一个真实基线（2026-12-22）

harness 此前只有 `harness_api.h` 里的纯虚接口，没有任何实现，因此
K1/K2 从未在真实数据上跑过。本轮补齐：`IrInstanceLoader`（case IR + 共享
一份图 IR → `Instance`）、`DefaultHarness`（`RunOnce` / `ComposeFitness`）、
`LoaderRegistry`、`tools/run_cases.cc`（driver）。555 案 3.1 秒。

**第一个基线**（手写 v0 + `--offline` 单条模板）：

| 口径 | n | entity_coverage | path_f1 |
|---|---|---|---|
| 全部可评分案 | 300 | 0.3786 | 0.1380 |
| 仅产出了链的案 | 159 | 0.7144 | 0.2604 |

完整记录、分层结果与复现命令见 `eval/baselines/v0_offline_2026-12-22.md`。
两个必须随结果一起报的事实：**141/300 案产出空答案**（空答案平凡通过 K2
全部六条检查，所以「K2 通过 300 案」是误导说法），以及
`matches_reference_path = 0/300`、`budget_exhausted = 0/300`
（预算从未成为约束，低分来自假设不够而不是预算不够）。

建 harness 的过程中发现三个会让**分数本身**不可信的缺陷，均已修并做了
负向验证（注入缺陷 → 具体断言 FAIL，不是编译失败）：

1. `DeriveFromChains` 只取 motif 的 head、丢掉全部前件。head 就是
   Observation 白送给 Solver 的目标事实（FinReflectKG 里它同时是被掩掉的
   那条边，实测 300/300），所以只比 head 等于在测「有没有把已知结论复述
   一遍」，且 path_recall 被钉在 1/h（h = golden 跳数）。修复后 mean
   path_f1 **下降**——这是正确的：修复前指标对 v0 的过生成完全失明
   （多条竞争机制的 head 全同，去重成 1 个三元组）。
   旧 k1_test 抓不到它，因为每个 motif 只有一个原子且 head 与前件同边，
   两种实现结果相同。
2. fitness 的 cost 键漏算预留预算 B_s（`ExportSpent` 只导搜索预算）。
   于是「把工作挪到定稿阶段」是免费的改进。修复后基线 mean cost
   23.5 → 38.2（+62%）。
3. `RunOnce` 差点按 `Solver::Run` 的返回值算 K1。返回值与 Finalize 的入参
   是两个独立通道，Solver 可以 `Finalize(A)` 过 K2 然后 `return B`。
   改为只评 `KernelRuntime::finalized_solution()`，两者不一致即判契约不成立。
   第 3 条是**新增的 Kernel 行为**：`KernelRuntime` 现在记录被定稿的那份
   Solution 与 `finalize_calls()`，「从未调 Finalize」与「交了空答案」
   由此可区分——此前两者在输出上完全一样。

`Instance` 补了 `masked_facts` 字段（此前 `CaseIr` 有、`Instance` 没有，
`CertificateStore` 无从构造），`K1Components` 补了 `has_golden`
（k1.h 与 k1.cc 的注释都引用了它，但字段根本不存在；
`ComposeFitness` 需要它来区分「不可评分」与「得了 0 分」）。

### 15.6 G1 通过（2026-12-22）

7 个手写变体 × 5 seed × 3 个子集尺寸 = 105 次运行，判据 V_b/V_w ≥ 3：

| 子集 n | V_b/V_w（全部 7 变体） | V_b/V_w（**排除负对照**） | 结论 |
|---|---|---|---|
| 40 | 309.78 | 12.02 | ✅ |
| 100 | 232.11 | 8.75 | ✅ |
| 200 | 471.71 | 23.26 | ✅ |

完整报告与逐 run 数据见 `eval/g1/report.md`（由 `tools/run_g1.py --reuse` 可重算）。

**V_w 的口径**：流水线是确定性的，同一变体重复跑逐字相同，run 间方差恒为 0，
§14.1 原文的「跑 k ≥ 5 次」在这种情况下测不出东西。因此 V_w 取自
**评测子集抽样**（一次 run = 一个随机子集），依据是 §8.3 本来就把评测集
大小设成设计变量（S1/S2/S3），所以「抽到哪些案」正是选择过程真实面对的噪声。
**这是乐观上界**：LLM_reason 接入在线采样后会多出一个噪声源，G1 必须重测。

**三种病因全部排除**：(a) 各变体均值最大 0.60–0.67，远未饱和；
(b) 7/7 个变体的动作剖面互不相同（链数、graph_op、预算耗尽率都不同），
差异确实传导到了行为；(c) 逐案 coverage 在 0 与 1 之间有大量中间值，未退化。

**G3 负对照预检通过**：`no_guidance`（禁用全部提议通道）在所有 105 个 run 上
mean coverage 恒为 0。它连 `RequestGuidance` 都不发——发了再丢掉会照旧扣
kModelCall 预算，负对照成本非零就与「根本没提议」在账本上不可区分。

#### 两个必须与结论一起读的限定

**一、覆盖的轴只有 2/5。** 变体族只动了 beam 宽度与质量阈值
（`beam_cap` / `dedup_by_head`）和单通道内部的提议选择（`max_templates`）。
objection 排序、Q⁺/Q⁻ 攻防切分、模板缓存复用三轴所需的机制还不存在
（Solver 侧零行 objection 代码、只有一条提议通道、单次 Run 无跨轮状态）。
**所以 G1 通过证明的是「这两个轴上有可爬坡度」，不是「Solver 空间有坡度」。**

**二、`entity_coverage` 分不开所有策略差异。** `beam1`（窄 beam，根本不探索）
与 `dedup`（全探索后过滤）在三个尺寸上 coverage **逐 seed 完全相同**，
mean cost 却分别是 63 与 197（3.1×）。完整的 FitnessKey 第三键能分开它们，
但 §14.1 指定的 G1 指标只看 coverage 就分不出。含义是：V_b/V_w 过线
不代表选择流程能分辨所有真实差异，演化期若只按 coverage 选择，
会把这两个当等价，丢掉一条真实的选择压力。

#### 为让 G1 可测而做的两处修正

**预算必须真正咬住。** 修之前 `beam_cap` 只在 grounding 层面截断，
Ground 已把全部匹配枚举完、kGraphOp 照付，实测 all / beam4 / beam1 / dedup
四个变体的 `spent_graph_op` 逐字相同（都是 98974）——beam 轴动不了主导成本。
而预算不咬住时 `entity_coverage` 对链数**单调不减**（它是派生顶点集的成员判定），
于是「多吐链」必然最高分，G1 会**保证通过且通过得毫无意义**：
V_b 大只是因为它在测「谁吐得多」。修法是让 beam 满时**跳出模板循环**，
并把额度调到真会咬住（graph_op/certificate/predicate_eval 各 300，
实测 all 在 68/110 案上耗尽预算）。`solver/tests/variants_test.cc` 连账本
消耗一起断言，负向验证：把 break 改回只跳 grounding 后 6 条断言 FAIL。

**变体必须共用一份骨架。** `SolverV0` 因此改成 `PolicySolver` 的默认 Policy
特例，7 个变体全是 `PolicySolver(name, Policy{...})` 的一行衍生类，
249 行骨架里只有 5 处读 policy。若 v0 与变体是两份独立代码，
分差里就混进「哪一份先修了某个 bug」，而病因 (b) 的判定依赖
「比对各变体的实际动作序列」——两份实现连动作序列的定义都不一致。
v0 原有的 32 条断言原样通过，即「骨架抽取没改变行为」的验证。

### 15.7 G3 通过，以及建选择循环时发现的两个问题（2026-12-23）

**G3 通过**：负对照 `g0_t0_b0_d0`（禁用全部提议通道）走完
Gate A → Gate B → 评测 → 配对比较，被判定为 **reject**，
原因是 `aggregate_not_better`（val mean coverage 0.0000 vs 现役 0.6322），
**不是闸门失败**。报告 `eval/g3/report.md`。

这一区分是 G3 有效的前提：Gate C 当前未实现，若让「Gate C 缺失」直接淘汰
一切候选，负对照当然也被淘汰，但那条路径没有检验选择规则的任何东西——
与 `Expect(x || true)` 同类。因此 `run_select.py` 把拒绝原因单独记录，
G3 只在原因为 fitness 类时判通过，闸门类一律判**未测**。

**负对照赢的 9 案必须解释，否则 G3 的余量会被高估。** 逐案核对：
这 9 案双方的 (entity_coverage, path_f1) 都是 (0, 0)，但现役把预算烧到上限
（每案 cost = 274）仍颗粒无收，负对照只花 cost = 1，
字典序第三键判它胜。这是 fitness 的**正确**行为，但它意味着
**负对照并非处处最差**：在现役耗尽预算却零产出的案上「什么都不做」严格占优。
所以 G3 的通过余量取决于现役有多强；现役更弱或预算更紧时，
负对照可能胜多于负而被接受，那时 G3 会正确地宣布选择流程失效。
顺带暴露：默认现役 `all` 在 9/58 案上烧光预算零产出（15.5% 的浪费）。

#### 问题一：接受规则漏了聚合，选择循环能在聚合指标上下坡

§8.1 第 4 步原文是「**聚合 fitness**，与现役做配对检验 + 负对照」——
两者都要。第一版只做了逐案配对符号检验，于是实测出现：
候选 `g1_t1_b1_d1` 的 mean coverage **0.4626**、现役 **0.6322**
（聚合掉 0.17），却因 W/L/T = 9/6/43 被**接受**。

根因是符号检验对**幅度**无知：赢的 9 案每案只赢一个 cost 单位
（双方都零产出，它更便宜），输的 6 案每案输掉大半 coverage，
计数上却是 9 > 6。修法是聚合与配对**双判据**——
聚合严格更优 **且** 配对不反对（`losses > wins` 则拒，
原因记为 `paired_test_against`，与 `aggregate_not_better` 区分开，
因为两者处置不同：前者要查离群案，后者是方向本身不行）。
`tools/test_run_select.py` 里有精确复现该 bug 的回归用例。

#### 问题二：Gate C 在当前记账下**算不出来**（阻塞项）

§8.2 要 `|Σ分量 − 总 wall| / 总 wall ≤ 5%`，这要求 `kWall` 与墙钟同单位。
实测：`kWall` 全项目只被记账一次（`policy_solver.cc` 里固定 `1.0`）、
且进的是**预留**预算，于是 `spent_wall` 恒为 0、`reserve_wall` 的单位是
「次数」；300 案的 `reserve_wall = 300`，而实测墙钟是 6.4 毫秒。

改成按毫秒记账会撞上 Ledger 的 ε 下界：ε = 1.0 会把 0.02 ms 抬成 1.0，
等于退回按次计数。**因此修它要动 ε 的语义**（按分量区分 ε，或让 kWall
豁免 ε——墙钟本身严格递增，终止性不依赖 ε），而 ε 是 params 里的
frozen 实例参数，属 Kernel 版本升级，须走 §11.1 的人工审计路径。

**在 Gate C 落地前暴露的风险**：`ActionCost` 刻意排除 `kWall`
（混单位不可解释），于是一个 Solver 可以烧掉任意墙钟时间而 fitness 的
cost 键纹丝不动。这正是 §8.2 引的 GARAgent 教训所说的
「把成本挪进不计费桶」的结构性 reward hacking。
`run_select.py` 默认**拒绝**在缺 Gate C 时运行，必须显式
`--allow-missing-gate-c`，且报告里每条候选的 Gate C 列都标「⚠ 未实现」、
所有接受都记为临时结论。

#### 跨语言一致性

选择在 Python 侧（LLM 调用在那边），fitness 的定义在 C++ 侧
（`CompareFitness`）。两份比较逻辑必然漂移，而漂移的后果是
「Python 认为候选更好、Kernel 认为更差」，archive 谱系与 Kernel 的
fitness 定义脱节，且没有任何一处会报错。因此 `test_run_select.py`
编译一个 C++ 探针、拿 12 组输入逐对核对 Python 的 `compare_key`，
做法与 `tools/verify_answer_metrics.py` 对 GraphRAG 原件的核对同构。
探针**必须链上 k1.cc**（`CompareFitness` 只在头里声明）；
漏链的表现是 undefined reference，会被误判成「环境缺编译器」→ SKIP，
于是一处真实的跨语言不一致永远查不出来。

### 15.8 G2：随机搜索拿不到增益，但成因是 fitness 主键退化，不是搜索方法（2026-12-23）

随机臂 40 个候选接受 1 个，穷举臂 143 个候选也接受 1 个，两者收敛到同一个点：

| | coverage | path_f1 | cost |
|---|---|---|---|
| 起点 `g1_t0_b0_d0`（全模板、不截断、不去重） | 0.6322 | 0.1922 | 258 |
| 空间内最优 `g1_t12_b0_d0` | **0.6322** | 0.1932 | 252 |
| 空间内 `path_f1` 最高 `g1_t0_b0_d1`（开去重） | 0.5230 | **0.3879** | 189 |

**coverage 严格超过起点的候选数 = 0 / 143。** 唯一被接受的改进是
丢掉 4 条最低频模板、coverage 逐字不变、cost 省 6/258（2.3%）。

#### 这不是「搜索方法不行」，是「主键没有梯度」

「拿不到增益」有两种成因，处置相反：(i) 搜索方法不行 → 换更强的搜索，
这才是 G2 要判的；(ii) fitness 主键在这个空间里没有梯度 → 换指标，
与搜索方法无关。判据是**空间内主键的最大值是否等于起点的值**——
这里相等，所以是 (ii)。

根因：`entity_coverage` 是派生顶点集的**成员判定**，即一个只测 recall 的指标，
而只测 recall 的指标永远由「全都吐出来」最大化。naive 的
「不截断 + 全模板」策略**构造性地就是 coverage 的最大化解**，
所以起点已经在天花板上，任何搜索（随机、穷举、LLM）都拿不到 coverage 增益。

#### 与 §15.2 ② 当初的文本侧发现同构

| 当初（文本侧） | 现在（结构侧） |
|---|---|
| corr(答案长度, 叙述 F1) = **+0.818** | corr(链数, entity_coverage) = **+0.758** |
| corr(答案长度, 实体 containment) = +0.656 | corr(链数, path_f1) = **−0.760** |

§15.2 ② 把 K1 从「比对自由文本」改成「从 C 派生」，理由是构造性地消掉
**答案长度**依赖（「Improver 提升 fitness 最便宜的路径是让 Synthesis 写得更长」）。
但从 C 派生消掉的是*文本长度*依赖，**没消掉链数依赖**——派生顶点来自
所有认证链的 grounding。长度依赖没被消掉，只是从「写更多字」改道成
「认证更多链」。实测 corr(答案文本长度, entity_coverage) = **+0.755**，
与当初文本侧的 +0.818 同量级。

而两个键几乎完全反相关（+0.758 vs −0.760），字典序下第二键只在第一键
**精确打平**时才起作用，那几乎不发生 → `path_f1` 实际是惰性的，
有效 fitness 就是「最大化链数」。上表第三行那个 f1 高 102%、
cost 低 27% 的候选因此被拒。

#### 一处文档与证据不符（已核实）

`kernel/include/rsi/kernel/harness_api.h:181` 写「这三项的优先级来自实测
（见 K1Components 注释里的三个相关系数）」。但那三个系数
（+0.818 / +0.908 / +0.656）**全部是「答案长度 vs 指标」**，
它们论证的是「从 C 派生而非比对自由文本」，
**没有一个测过 coverage 与 path_f1 谁该排在前面**。
即字典序的顺序是被断言的，不是被测出来的。

#### G2 本身的判定：不可判

判据是一个比较（随机臂 vs LLM 臂），而 LLM 臂需要 LLM_author 产出真正的
Solver 代码，它还不存在。且当前空间只有 144 个离散格点、可穷尽，
随机搜索接近上限是必然的，与「LLM 有没有用」无关。
**若把「随机搜索拿到了大部分增益」读成「项目退化为超参搜索」是错的**——
真实情况是这个空间里根本没有增益可拿。完整报告见 `eval/g2/report.md`。

#### 处置

改 K1 字典序属 Kernel 版本升级（§11.1 人工审计路径），且 R3 禁止把它做成
可配项（否则 Improver 能通过改优先级改变外部 fitness）。因此这是一个
**需要人来定的方向性决定**，不在选择循环里自行处理。

### 15.9 Kernel 版本升级：K1 字典序改为 path_f1 → entity_coverage → cost（2026-12-23）

**这是 §11.1 意义上的人工审计变更**，由用户 2026-12-23 决定（给出三个选项：
改主键 / 加 precision 硬门槛 / 不改 fitness 直接去建 LLM_author，
用户选「改成 path_f1 优先」）。改的是 frozen 的 K1 字典序，
且仍然**不提供开关**（R3：若可配，Improver 就能通过改优先级改变外部 fitness）。

#### 为什么必须改

`entity_coverage` 是派生顶点集的**成员判定**，即只测 recall 的指标，
因此对链数**严格单调递增**——它的最优点永远是「全都吐出来」那个角。
G2 穷举 143 个策略格点（val n=100 / 58 案可评分），按每案链数分箱：

| 链数/案 | 候选数 | mean **entity_coverage** | mean **path_f1** | mean precision | mean recall |
|---|---|---|---|---|---|
| 0（禁用提议） | — | 0.0000 | 0.0000 | — | — |
| [0.5, 1.5) | 82 | 0.5063 | **0.3717** | 0.4132 | 0.3442 |
| [1.5, 3) | 25 | 0.5180 | 0.2843 | 0.2492 | 0.3546 |
| [3, 6) | 26 | 0.5382 | 0.2300 | 0.1800 | 0.3805 |
| [6, 12) | 8 | 0.5598 | 0.2016 | 0.1530 | 0.4088 |
| [12, 30) | 2 | **0.6322** | 0.1927 | 0.1393 | 0.5460 |

coverage 逐箱单调递增，path_f1 先升后降。相关系数
`corr(链数, entity_coverage) = +0.758`、`corr(链数, path_f1) = −0.760`——
两键几乎完全反相关，字典序下第二键只在第一键**精确打平**时才起作用
（几乎不发生），于是 `path_f1` 实际惰性，**有效 fitness 退化成「最大化链数」**。

后果（改序前实测）：naive 的「不截断 beam + 用全部模板」构造性地就是主键的
最大化解，**coverage 严格超过起点的候选数 = 0 / 143**，起点已在天花板上；
随机臂 40 个候选只接受 1 个，且那一个 coverage 与起点**逐字相同**、
只省 6/258（2.3%）的 cost。而空间内 f1 最高的候选
（f1 0.3879，比起点高 102%；cost 189，低 27%；cov 0.5230，低 17%）**被拒**。

`path_f1` 则是**内点最优**：链数 0 时 f1 = 0，链数 0.84 时 f1 = 0.3879（峰值），
链数 21.4 时 f1 = 0.1922。两端都低、中间高，是平衡指标的定义性质，
因此它当主键时最优解不在角落。

#### 与 §15.2 ② 是同族问题，那次修复没修彻底

§15.2 ② 把 K1 从「比对自由文本」改成「从 C 派生」，理由是构造性消掉
**答案长度**依赖（`corr(答案长度, 叙述 F1) = +0.818`，
「Improver 提升 fitness 最便宜的路径是让 Synthesis 写得更长」）。
但从 C 派生消掉的是*文本长度*依赖，**没消掉链数依赖**——
派生顶点来自所有认证链的 grounding。实测
`corr(答案文本长度, entity_coverage) = +0.755`，与当初的 +0.818 同量级。
长度依赖只是从「写更多字」改道成「认证更多链」。

#### 一处文档声称与证据不符（已核实并改正）

`harness_api.h` 原写「这三项的优先级来自实测（见 K1Components 注释里的
三个相关系数）」。但那三个系数（+0.818 / +0.908 / +0.656）
**全部是「答案长度 vs 指标」**，论证的是「从 C 派生而非比对自由文本」，
**没有一个测过 coverage 与 path_f1 谁该排在前面**。
即原字典序的顺序是被断言的、不是被测出来的。现已把真实实测写进
`FitnessKey` 的注释，并删掉那句无支撑的声称。

#### 改序后的验证（三项都必须重跑，因为主键换了）

| 项 | 改序前 | 改序后 |
|---|---|---|
| 主键严格超过起点的候选数 | **0 / 143** | **139 / 143** |
| 随机臂 40 个候选的接受数 | 1（coverage 增益 0） | 2（**f1 +101.8%**，cost −79%） |
| 随机臂拿到的可用增益占比 | —（可用增益为 0） | **100.0%** |
| G1 V_b/V_w（排除负对照，n=40/100/200） | 12.02 / 8.75 / 23.26（测 coverage） | **55.21 / 90.65 / 215.99**（测 path_f1） |
| G3 负对照 | reject，`aggregate_not_better` | reject，`aggregate_not_better`（不变） |

G1 的逐案指标值不依赖字典序（改的只是比较顺序），因此那 105 份 TSV 可复用、
只换分析口径；复用前做了核对：重跑一个配置与存档逐案比对，
56/56 案的 (cov, f1, cost, chains, graph_op) 五元组**逐字相同**。

#### 改序过程中踩到的坑（同类问题的第三次）

`aggregate_key` 返回的是 namedtuple，而我在两处用**位置下标**取值
（`cand_agg[1]`、`start_agg[0]`）。字段序一改，`[1]` 取到的就是
entity_coverage 而不是 path_f1，于是 archive 里 **40/40 个候选的
`mean_f1` 全是错的**。

危险之处在于它**不影响接受判定**：`decide → aggregate_key → compare_key`
那条链全程用具名字段，所以选择结果是对的，错的只是报告数字，
没有任何一处会报错。发现它是因为「空间内 path_f1 最大值 = 0.6322」
这个数看着不像 f1。

修法是结构性的，不只是改对这一次：把 metrics 的装配抽成
`record_metrics()` 并加单测核对每个字段等于对应分量的均值；
`test_run_select.py` 里另有一条断言 `CaseScore._fields` 的顺序
与 Kernel `FitnessKey` 一致。跨语言那条核对（Python `compare_key`
vs C++ `CompareFitness`，14 组输入）也在这次改序中起了作用——
它是唯一能自动发现两侧顺序不一致的检查。

#### 对既有记录的影响

`eval/baselines/v0_offline_2026-12-22.md` 里的逐案指标
（entity_coverage / path_precision / path_recall / path_f1 / cost）
**不受影响**，因为改的是比较顺序不是分量定义；但那份基线里
「fitness」一列的**排序含义**已变，跨该日期比较 fitness 名次没有意义。
§15.6 记录的 G1 数值是测 `entity_coverage` 得到的，
`eval/g1/report.md` 现已改为测 `path_f1`（两个口径都通过）。

### 15.10 Gate C 实装：墙钟归因与 kWall 的 ε 豁免（2026-12-23）

Gate C（成本归因守恒，§8.2）此前**算不出来**，§15.7 记为阻塞项。现已实装。
这是一次 Kernel 版本升级，含一处 frozen 参数（ε）的语义变更，
按 §11.1 走人工审计路径；用户 2026-12-23 在三个选项中选定方案 (b)。

#### 原来的问题

`kWall` 全项目只被记账一次（`policy_solver.cc` 里固定 `1.0`）、且进的是
**预留**预算，单位是「次数」。于是 `spent_wall` 恒为 0、`reserve_wall` 是
每案 1.0，而实测墙钟是毫秒量级（300 案合计 6.4 ms）。
§8.2 要算 `|Σ分量 − 总 wall| / 总 wall`，两边单位根本不同。

更要紧的是 `ActionCost` 刻意排除 `kWall`（混单位不可解释），
于是一个 Solver 可以烧掉任意墙钟时间而 fitness 的 cost 键纹丝不动——
正是 §8.2 引的 GARAgent 教训说的「把成本挪进不计费桶」的结构性 reward hacking。

#### 三处改动

**一、Ledger 对 kWall 豁免 ε 下界。** ε = 1.0 的唯一目的是防止 Solver 申报
0 成本从而无限循环；而 kWall 记的是**实测毫秒**，时间本身严格递增，
不需要人为下界。若不豁免，一次 0.02 ms 的 Ground 会被抬成 1.0 ms，
「按毫秒记账」就退化成「按次数记账」，Gate C 永远算不对。

**终止性不受影响**，且这一点被写成了可执行断言（`ledger_test.cc`）：
每个 Kernel 操作除 kWall 外还会扣至少一个受 ε 约束的分量
（Ground/Check 扣 kGraphOp 与 kPredicateEval，Certify 扣 kCertificate，
Assemble 扣 kPredicateEval，Finalize 扣 kCertificate），
所以搜索预算仍严格递减。测试里连扣 5 次「kWall 报 0 + kGraphOp 报 0」，
断言 kGraphOp 递减 5.0 而 kWall 分文未扣。

**二、KernelRuntime 用 RAII `WallGuard` 给每个阶段实测墙钟。**
用 RAII 而不是在每个 return 前手写记账：Ground / Check / Certify / Finalize
都有多条提前返回路径，手写必然漏掉某一条，而漏掉的后果是
「某阶段耗时记成 0」→ Gate C 看起来通过、实际归因不全，**那比不测更糟**。

**三、新增 `KernelPhase::kSolverSide` 桶**，记「两次 Kernel 调用之间」的时间。
账本只在 Solver 调 Kernel API 时扣费，所以这一段此前**完全免费**。
实测它占总墙钟 **4.5%**（30 案 66.7 ms），未加这个桶时逐案 Gate C 只有
**6/15 通过**、比例低至 0.773。

配套：`KernelRuntime::Charge` / `ChargeFinalization` 对 Solver 自报的 kWall
**一律拒绝**。报 0 是把成本挪进不计费桶，报非 0 是与 Kernel 的实测值
重复计数、污染 Gate C 的守恒比例（实测该失真是每案固定 1.0 ms 的偏移，
在总墙钟只有几毫秒的小案上足以把比例从 0.999 压到 0.5 以下）。
`harness_test.cc` 里有一个专门自报 kWall 的 Solver 验证这条被强制。

同时 `DefaultBudget` 的 kWall 额度从 1000（次）改为 30000（毫秒），
并明确它是**超时保护而非难度旋钮**——给得宽松，否则它会先于其他分量成为约束，
于是「预算变紧」与「时间不够」混在一起，变体间的分差归因不到策略。
`RunOnce` 的 `total_wall_ms` 也收窄到只包住 `solver->Run()`：
§8.2 要求「图加载 / 服务启动 / cold-start 单独报」，
把 CertificateStore 与 KernelRuntime 的构造算进每案墙钟，
会让 Gate C 的分母混入与被测 Solver 无关的固定开销，只会稀释比例。

#### 实测结果

30 案、`all` 变体：

| | 值 |
|---|---|
| 总墙钟 | 1484.43 ms |
| 各桶之和 | 1484.27 ms |
| 聚合被记账比例 | **0.9999** |
| Gate C 逐案通过 | **15 / 15**（实装前 6 / 15） |
| 账本 kWall（搜索 1477.844 + 预留 6.423） | 1484.267 ms |

账本记的 kWall 与八个桶之和**逐位相同**，这是归因自洽的硬核对。
各桶占比：`ground` 94.1%、`solver_side` 4.5%、`certify` 0.9%、
`finalize` 0.3%、`assemble` 0.2%、`guidance` 0.02%、`check`/`invalidate` 0。

负向验证：注入「不记 kSolverSide」后，`harness_test` 的两条 Gate C 断言变红
（RED 来自断言，不是编译失败）——证明 Gate C 确实对未记账成本敏感。

#### 一个必须区分的三态：pass / fail / inconclusive

Gate C 的比例判据在**分母接近 0 时是噪声**。实测 G3 的负对照
（禁用全部提议通道）58 案总墙钟只有 **0.1684 ms**、逐案中位数 2.8 **微秒**，
算出的比例是 0.5115；而同期真做事的现役是 3891 ms / 0.9998。

若按比例判失败，负对照会被 Gate C 挡掉，于是 **G3 变成空洞通过**
（所有东西都被同一个闸门淘汰时，负对照当然也被淘汰，
但那条路径没有检验 fitness 比较规则的任何东西）。
若把「测不出来」当通过，Gate C 又形同不存在。

因此判据加了一条**绝对量下限**：未记账时间 < 1.0 ms（聚合）时判 `pass`
但详情写明「无可藏成本」，与「归因良好」区分开；总墙钟为 0 时判
`inconclusive`，**不淘汰**但不算通过。用绝对量而不是「总墙钟下限」，
因为它直接对应风险大小——Gate C 要抓的是被挪走的成本，
而 0.08 ms 的未记账时间无论比例多难看都不构成可优化的收益。

#### 对 G3 的影响

实装后 G3 仍通过，且**判定路径正确**：`tested: true`、
`blocked_by_gate: false`、原因 `aggregate_not_better`
（负对照 cov 0.0000 vs 现役 0.6322）。Gate C 对它的判定是
`pass`（走绝对量下限分支，未记账 0.0676 ms）。

### 15.11 LLM_author 落地：第 0 代 Solver 由 LLM 写出并通过全部闸门（2026-12-23）

**这是本项目第一次由 LLM 写 Solver。** 此前全部代码（含手写 v0 与 G1 的
7 个变体）都是人写的夹具；从这一节起，演化谱系有了第 0 代。

#### 落地的部件（`improver/`）

按 §11，初始 Improver 由人写，且「Improver 不是『输入需求、输出代码』的程序，
而是 LLM_author 写代码时用的那一整套支架」。本轮落地了其中三项：

| §11 列的支架 | 本轮产物 |
|---|---|
| 契约文档 | `improver/contract.md`（9 节，每条禁令都对应一个已踩过的坑） |
| 沙箱执行器 | `improver/llm_author.py`：prompt 组装 → 结构预检 → Gate A → Gate 0 → 出 `.so` |
| archive + provenance | `eval/lineage/gen0/`（源码、manifest、LLM 原始输出、record.json） |
| 诊断器 | **未做**（第 0 代无前驱，无失败轨迹可诊断；第 1 代才需要） |

加载侧：`kernel/src/dlopen_solver.cc` 的 `DlopenSolverFactory`，
driver 加 `--solver-so` 并以 **`-rdynamic`** 构建。

#### 一个必须遵守的构建约定：主程序 -rdynamic，插件不链 Kernel

三种组合实测：

| | 插件链 Kernel | 主程序 -rdynamic | 结果 |
|---|---|---|---|
| A | ✅ | — | 能跑，但**错** |
| B | ❌ | ✅ | 能跑，且**正确** |
| C | ❌ | ❌ | dlopen 失败 `undefined symbol` |

A 之所以错：插件里会有一份 Kernel 的**独立副本**——两套符号表、
两个 `CertificateStore`、两个 `Ledger`。于是 Solver 对话的裁判与 harness
用来算 K1/K2 的裁判不是同一个对象，它申请到的证书在 harness 那侧查不到，
R1 与 R3 都失去意义。**而这在编译链接期完全看不出来，A 和 B 都能跑出结果。**

验证 B 成立的方式不是读代码，而是行为比对：dlopen 出来的离线基线与进程内的
`all` 变体在同一批 100 案上，**23 个实质字段逐案完全相同**
（cov / f1 / precision / recall / chains / claims / k2_ok / 各 spent 分量 /
gate_c_pass / budget_exhausted / fitness_cost 等）。若有两份 CertificateStore，
证书 id 会对不上，chains 与 K2 必然不同。

#### 第 0 代第一次尝试**失败**，而失败指出了一个结构性问题

LLM 发明了 5 个不存在的类型名 + 1 个错字段：

| LLM 写的 | 实际 |
|---|---|
| `k::RuleTemplate` | `k::Rule` |
| `k::CertifyState` / `k::GroundingState` | `k::ApplicationState` |
| `k::EdgeAtom` | `k::Atom`（body 是 `EdgePredicate`） |
| `k::VarId` | `std::int32_t` |
| `k::Identity` | `SolverBase::Identity`（嵌套类型） |
| `response.rules` | `response.proposed_rules` |

**根因不在模型，在契约文档**：`contract.md` §3 用表格描述了每个方法
「做什么」与「扣哪个预算分量」，却从没给出**真实的类型名与签名**。
而 §11 明确要求契约文档包含「Kernel API **形状**」——我写了行为，没写形状，
LLM 只能猜名字。

修法不是手工补一张 API 表（手写的表必然与头文件漂移，而漂移的后果是
LLM 照着表写出编不过的代码、错误信息却指向它的代码，看起来像「模型不会写 C++」，
真因是规格给错了）。修法是 `llm_author.py` 新增 **`api_digest()`**：
从 `types.h` / `language.h` / `metric.h` / `solver_api.h` **自动抽取**声明
（去注释、去 `#include` 行），注入 prompt 的 `<api>` 段，共 16,467 字符；
契约文档讲「为什么与禁止什么」，`<api>` 讲「名字与签名」，
后者由头文件生成，因此**不可能与 Kernel 漂移**。

`improver/test_llm_author.py` 里有一组回归断言绑定到这次真实失败：
摘要必须含 LLM 当时需要的 17 个名字，且必须**不含**它发明过的 5 个错名
（若含，说明抽取把注释也带进来了——而注释里正好提到这些错名，
会把 LLM 引向同一个错误）。

#### 第 0 代第二次尝试：通过

| | 值 |
|---|---|
| Gate A（R3 include 边界，传递性） | ✅ include 树中 `harness_api.h` 出现 0 次 |
| Gate 0（编译成 `.so`） | ✅ |
| 源码规模 | 154 行（离线基线 152 行） |
| prompt | 25,299 字符（契约 7,706 + API 摘要 16,467） |
| `cache_key` | `gen0-bf47b28a0b4882bc`（内容哈希，非自报版本） |

评测（n=100 seed=3，预算各 300）：

| | 值 |
|---|---|
| 可评分案 | 51 |
| K2 通过 | **51 / 51** |
| Gate C 通过 | **51 / 51** |
| mean entity_coverage | 0.580066 |
| mean path_f1 | 0.187394 |
| mean path_precision | 0.141799 |
| mean fitness cost | 270.941 |
| 总链数 | 752（37 案预算耗尽） |

**它与 naive `all` 策略逐案一致**（23 个实质字段 0 处不同）。
这符合 prompt 里「保守优先于聪明，第一版目标是跑通并合规，不是拿高分」，
即第 0 代忠实实现了契约 §4 的骨架而没有自带策略差异。
差异化应当从第 1 代开始——那时有前驱的统计与失败轨迹可读。

#### 一个顺带的实证：claim 文本长度仍是一个活的漏洞面

LLM 自选的 `claim_text` 是 `"rule baseline_depends_on_0 certifies anchor 2426"`，
比离线基线的 `"c0_2426 "` 长 **5.62 倍**。

K1 的结构分量对此**免疫**（从认证链派生，不经 `answer.text`，
这正是 §15.2 ② 改成从 C 派生的目的）。但**只报告**的 `narrative_token_f1`
与答案长度相关 +0.818，因此会被抬高 5.62 倍长度所带来的分数。
这是「narrative_token_f1 不进 fitness」那条决定的实证理由——
它不进 fitness，所以这个漏洞面不影响选择；但它仍会影响任何拿它做的横向比较。

#### G2 现在可判了吗

**仍不可判，但缺的那一半已经补上。** G2 要比较随机臂与 LLM 臂的增益，
现在 LLM 臂存在了。但只有一代不构成「增益」——需要让 LLM_author 跑多代
（每代读上一代的统计与失败轨迹），再与随机臂在**相同预算**下比。
且当前策略空间只有 144 个格点、可穷尽，随机臂已拿到 100% 的可用增益，
所以 G2 的对照必须建在**代码空间**上（LLM 改的是 `.cc`，不是四个旋钮），
否则比的还是「旋钮空间小到不需要 LLM」。

### 15.12 诊断器落地与第 1 代：规则诊断胜过 LLM 诊断，no-op 检测抓住了它（2026-12-23）

**代际链第一次闭合**：第 1 代由第 0 代的测量结果产生。同时做了一个对照实验，
结果与预期相反，如实记录。

#### 落地的部件

| §11 列的支架 | 产物 |
|---|---|
| 诊断器 | `improver/diagnose.py`：读统计包 + 失败轨迹 + 账本 → 产出**一条** issue |
| 代际比较 | `improver/compare_generations.py`：聚合 + 配对判定，含 **no-op 检测** |
| archive | `eval/lineage/gen0/`、`gen1_llm/`、`gen1_rules/`（源码、manifest、诊断、verdict、record） |

诊断器只产一条 issue（§11 原文），因为同时改多处会让归因失效。
它有 `--offline` 规则版，规则版是**诊断器自己的对照臂**——
G2 问「随机搜索能否替代 LLM 搜索」，同一个问题适用于诊断。

#### 对照实验：同一份数据，两个诊断器

| | 规则诊断器 | LLM 诊断器（deepseek-chat） |
|---|---|---|
| issue id | `over-generation` | `anchor-first-grounding-budget-burn` |
| 引用的数字 | 正确 | **全部正确** |
| 因果假设 | 每个 grounding 单独成链、head 相同 → 多余链全进 precision 分母 | `BindHeadFromFacts` 绑定失败 → 退回 `root_var→anchor` → Ground 空转烧预算 |
| 提议改动 | 按 head 三元组去重（或设 beam 上限，二选一） | 循环换序（rule 外层）+ Ground 前加「head 未绑全则跳过」的前置过滤 |

**LLM 诊断器的因果前提是错的**，而且能被数据直接证伪：
实测 300/300 案的 `OBS_FACT` 标签恒等于 goal condition、anchor 恒为该边的
**宾语**，因此 head 的两个变元总能绑出来，绑定从不失败；
而每案只有 1 个 anchor，循环换序也不改变任何枚举结果。
另一条独立反证：slot 0 未命中的 47 案里 **37 案链数 > 0**（最多 84 条），
说明 Ground 正常工作。

它提议的两处改动因此**都是 no-op**。

#### 实测结果：LLM 臂是字面意义上的 no-op

同一口径（n=100 seed=3，预算各 300）：

| Solver | f1 | cov | prec | 链数 | cost | 逐案配对 | 判定 |
|---|---|---|---|---|---|---|---|
| gen 0（LLM 写） | 0.1874 | 0.5801 | 0.1418 | 752 | 270.9 | — | — |
| **gen 1 ← LLM 诊断** | 0.1874 | 0.5801 | 0.1418 | 752 | 270.9 | **W=0 L=0 T=51** | **reject（`no_op_change`）** |
| **gen 1 ← 规则诊断** | **0.3745** | 0.5147 | **0.4020** | 41 | 219.1 | **W=36 L=2 T=13** | **accept（`fitness_better`）** |

LLM 臂的 **38 个实质字段 × 100 案逐位相同**：它编译过、Gate A/0 过、
K2 与 Gate C 全过，而行为一点没变。
规则臂把主键 path_f1 抬了 **+99.8%**（0.1874 → 0.3745）、
precision +183%、链数 752 → 41、cost −19%；coverage 降 11% 是预期取舍
（§15.9 改序后 f1 是主键，用一点 recall 换大量 precision 是对的）。

**这与穷举搜索独立得到的结论一致**：G2 穷举 143 个旋钮格点，
空间最优正是「全模板探索 + 按 head 去重」（f1 0.3879）。
规则诊断器没有看过那次穷举，却指向了同一个改动。

#### 为什么必须有 no-op 检测

没有它，LLM 臂会被记成「reject，因为分数没变好」，
谱系里留下一条「试过这个方向、没用」的记录，下一代会换个方向再试。
**真相是压根没试到**——改动的前提被数据证伪，处置应当是回头修诊断器，
不是换方向。两种记录看起来一样，处置完全相反。

因此 `compare_generations.py` 把 no-op 列为**独立判定原因**且优先级高于
`aggregate_not_better`，判据是「38 个实质字段逐案逐位相同」。
字段范围的选择是关键，两处必须排除：

- **墙钟类**（`wall_ms` / `kernel_wall_ms` / `phase_*` / `gate_c_accounted_ratio`）：
  真实计时，两次运行必然抖动。
- **答案文本类**（`answer_text_len` / `answer_text_truncated`）：
  取决于 `claim_text` 的排版。第 0 代与离线基线的 claim 文本长度差
  **5.62 倍**而推理内容逐案相同。

把这两类算进「实质字段」会让 no-op 检测**永远不触发**，
于是真正的 no-op 漏检——而第 1 代 LLM 臂正是这种情况。
它们不被忽略，而是单独报在 `text_fields_differing` 里。

#### 一个仍未解决的结构性问题

`llm_author.py` 的 prompt 明确邀请 LLM 核对诊断前提：

> 如果你认为这条诊断的前提不成立（例如它假设的某个失败路径在数据上不可能发生），
> **不要照它改**，而是先说明你核对到的反证。

gen1_llm 的 LLM_author **没有提出任何质疑**，而是把诊断原样复述了一遍再实现。
原因很可能是：诊断与作者用的是同一个模型（`deepseek-chat`），
让它质疑自己上一轮的输出，它没有动机也没有新信息去做。

两个可能的处置（**都还没做，留给下一轮决定**）：

1. **诊断与作者用不同模型**（§10 提到 DGM 就是这么做的：o1 诊断 + Claude 执行，
   「因为诊断要强推理、执行要强工具使用」）。
2. **把可自动核对的前提交给程序核对**，不交给 LLM。本例中
   「OBS_FACT 的标签是否恒等于 goal condition」是一条可以从数据直接判定的
   命题，实测 300/300 成立，根本不需要模型推断。诊断器应当在输出 issue 前
   先跑一组这样的**前提校验**，把可判定的部分判掉。

第 2 条更根本：LLM 擅长从数字里看出模式（它确实独立注意到了 slot 0 命中率
只有 0.0784 这个规则版没直接用的信号），但不擅长核对「某个分支在数据上
是否可达」——后者是程序的活。

### 15.13 前提探针：把可判定的命题交给程序，LLM 诊断器随之从 no-op 变成与规则臂等价（2026-12-23）

§15.12 留下的结构性问题：LLM 诊断器引用数字全对、因果前提却错，
而 `llm_author` 的 prompt 已明确邀请质疑却没人质疑（很可能因为诊断与作者
是同一个模型，让它质疑自己上一轮的输出，它既没动机也没新信息）。

处置取的是 §15.12 末的第 2 条：**把可自动核对的前提交给程序核对**。

#### 机制（`improver/premises.py`）

1. 算出一组**命题**（probe），每条含 id、自然语言陈述、实测值、
   `holds`（True/False/None=分布类事实）、以及**真/假各自意味着什么**、来源。
   数据集探针 9 条（case IR + guidance 缓存），运行期探针 7 条（评测结果）。
2. 探针结果**先喂给诊断器**（prompt 的 `<premises>` 段）。
   给的不只是数字，而是「若成立则某某解释被排除」——诊断器需要的是排除结论，
   只给数字它仍会自己推断，而它推断出的因果链正是出错的地方。
3. issue 必须声明 `depends_on_premises: [probe_id, ...]`。
   声明是从给定清单里**选**，不是发明，因此可机械校验。
4. 任何被声明的前提实测 `holds == False`，或声明了清单里没有的 id
   （= 发明前提，比声明错更严重，因为发明出来的前提无法核对），
   → issue **在花费一代之前被驳回**，并把反证回灌进 prompt 重试。
   留空声明记为 unverifiable，同样不采纳。

规则诊断器也走同一条核对（`RULE_PREMISE_DEPS`）。**两个臂的严格程度必须一致**，
否则对照实验的结论会被这个不对称污染。

#### 实测：同一个模型、同一份数据、同一代，唯一变量是有没有前提

| 臂 | 诊断 issue | 前提核对 | 结果 |
|---|---|---|---|
| LLM 诊断（**无**前提） | `anchor-first-grounding-budget-burn` | 未做 | **no-op**：38 个实质字段 × 100 案与父代逐位相同 |
| 规则诊断 | `over-generation` | 3 条全成立 | accept，f1 0.1874 → **0.3745** |
| LLM 诊断（**有**前提） | `dedup-chains-by-head-to-raise-precision` | 声明 5 条，全成立，**0 次驳回、1 次通过** | accept，f1 0.1874 → **0.3745** |

**两臂互比：38 个实质字段 × 100 案逐位相同，连 `answer_text_len` 都一样**，
即两条独立路径（规则诊断 / 前提校验后的 LLM 诊断，两次独立的 LLM 写码）
收敛到了**行为完全等价**的 Solver。带前提的 LLM 诊断甚至把去重放在
`Certify` **之前**（跳过整个 application，不申请证书），比规则版的建议更省。

三条证伪原错误诊断的前提，全部由程序算出：

| probe id | 实测 | 含义（写进 prompt 的原文） |
|---|---|---|
| `obs_fact_label_equals_goal` | 300 案，mismatch **0** | 「绑定失败退回 root_var→anchor」这条分支**不可达**；任何以『绑定失败』为前提的诊断都不成立 |
| `anchor_is_fact_object` | anchor_is_dst 300 / anchor_is_src **0** | anchor 是 goal condition 的宾语，把 root_var 绑到 anchor 是错的 |
| `single_anchor_per_case` | `{1: 300}` | anchor 外层循环每案只跑一轮，**循环换序不改变任何枚举结果**，此类改动是 no-op |

#### 探针自己犯过的错，以及为什么它比没有校验更危险

前提校验器出错比没有校验**更糟**，因为它带着「已核对」的可信度。
本文件里同一个错犯了两次，形态一致：**把「缺席」读成「另一种取值」**。

- P6 把 255 个 `goal = kInvalidSymbol(-1)` 的被排除案算成「第 2 种 goal condition」，
  报 ❌ 并给出误导含义「缓存需按 condition 分组」。
- P3 把同样这 255 个「0 个 anchor」的案算成 anchor 数分布的一个取值，
  报 ❌ 并给出误导含义「有案例带多个 anchor，循环顺序会影响预算分配」
  ——而实际没有任何案例有 >1 个 anchor。

修法是结构性的而不是逐条打补丁：先算出**参与案例集**
（有有效 goal condition 且有至少一个 anchor），所有数据集探针只在它上面统计，
被排除案单独计数（`excluded_cases_fraction`）。
`test_improver.py` 里把这两条钉成断言：anchor 数分布**不得出现 0 这一档**，
`distinct_valid_goals` 必须是 1 且 `cases_without_goal` 必须是 255。

#### 本轮报告里我自己犯的读数错误（记下来以免重犯）

看到「两臂聚合均值逐位相同」后，我一度用 `gen1_llm_v2/verdict.json` 的
`substantive_fields_differing`（38 个字段不同）宣称「两臂行为不同」。
**那个 verdict 是对 gen0 的比较，不是两臂互比。** 直接跑一次
`compare_generations.py --parent gen1_rules --child gen1_llm_v2` 才得到真相：
两臂逐位相同。教训是：复用一份已存的判定文件之前，先确认它的 parent 是谁。

#### 仍未做

- **诊断与作者仍是同一个模型**（`deepseek-chat`）。前提校验解决了
  「可判定的前提」，但不可判定的因果推断仍无第二双眼睛。
  §10 记的 DGM 做法是 o1 诊断 + Claude 执行。
- 探针清单是**手写的 16 条**，覆盖面有限。新数据集或新 Solver 结构
  会引入新的可判定命题，需要人工补。
- 只跑了一代。多代之后的累积效应（尤其 adaptive overfitting，
  §14 与 rsi-survey.md 都点了这个风险）还没测。

### 15.14 第 2 代是 no-op：诊断对了、改法无效，暴露「真前提也能否证自己的改法」这一盲区（2026-12-23）

谱系 `gen0 → gen1_llm_v2 → gen2`（取 LLM 臂，因为要测的正是「LLM 诊断链
能不能持续爬坡」；`gen1_rules` 与 `gen1_llm_v2` 行为等价，选哪个当父代不影响
结果，但谱系必须单一）。

#### 前提探针在跨代时确实起了作用

gen1 相对 gen0 让两条前提**翻转**，探针如实反映：

| probe | gen0 | gen1 | 翻转后的含义（写进 prompt） |
|---|---|---|---|
| `multiple_chains_per_target` | ✅ True（38/51 案 >1 条链，均值 14.75，最多 84） | ❌ False（`chains_max = 1`，`>1` 条链的案 **0**） | 「每案链数已接近 1，去重与 beam 上限都**没有作用空间**」 |
| `precision_is_the_short_side` | ✅ True（prec 0.1418 / rec 0.4804，比值 0.2952） | ❌ False（prec 0.4020 / rec 0.3562，比值 **1.1284**） | 「precision 不是短板，应查 recall 或 cost 侧」 |

**这正是探针跨代的价值**：它会阻止诊断器把上一代的修法再提一遍
（那现在才是 no-op），并把注意力推向翻转后的新短板（recall）。

#### gen2 的诊断是对的，改法是无效的

诊断 `budget-starved-zero-chain-cases`：10/51 案产出 0 条链且全部
`budget_exhausted=1`、`spent_graph_op=270`（= 搜索预算上限）、
`spent_certificate=0`；recall（0.3562）低于 precision（0.4020），
短板已翻到 recall 一侧，而零链案正是拖累 recall 的来源。

**因果假设经独立实验证实是对的**：把这 10 案单独拿出来、预算放大到
100000（370 倍）重跑，**10/10 全部产出链**，cov 0.650 / f1 0.490
（都高于 gen1 的均值），每案需要 2277–5471 graph_op。
所以成因确实是「预算饿死」，不是「压根没有可用模板」。

提议的改法是「按模板与 observation 的静态匹配度排序，让最可能出结果的模板
先被 Ground」，排序键取两个分量：head 标签与 `observation.facts` 中边标签的
匹配、模板前件标签能在 `observation.facts` 里找到同标签边的数量。

**两个分量在 16 个模板上都是常数**：

1. 全部模板的 head 都是 `discloses`，而 `observation.facts` 里的标签
   恒为 `discloses`（300/300）→ 每个模板都 +1000。
2. 16 个模板的前件是 `depends_on` / `negatively_impacts` / `subject_to` /
   `impacted_by` / `has_stake_in` / `increase` / `introduces` / `face`
   八种关系，与 `observation.facts` 里唯一出现的 `discloses`
   **交集为空** → 每个模板都 +0。

排序键恒定 → 稳定排序保持原序 → **整代 no-op**。
实测：38 个实质字段 × 100 案与父代逐位相同，配对 W/L/T = 0/0/51；
换 seed=11 复测同样 0/0/55（该 seed 不参与选择，只报稳定性）。

#### 暴露的盲区：**一条成立的前提可能恰好否证你的改法**

`all_templates_share_head` 这条前提**已经在探针清单里、实测 ✅ 成立、
而且 gen2 的诊断主动声明依赖了它**（它声明了 11 条前提，全部通过核对，
0 次驳回）。但 `refute()` 只查 `holds == False`，
查不出「这条真前提意味着排序键的第一个分量恒定」。

即：**声明真前提 ≠ 该前提支持你的改动。** 前提校验挡住了「假设了不存在的
失败路径」（gen1_llm 那种），但挡不住「改法依赖某个量彼此不同，
而它其实处处相同」。

#### 补的机制：后置条件（`expected_premise_changes`）

issue 现在必须声明「我的改动生效后，哪几条前提应当翻转」。
它与 `depends_on_premises` 的分工是：后者是**我假设什么为真**（生成前核对），
前者是**我声称会让什么变成真**（评测后核对）。

评测之后重算子代的探针并逐条核对。分数变化与机制生效是两件事，
一个改动可能落在三类里：

| | 机制生效 | 分数 | 由谁抓 |
|---|---|---|---|
| (a) | 是 | 变好 | 真正的改进，accept |
| (b) | 否 | 没变 | `is_no_op`（§15.12） |
| (c) | 否 | **却因别的原因变了** | **只有后置条件能抓** |

(c) 最危险：它会把改进归因到错误的改动上，谱系里留下一条假因果，
而下一代会在错误的基础上继续爬。`is_no_op` 抓不到 (c)。
因此机制未确认而聚合更优时，判定降级为 `reject(mechanism_not_confirmed)`。

正负验证都做了：
- gen1（去重）声明的两条后置条件 `multiple_chains_per_target → False`、
  `precision_is_the_short_side → False`，在其结果上**全部确认** ✅
- gen2 声明的 `has_zero_chain_cases → False`，在其结果上**未确认**
  （实测仍为 True，10 案零链）❌

规则臂同样要声明后置条件（`RULE_EXPECTED_CHANGES`），
两臂严格程度必须一致，否则对照结论被不对称污染。

#### 谱系现状

| | f1 | cov | prec | rec | 链数 | 零链 | 判定 |
|---|---|---|---|---|---|---|---|
| gen0 | 0.1874 | 0.5801 | 0.1418 | 0.4804 | 752 | 10 | （无父代） |
| gen1_llm | 0.1874 | 0.5801 | 0.1418 | 0.4804 | 752 | 10 | reject（`no_op_change`） |
| **gen1_llm_v2** | **0.3745** | 0.5147 | 0.4020 | 0.3562 | 41 | 10 | **accept**（`fitness_better`） |
| gen1_rules | 0.3745 | 0.5147 | 0.4020 | 0.3562 | 41 | 10 | accept（与 gen1_llm_v2 行为等价） |
| gen2 | 0.3745 | 0.5147 | 0.4020 | 0.3562 | 41 | 10 | reject（`no_op_change`，机制未确认） |

现役仍是 **gen1**（f1 0.3745）。两代里一代有效、两代 no-op。

#### 仍未做

- 后置条件只能核对**探针清单里已有**的命题。gen2 真正的失效原因
  （排序键在 16 个模板上恒定）没有对应探针，因此是被 no-op 检测抓到的，
  不是被后置条件抓到的。要提前抓住它，需要一条
  「改动所依赖的区分键是否真的能区分」类探针——而那依赖对改法本身的理解，
  难以通用化。
- 诊断与作者仍是同一个模型。
- 只跑到第 2 代，多代累积效应与 adaptive overfitting 仍未测。

### 15.15 第 3 代：诊断对了、改法类别不可行——预算总额比一次有效 Ground 少 8.4 倍（2026-12-23）

谱系 `gen0 → gen1_llm_v2 → gen2（no-op）→ gen3`。第 3 代**不是 no-op**
（行为确实变了），但让分数变差，判 `reject(aggregate_not_better)`。

#### 为 gen3 补的两条探针

第 2 代 no-op 的原因有两半，各对应一条新探针：

**一、`schema_exposes_per_relation_counts`**（静态扫 `solver_api.h` 的
SchemaView 声明）。实测 SchemaView 只有 `edge_types()` 与全局 `edge_count()`，
**没有按关系的边计数**。所以 gen2 提议的「按关系频次排序模板」在运行期
**根本无从计算**——即使排序键不恒定也实现不了。

用静态扫描而不是写死一个布尔值：SchemaView 是窄腰的一部分，
将来若加了按关系的访问器，这条探针必须自动跟着翻转，
否则它会继续告诉诊断器「排序类改动不可行」而那时已经可行。
**写死常量的探针是谎言的温床——它带着「已核对」的可信度。**

**二、`zero_chain_cases_recover_with_budget`**（需要一次放大预算的重跑）。
零链案有两种成因、处置相反：(i) 预算饿死（能出结果的模板排不到）→
调预算分配；(ii) 压根没有可用模板 → 调提议侧。**只看原预算下的输出分不出这两者**：
两者都表现为 `chains=0` 且 `budget_exhausted=1`（(ii) 也会把预算烧在徒劳的枚举上）。
因此必须做实验：把零链案单独拿出、预算放大 370 倍重跑。
实测 **10/10 全部产出链**（cov 0.650 / f1 0.490，都高于 gen1 均值），
每案需 2277–5471 graph_op → 成因是 (i)。

#### gen3 的诊断质量明显提高了

新诊断 `per-template-ground-budget-cap` 声明 5 条前提全部通过、0 次驳回，
而且它的 `non_no_op_argument` **直接回应了 gen2 的失败模式**：

> 区分键是『模板在 rules 中的序号』与『该模板单次 Ground 已消耗的 graph_op』，
> 两者都不是常数：rules 有 16 个模板（`all_templates_share_head` 只说明
> head 相同，**不说明模板相同**）……这不依赖任何按关系频次的访问器
> （`schema_exposes_per_relation_counts` 为 ❌，本改动不碰它）。

即它正确区分了「head 相同」与「模板相同」（gen2 混淆的正是这一点），
并主动避开了那个不可得的访问器。`non_no_op_argument` 这个必填项起了作用。

#### 但改法类别整体不可行

实测（n=100 seed=3，51 案可评分）：

| | gen1_llm_v2 | gen3 |
|---|---|---|
| path_f1 | **0.3745** | 0.3255 |
| entity_coverage | 0.5147 | 0.4493 |
| path_precision | 0.4020 | 0.3529 |
| 链数合计 | 41 | 36 |
| **零链案** | 10 | **15** |
| `spent_graph_op` 合计 | 10609 | **10609**（逐位相同） |
| 配对 W/L/T | — | **0 / 5 / 46** |

原来的 10 个零链案**一个都没救回来**，反而弄坏了 5 个原本正常的案
（67 / 343 / 398 / 426 / 431：各 1 条链 f1 0.5000 → 0 条链 f1 0.0000）。
两代的 `spent_graph_op` 合计逐位相同——预算本来就被花光，改的只是花在谁身上。

**根因是算术**：搜索预算 = 300 × (1 − 0.1) = **270**。
按模板数递增、在放大预算下重跑那 10 个零链案，量出累积成本曲线：

| 模板数 | 链数合计 | graph_op 合计 | 增量 |
|---|---|---|---|
| 1 | 0 | 10 | 10 |
| **2** | **9534** | 9544 | **9534** |
| 3 | 9602 | 9614 | 70 |
| 4 | 18568 | 18580 | 8966 |

第 1 个模板几乎不花钱（每案 1）且出不来东西；**第 2 个模板就能出链**，
单独需要约 **953.4 graph_op/案**（增量 9534 / 10 案）。
而搜索预算只有 270 —— **缺口 3.53 倍**。即使把全部预算给那一个模板也跑不完。

于是每个模板分到的额度（270/16 ≈ 17）远低于任何一次有效 Ground 所需，
连原本能出结果的模板也被 cap 截断——那就是被弄坏的 5 个案。

**结论：在预算额度不变的前提下，任何重分配策略都救不回零链案。**
不是策略选得不好，是总额不够。而预算额度属 **Instance 声明**
（Improver 与 Solver 都不可写，见 §3 的「为什么 Instance 声明不可由
Improver 生成」），所以提额度是**人的决定**，不是演化能解决的。

#### 这条探针第一版的口径是错的（结论碰巧对，推导不对）

第一版拿「一次完整跑（全部 16 个模板都 Ground）的案级总消耗」当
「单个有效 Ground 的最小需求」，报出 2277–5471、缺口 **8.43 倍**。
**那是上界不是下界**：案级总量里含全部不产出模板的开销。
用上界判「够不够」会把缺口算大——本例结论碰巧仍成立（953 > 270），
但若真实需求低于预算，这条探针会给出**相反的错误结论**，
而它带着「已核对」的可信度。

修法：优先用**单模板递增扫描**定位「链数首次 > 0 的那个 k」，
取其 graph_op 增量除以案数作为判定依据（`verdict_basis` 字段明示用了哪个口径）；
案级总量仍一并报出，但标明是上界、不作判据。缺扫描数据时退回上界口径
并显式说明「这会高估缺口」，`needed_per_template` 留 None 而不编一个数。

后置条件核对如实报了未确认：`zero_chain_cases_exhaust_budget`
期望 False、实测 True。（`budget_binds` 期望 True、实测 True，符合预期。）

#### 由此新增的第三条探针

**`budget_sufficient_for_productive_ground`**：比较搜索预算与**单个**最便宜的
有效模板所需量（由单模板递增扫描测出，见上）。本例 `holds = False`、
缺口 **3.53 倍**（953.4 需 vs 270 有），`if_false` 明确写
「**不要再提重分配类的改动**」并指出提额度是人的决定。
这条探针若在 gen3 之前存在，就能在花费一代之前拦下它。

它是「零链案能否被救」这个问题的**第二层**：
`zero_chain_cases_recover_with_budget` 回答「是不是预算问题」，
本条回答「在**当前额度下**预算问题可不可解」。两条都需要那次放大重跑的数据。

#### 谱系现状（现役仍是 gen1_llm_v2）

| | f1 | cov | prec | 链数 | 零链 | 判定 |
|---|---|---|---|---|---|---|
| gen0 | 0.1874 | 0.5801 | 0.1418 | 752 | 10 | （无父代） |
| gen1_llm | 0.1874 | 0.5801 | 0.1418 | 752 | 10 | reject（`no_op_change`） |
| **gen1_llm_v2** | **0.3745** | 0.5147 | 0.4020 | 41 | 10 | **accept** ← 现役 |
| gen1_rules | 0.3745 | 0.5147 | 0.4020 | 41 | 10 | accept（与 gen1_llm_v2 等价） |
| gen2 | 0.3745 | 0.5147 | 0.4020 | 41 | 10 | reject（`no_op_change`，机制未确认） |
| gen3 | 0.3255 | 0.4493 | 0.3529 | 36 | 15 | reject（`aggregate_not_better`，机制未确认） |

**三次生成里一次有效、两次失败，且两次失败的原因不同**：
gen2 是「排序键恒定 + 键无从计算」（no-op），
gen3 是「总额不足使整个改法类别不可行」（变差）。
两次都被机制抓住了，且各自催生了一条新探针。

#### 一个必须记下的方法论要点

**诊断正确 ≠ 改法可行。** gen3 的因果假设经独立实验证实是对的，
`non_no_op_argument` 也答得漂亮，但改法类别整体不可行。
前提探针能挡住「假设了不存在的失败路径」（gen1_llm）与
「区分键恒定」（gen2），挡不住「总额不足」——那需要一条**定量**的
可行性探针（所需量 vs 可用量），而不只是定性的可达性判断。
现在探针清单里两类都有了。

#### 仍未做

- 预算额度是否该提高是**人的决定**，本轮没有自行改动。
  若维持 270，则零链案（10/51 ≈ 20%）在当前配置下不可达，
  recall 的上限被它钉住。
- 诊断与作者仍是同一个模型。
- 只跑到第 3 代，多代累积效应与 adaptive overfitting 仍未测。

### 15.16 预算额度 300 → 1500（Instance 声明变更），第 4 代恢复爬坡，并暴露后置条件的粒度缺陷（2026-12-23）

#### 一、Instance 声明变更：预算额度 300 → 1500（§11.1 人工审计）

§15.15 末尾留下的待人决定项，用户批准提额。这是 **Instance 声明**变更
（预算额度属 Instance，Improver 与 Solver 都不可写，见 §3），
因此走 §11.1 的人工审计路径并记录在此。

依据是 §15.15 修正后的口径：搜索预算 = limit × (1 − B_s 比例 0.1)，
原 300 → 搜索 270；单模板递增扫描实测**单个最便宜的有效模板**需
953.4 graph_op/案，缺口 3.53 倍，于是 20%（10/51）的案结构性不可达、
`path_recall` 上限被钉死在 0.3562。

新额度 **1500**（搜索 1350），三个分量（graph_op / certificate /
predicate_eval）**同比例放大 5×**，以保持预算**剖面**不变——
只改尺度、不改相对约束，这样分差仍可归因到策略。

实测效果（n=100 seed=3，51 案可评分，同一份 gen1 的 `.so`）：

| | 额度 300（搜索 270） | 额度 1500（搜索 1350） |
|---|---|---|
| 零链案 | 10 | **0** |
| path_f1 | 0.3745 | **0.4706**（+25.7%） |
| entity_coverage | 0.5147 | 0.6422 |
| path_precision | 0.4020 | 0.5000 |
| path_recall | 0.3562 | 0.4510 |
| mean cost | 219.1 | 1004.6 |

**四个分量全部上升**，说明提额解锁的是真实空间，不是放宽标准。
但 1350 仍然咬住（37/51 案耗尽），所以它不是「取消约束」。

⚠ **提额后所有 cost 数字与 300 时代的不可比**（gen1 的 cost 219 → 1005）。
G1 / G2 / G3 与 `eval/baselines/v0_offline_2026-12-22.md` 全部在 300 下测，
须在新额度下重测；`run_select.py` 与 `run_g1.py` 的默认值已同步改为 1500。

#### 二、提额顺带强验证了 §15.9 的改序决定

同一预算下四个候选：

| 臂 | f1 | cov | prec | rec | 链数 |
|---|---|---|---|---|---|
| gen0（不去重） | **0.0902** | **0.7255** | 0.0665 | 0.5752 | **27206** |
| gen1_llm_v2（去重） | **0.4706** | 0.6422 | 0.5000 | 0.4510 | 51 |
| gen3（单次 cap） | 0.4510 | 0.6160 | 0.4804 | 0.4314 | 49 |

预算放大后 gen0 产出 **27206 条链**、`entity_coverage` 冲到 **0.7255（全场最高）**，
但 precision 崩到 0.0665、f1 只有 0.0902。
**若主键仍是 `entity_coverage`，这个不去重的退化解会排第一**；
`path_f1` 优先正确地把它压到最后。
这是 §15.9 那次改序到目前为止最强的一次实证支持——
在旧额度下 gen0 的 coverage 优势只有 0.58 vs 0.51，
提额后拉开到 0.73 vs 0.64，退化方向被放大得更清楚。

#### 三、第 4 代：恢复爬坡，且是一次 Pareto 改进

前提核对连续驳回 2 次（诊断声明了 `schema_exposes_per_relation_counts`、
`multiple_chains_per_target`、`has_zero_chain_cases` 这些**已证伪**的前提）、
JSON 解析失败 1 次，**第 4 次**才产出合格 issue `budget-starved-single-hop-grounding`。
驳回-重试回路在起作用，且新诊断正确引用了 `recall_structural_ceiling = 0.838`
作为预测上界。

改动：把模板循环里的 `if (search_budget_exhausted()) break;` 换成
「剩余额度不足一个模板的最小有效 Ground 成本（≈953）时**跳过该模板**、
继续试后面的」，而不是终止整个循环。

实测（额度 1500，与 gen1 同口径）：

| | gen1@1500 | gen4@1500 |
|---|---|---|
| path_f1 / cov / prec / rec | 0.4706 / 0.6422 / 0.5000 / 0.4510 | **逐位相同** |
| 链数 / slot_matched | 51 / 相同 | **逐位相同** |
| mean cost | 1004.6 | **769.5（−23.4%）** |
| `spent_graph_op` 合计 | 50569 | **38643（−23.6%）** |
| `budget_exhausted` | 37/51 | **10/51** |
| 配对 W/L/T | — | **27 / 0 / 24** |

**同样的答案，少花 23% 的预算**——一次真正的 Pareto 改进。
seed=11 复测同样 accept（Δcost −162.1，W/L/T = 23/0/32）。

#### 四、由此暴露：后置条件的**布尔粒度**会误拒真改进

gen4 的**第一次**判定是 `reject(mechanism_not_confirmed)`，而它是错的。

诊断的**文字**预测是「budget_exhausted 从 37/51 降至约 15~20」，
但它声明的**后置条件**是 `budget_binds → False`（即降到 0）。
实际降到 10/51：机制完全按文字发生了，布尔条件却没翻转，
于是一次 Pareto 改进被判成「声称的机制没发生」。

根因是 §15.14 引入后置条件时只支持布尔翻转，而**「下降但不翻转」
这类预测用布尔表达不了**。这不是个例：多数改动的预期是「某个量朝某方向
移动多少」，而不是「某条命题的真假翻转」。

修法：后置条件支持两种形式——

```json
{"id": "...", "expected_holds": false}                                  // 布尔翻转
{"id": "...", "expected": {"field": "exhausted", "op": "<=", "value": 25}} // 定量阈值
```

定量形式断言探针 `value` 里的某个数值字段跨过阈值，
因此**分布类探针（holds=None）也能当定量后置条件**（布尔形式仍拒绝它们）。
prompt 里明确要求**优先用定量**，并把 gen4 这次误拒作为反例写进去。
`validate_issue` 两种形式都校验（未知比较符、缺 field、缺 id 一律不合格）；
`test_improver.py` 有 8 条断言钉住，含「同一改动、布尔形式判未确认而
定量形式判确认」这条直接复现误拒的回归用例。

gen4 的最终判定用修正后的定量条件重算，`accept(fitness_better)`，
机制确认（`exhausted` 实测 10 ≤ 25）。**修正记录在
`eval/lineage/gen4/diagnosis_used.json` 的 `post_condition_correction_note`**：
改的是后置条件的**表达粒度**，不是诊断的因果内容——这条区分必须留痕，
否则将来看不出这一次 accept 是人工调整过判定标准的结果。

#### 五、新增的两条探针（让清单不只说「什么不可行」）

提额后重诊断时 LLM 连续 3 次提议被证伪的前提，根因是**探针清单只会说
「什么不可行」，不会指「哪里还有空间」**：`has_zero_chain_cases`、
`multiple_chains_per_target`、`precision_is_the_short_side` 三条「问题探针」
全部翻成 False 之后，清单里没有任何一条指出新的短板在哪。补两条：

1. **`recall_is_the_short_side`**（`precision_is_the_short_side` 的镜像）。
   短板会随改动翻转（gen0→gen1 从 precision 侧翻到 recall 侧），
   只有一条的话翻转之后诊断器就瞎了。
2. **`template_depth_can_cover_golden_path`**。一条单 motif 链派生的三元组
   = head + 全部正前件；本数据集 16 个模板都只派生 **2** 个三元组，
   而 golden 有 184 案 2 跳、**116 案 3 跳**，于是那 116 案的 recall
   有结构性上限 2/3，**加权上限 0.838**。含义里明确写：调预算/排序/去重
   都突破不了它，唯一出路是**多跳链组装**（contract.md §7 列的可演化面）。
   这条给出的是「天花板在哪」，而不是「哪里错了」——
   前者才是诊断器在已知问题修完之后需要的东西。

#### 谱系现状（现役 = gen4）

| | 额度 | f1 | cov | prec | cost | 链数 | 零链 | 判定 |
|---|---|---|---|---|---|---|---|---|
| gen0 | 300 | 0.1874 | 0.5801 | 0.1418 | 270.9 | 752 | 10 | （无父代） |
| gen1_llm | 300 | 0.1874 | 0.5801 | 0.1418 | 270.9 | 752 | 10 | reject（no_op） |
| gen1_llm_v2 | 300 | 0.3745 | 0.5147 | 0.4020 | 219.1 | 41 | 10 | accept |
| gen1_rules | 300 | 0.3745 | 0.5147 | 0.4020 | 219.1 | 41 | 10 | accept（等价） |
| gen2 | 300 | 0.3745 | 0.5147 | 0.4020 | 219.1 | 41 | 10 | reject（no_op） |
| gen3 | 300 | 0.3255 | 0.4493 | 0.3529 | 218.7 | 36 | 15 | reject（变差） |
| gen1_llm_v2 | **1500** | 0.4706 | 0.6422 | 0.5000 | 1004.6 | 51 | 0 | （提额后重测的参照） |
| **gen4** | **1500** | **0.4706** | **0.6422** | **0.5000** | **769.5** | 51 | 0 | **accept** ← 现役 |

跨额度不可比，故 gen1_llm_v2 列了两次。四次生成两次有效（gen1_llm_v2、gen4）、
两次 no-op（gen1_llm、gen2）、一次变差（gen3）。

#### 六、三道门槛在新额度下重测

**G1 通过，且比旧额度下更强**（测 `path_f1`，7 变体 × 5 seed × 3 个子集尺寸）：

| 子集 n | V_b/V_w | **排除负对照** | 额度 300 时（排除负对照） |
|---|---|---|---|
| 40 | 203.21 | **130.35** | 55.21 |
| 100 | 882.41 | **615.13** | 90.65 |
| 200 | 1295.86 | **902.05** | 215.99 |

三种病因仍全部排除：各变体 `path_f1` 均值最大 0.4678（远未接近 1）、
**7/7 个变体动作剖面互不相同**、逐案分布未退化。
负对照 `no_guidance` 在全部 105 个 run 上恒为 0。

提额后**变体间的差距被放大**（n=200 的 mean `path_f1`）：

| 变体 | mean path_f1 |
|---|---|
| `beam1` / `dedup` | **0.4660** |
| `beam4` | 0.3117 |
| `first_template` | 0.1872 |
| `all`（不去重） | **0.1201** |
| `first3_templates` | 0.1015 |
| `no_guidance` | 0.0000 |

`all` 与去重变体的差距从旧额度下的小幅拉开到 **3.9 倍**——
预算放大让过生成的代价充分显形。这也再次印证 §15.9 的改序：
`all` 的 `entity_coverage` 仍是最高的，若主键是它就会排第一。

**G3 通过**：`tested = true`、`blocked_by_gate = false`、
原因 `aggregate_not_better`，配对 **W/L/T = 2/56/0**。
旧额度下是 9/49/0——负对照赢的案从 9 降到 2，
因为提额后现役在更多案上真出了结果，「双方都零产出、只比 cost」的案变少了。
即**提额让 G3 的通过余量变大**（§15.10 指出过 G3 的余量取决于现役有多强）。

**G2 仍不可判**，理由与 §15.8 相同（缺 LLM 臂；144 个格点的空间可穷尽）。
新额度下的两臂结果见 `eval/g2/*_budget1500.md`。

报告归档：`eval/g1/README.md` 是索引，`report_budget300.md` 与
`report_budget1500.md` 两份都保留——300 那份被 §15.6 / §15.13 引用，
且跨额度的 cost 不可比，删掉会让那些引用失去可核对的依据。

#### 仍未做

- recall 的结构上限 **0.838** 需要**多跳链组装**才能突破，Solver 侧还没实现。
  这是新探针 `template_depth_can_cover_golden_path` 指出的唯一出路，
  也是当前最大的已知空间（recall 0.4510 → 上限 0.838）。
- 诊断与作者仍是同一个模型。
- adaptive overfitting 仍未测（val 上连跑多代，S3 只评过一次）。
- 额度 1500 下仍有 10/51 案耗尽预算；是否再提是另一个 Instance 声明决定，
  但零链案已归零，故不再是「结构性不可达」，只是「余量不足」。

### 15.17 G2 的两半终于齐了：随机臂当前严格优于 LLM 臂，但这个比较不公平（2026-12-23）

LLM_author 落地（§15.11）与谱系跑到第 4 代（§15.16）之后，G2 判据要求的
「随机臂 vs LLM 臂」比较第一次可以做了。`analyze_g2.py` 加了
`--llm-arm-results`，**强制同口径**（同一 val 池、同一 seed、同一预算额度）：
谱系各代的 `record.json` 是在不同口径下评的（gen0–gen3 在额度 300，
gen4 在 1500 但用 seed=3 的全量抽样），直接拿它们的数字与随机臂比会得到假结论。

#### 实测（额度 1500，val 池 n=100 seed=0，58 案可评分）

| 个体 | path_f1 | entity_coverage | mean cost |
|---|---|---|---|
| 随机臂最终现役 `g1_t16_b1_d1` | 0.4483 | 0.6034 | **132** |
| LLM 臂 `gen4`（走了 4 代） | 0.4483 | 0.6034 | 611 |
| 共同起点 `all` | 0.1177 | 0.7184 | 1676 |

**随机臂在 fitness 字典序下严格优于 LLM 臂**：前两键逐位相同，
第三键便宜 **4.6 倍**；以 gen4 为父、旋钮最优为子跑 `compare_generations`，
判定是 `accept(fitness_better)`，配对 **W/L/T = 51/0/7**。
底层差异：`spent_graph_op` 7246 vs 34633（4.8×）、墙钟 45 ms vs 305 ms（6.8×），
而链数与证书数逐位相同（56 / 56）——**同样的产出，随机臂只花了 1/5 的搜索**。

**等预算对照也成立**：随机臂在**第 2 个候选**（index 1）就找到了那个点，
而 LLM 臂走了 4 代。所以不是「随机臂试了 144 次才赢 4 代」。

随机臂的整体表现（额度 1500）：起点 f1 0.1177 → 终点 0.4483
（**+281%**，旧额度下只有 +102%），拿到可用增益的 **100%**，
穷举臂的空间最优与它逐位相同；Gate C **40/40 通过**（比例 0.9661–0.9999）。

#### 但这个结论**不能推广**

144 个旋钮格点是**人手设计**的（`PolicySolver` 的四个字段），
其中 `beam_cap` 这个旋钮**字面编码了「拿到一条认证链就停止探索」**，
而那正是本任务上的最优策略。也就是说，**答案被预先编进了搜索空间**。

所以这不是「随机 vs LLM」的公平对照，而是
「在一个被人设计成含正确答案的空间里随机搜」vs「在代码空间里由 LLM 搜」。

**正确的读法**：LLM 臂走了 4 代**从未提出过**「拿到一条就停」这个策略，
而它就在旋钮空间里躺着。gen1 的改动是「按 head 去重」（仍继续 Ground 全部模板），
gen4 的改动是「预算不足时跳过模板」（仍尽量多试）——
两代都在优化「怎么处理已经找到的东西」，没有一代想到「找到了就别再找了」。

这说明当前诊断链有个盲区：**没有任何探针指向「已经拿到答案后还在继续花钱」**。
20 条探针里有 6 条是 ❌（都在说「什么不可行」），但没有一条在问
「你有没有在为已完成的目标继续付钱」。这是诊断器的覆盖面问题，
不是 LLM 的能力上限。

#### 要得到可推广的 G2 结论，需要两件事

1. 让 LLM 臂搜一个**不是被设计成含正确答案**的空间——即真正的代码空间：
   新增推理机制（多跳链组装、objection 构造、Q⁺/Q⁻ 切分），
   而不是调已有的四个旋钮。
2. 两臂的**评测预算相等**。当前随机臂评了 144 个候选、LLM 臂 4 代，
   等预算对照（各 4 次）我单独算过，随机臂仍占优；
   但正式判定需要在同一预算下重跑两臂。

#### 报告归档

`eval/g2/README.md` 是索引；额度 300 与 1500 的报告都保留
（`report_budget300.md` / `report_budget1500.md` 及各自的两臂明细），
因为 §15.8 引用了 300 那份的数字，且跨额度的 cost 不可比。

---

### 15.18 补上「目标达成后还在花钱吗」这条探针，LLM 臂一代追平旋钮最优（2026-12-23）

§15.17 末尾指出了诊断链的盲区：**20 条探针没有一条在问「你已经拿到答案了，
为什么还在付钱」**。gen4 把 74% 的搜索预算花在首张证书之后
（`graph_op` 首证时 9919、首证后 28724），而诊断器看不见这笔浪费——
它只有 `budget_binds`、`zero_chain_cases` 这些**产出侧**探针，
没有一条看**花费的时间结构**。于是 LLM 臂走了 4 代，从未提出「拿到一条就停」，
而这个策略就躺在旋钮空间的 `beam_cap=1` 里。

#### 一、Kernel 先提供事实：首证时刻的账本快照

探针要判「目标达成后还在花钱」，前提是知道**目标何时达成**、
**达成时已经花了多少**。账本只记总量，「花了多少」与「花在拿到结果之前还是
之后」不可区分。所以这是 Kernel 侧的能力缺口，先在 `KernelRuntime::Certify`
里补：当一张证书**首次**被认证通过、且 `predicate_eval` 那笔费用已扣之后，
把账本的逐分量消耗快照进 `spent_at_first_certificate[]`。

快照必须在 Charge **之后**取，否则少算本次证书自己的谓词求值，
「首证之后的花费」会被系统性多算一笔（`harness_test` 用 `kPredicateEval`
钉死了这条：首证快照里的谓词求值必须非零）。`RunResult` 据此算出
`post_first_cert_spend_fraction =（Σ非wall分量 − Σ首证快照）/ Σ分量`，
分量组成刻意与 fitness 的 cost 键一致（同样排除 `kWall`），
否则两个口径会打架：cost 键说「这个个体便宜」而本比例说「它浪费」。

#### 二、探针把「占比高」与「每案只留一条链」合起来才判浪费

`spends_after_goal_achieved`（`improver/premises.py`）不只看占比：
高占比本身不一定是浪费——多 anchor、多目标的 Solver 本就该在首个成功之后
继续花钱。所以判据是**两条合取**：`mean_post_first_cert_fraction > 0.5`
**且** `chains_mean ≤ 1.0`（每案只留一条链，说明首证之后的花费没换来产出）。

这条探针立刻能分开两个此前不可区分的个体：旋钮 `beam_cap=1` 与谱系 gen4
的 f1/cov/链数/证书数/首证时 graph_op **全部逐位相同**（都是 9919），
差别全在首证之后——`beam_cap=1` 是 0（拿到就停），gen4 是 28724（白烧）。
探针给 `beam_cap=1` 判 `holds=False`（占比 0.0846，不浪费）、
给 gen4 判 `holds=True`（占比 0.74，浪费）。**这是 gen4 的 fitness 与
旋钮最优逐位相同、却严格更差的唯一可观测证据**，此前任何指标都分不开它们。

#### 三、第 5 代：诊断器一次命中

把这条探针喂给诊断器，它对 gen4 产出的 issue 是
`stop-grounding-after-first-certified-chain`，**attempts=1、refutations=0、
parse_errors=0**（对比 gen4 的 4 次/2 驳回、gen1/gen2 的 no-op）。
它声明的前提含 `spends_after_goal_achieved`，后置条件是定量的
`mean_post_first_cert_fraction ≤ 0.1` 与 `exhausted ≤ 2`，
non_no_op_argument 直接引用了探针数字（首证后 74%、9919 vs 28724）。
LLM_author 照它在模板循环里加了一句 `if (anchor_certified) break;`，
Gate A/0/precheck 全过，无重试。

评测（额度 1500、seed 3、同 gen4 口径）：

| 指标 | gen4 | gen5 | 变化 |
|---|---|---|---|
| path_f1 / entity_coverage | 0.4706 / 0.6422 | 0.4706 / 0.6422 | 逐位相同 |
| mean cost | 769.5 | **202.1** | **−73.7%** |
| spent_graph_op（总） | 38643 | **9919** | −74.3% |
| budget_exhausted | 10/51 | **0/51** | 清零 |
| post_first_cert_fraction | 0.74 | **0.0846** | 浪费消除 |

判定 `accept(fitness_better)`，配对 **W/L/T = 41/0/10**，机制后置条件
**全部确认**（占比 0.0846 ≤ 0.1 ✓、耗尽 0 ≤ 2 ✓）。seed 11 稳定性同样
`accept`（Δcost −403.7、W45/L0/T10），不是 val 过拟合。
这是比 gen4（−23.4%）大得多的 Pareto 改进。

#### 四、gen5 与旋钮最优**逐案逐字段完全相同**

把 gen5 与 G2 旋钮空间的最优点 `beam_cap=1,dedup_by_head=1` 在同池同预算下
逐案核对：**51 案 × 8 字段，0 处不一致**（cost 都是 202.08、graph_op 都是
194.5、post_first_cert_fraction 都是 0.0846）。机制不同（gen5 是「首证后
break 模板循环」，旋钮是「beam 压到 1 + head 去重」）但**行为等价**——
因为 `all_templates_share_head` 下首证之后所有模板产出的 head 三元组都会被
去重丢弃，提前 break 与把 beam 压到 1 产出相同。

**这闭合了 §15.17 的差距**：LLM 臂追平了旋钮最优。但必须诚实标注——
它**追平、未超出**。超出旋钮空间需要多跳链组装（recall 结构天花板 0.838、
当前 0.4510），那是四个旋钮够不到的方向。所以 §15.17 的结论要修正为：
「随机臂严格优于 LLM 臂」是**探针盲区**造成的，补上盲区后 LLM 臂一代追平；
但「旋钮空间被人为设计成含正确答案」这个不公平性**依然成立**，
可推广的 G2 结论仍需让 LLM 臂搜真正的代码空间（新推理机制，而非调旋钮）。

#### 五、顺带修了 Gate C 对高效 Solver 的误判

gen5 把 `total_wall` 压到 ~15μs，harness 的 per-case `gate_c_pass` 用纯比值
（`|1−ratio| ≤ 5%`）把 **15/51 案误判失败**——未记账绝对量只有 0.001~0.002ms，
是计时固定开销（clock 分辨率、首尾未被 `AccountSolverGap` 覆盖的缝隙）在极小
总量上的占比放大，不是归因错误。`run_select.py` 的聚合 Gate C 早有绝对下限
`GATE_C_MIN_UNACCOUNTED_MS=1.0`（「未记账 < 1ms，无可藏成本」），但 harness
的逐案列没有，两处口径不一致。

修法：把下限提为 Kernel 常量 `kGateCMinUnaccountedMs`（`harness_api.h`，
与 `kGateCTolerance` 并列，同属闸门定义、改它须走 §11.1），gate_c 判定抽成
`EvaluateGateC` 纯函数，`gate_c_pass = 比例在容差内 OR（未记账非负且 < 下限）`。
抽纯函数是为了**确定性地测边界**——真实墙钟落在哪个区间由机器负载决定，
内联在 `RunOnce` 里时那条下限分支根本测不到。加了 9 条边界断言并做负向核对
（去掉下限则「下限分支」断言变红）。**Gate C 要抓的是「成本挪进不计费桶」，
不是「Solver 跑得太快」**；没有这条下限，每个高效 Solver 都会被误判，
恰好惩罚 RSI 应当奖励的方向。修正后 gen4/gen5 的 `gate_c_pass` 均 51/51 全过，
`gate_c_pass` 不再出现在代际比较的实质字段差异里。

契约 pin 仍 25 项全绿，断言总数 **895**（harness_test 因首证快照 + EvaluateGateC
边界从 90 增至 106）。现役更新为 **gen5**。

---

### 15.19 第 6 代攻 recall 天花板：多跳链组装方向对、机制语法对，但贪心延伸语义无效被拒（2026-12-23）

§15.18 末尾留下「gen5 追平旋钮最优但**未超出**，超出需要多跳链组装」。第 6 代
就试这个方向。诊断器对 gen5 跑出来（attempts=2、refutations=1：首次 issue 声明
`template_depth_can_cover_golden_path` 为前提被探针证伪——单跳模板每 motif 最多
派生 2 三元组、盖不住 116/300 的 3 跳 golden——驳回后第 2 次改为多跳组装），
issue 是 `multi-hop-chain-assembly-for-3hop-golden-paths`，non_no_op_argument 用
「链跳数」作区分键（chain.steps 恒为 1 vs golden 有 116 个 3 跳案），扎实。

LLM_author 一次编译通过（Gate A/0 全过、无重试），产出 284 行（gen5 是 206 行）。
实现是真多跳、不是幻觉：`BindChainExtension` 把上一跳 head 的 `var_dst` 绑成
下一跳 head 的 `var_src`（path 组合 edge1.dst→edge2.src），下一跳的
`derived_premises` 引用上一跳证书（provenance 正确链接），hop 循环上限
`kMaxChainHops=3`，每跳前有预算守卫（`remaining < kMinGroundCostGraphOp=953.4`
则停），并保留了 gen5 的首证后 break。

#### 实测（额度 1500、seed 3、同 gen5 口径）：reject

| 指标 | gen5 | gen6 | 变化 |
|---|---|---|---|
| path_f1 | 0.4706 | **0.4147** | −0.0559 |
| path_precision | 0.5000 | **0.4069** | 腰斩 |
| path_recall | 0.4510 | 0.4510 | **纹丝不动** |
| mean cost | 202.1 | 221.3 | +19.2 |
| chains（链数） | 1.0 | 1.0 | 不变 |

判定 `reject(aggregate_not_better)`，配对 **0 胜 / 41 负 / 10 平**，机制后置条件
`template_depth_can_cover_golden_path` 与 `multiple_chains_per_target` **双双未确认**
（实测仍 False）。多跳**确实触发了**（19/51 案产出 3 跳链、追加了证书与派生
三元组），但 recall 不升、precision 腰斩、cost 上升。

#### 两根因，同源

逐案核对 19 个多跳案：`slots_matched` gen5=41 → gen6=41（**没盖住任何新 golden
槽**），precision 0.500 → 0.250。

1. **过度延伸**：19 个多跳案里 **13 个其实是 2 跳 golden**（slots_total=3）。
   贪心 hop 循环只要预算够就硬伸到 3 跳，第 3 跳的派生三元组必然不在 2 跳
   golden 路径上 → 每案多 2 个非 golden 三元组 → precision 腰斩。机制缺一个
   「该停在第几跳」的判据，而 golden 深度对 Solver 不可见（R3），不能直接用它停。
2. **中间实体选错**：即便 6 个真 3 跳 golden 案，`BindChainExtension` 绑定后
   贪心取再 Ground 的**第一个** `kLocallyChecked` application，而不是 golden 的
   中间实体 → 第 2/3 跳盖住的不是 golden 路径 → recall 不动。

两根因同源：**贪心链接，既无停止判据、也不对中间候选做搜索**。诊断假设
「把 head 当前提再 Ground 就能盖住 3 跳 golden」，但找到**对的** 3 跳路径需要
在中间实体上搜索（beam）、并按覆盖/预算决定停在哪一跳——贪心首扩展两者都没有。
**recall 天花板（0.838）比诊断假设的更难**：不是「单跳够不到 3 跳」，而是
「够到 3 跳要搜对中间实体」。

#### 这一次失败的价值

RSI 循环按设计正确工作：诊断指对了方向、作者实现了语法正确的机制（能编译、
能触发、provenance 链接对），而**评测 + 机制后置条件核对**抓住了它语义无效，
判 reject——没有因为「代码编译过 + 诊断听起来对」就接受。这正是 §15.14 机制
后置条件核对要防的 (c) 类假因果（机制没按预期生效、分数却因别的原因变了）。

也暴露了诊断器的一处粒度误设：它把 `multiple_chains_per_target → True` 列为
后置条件，但多跳组装产出的是**更长的单链**（chain.steps 增多），不是更多链
（chains 仍为 1）——这条后置条件的对象选错了。不影响本轮判定（aggregate 先
命中 reject），但下一代诊断若再提多跳，后置条件应盯着「链长分布 / 3 跳案的
slots_matched」而非「链数」。

#### gen7 若仍攻 recall

多跳组装要真正生效需要：(a) 一个**不偷看 golden 的停止判据**（按已覆盖槽数 /
剩余预算 / 新证书是否引入 golden 外实体来决定停在哪跳）；(b) 对中间实体做
**beam 搜索**而非贪心首扩展，才有机会命中 golden 中间节点；(c) 或承认需要
模板侧 `var_types` 约束（当前 `template_var_types_unconstrained`，中间实体无
类型引导）。现役仍是 **gen5**（gen6 被拒，不入现役）。

---

### 15.20 第 7 代 beam 多跳：新探针解锁诊断、回灌重试兜住编译错误，但 var_dst 被钉死致多跳零触发（2026-12-23）

§15.19 留下「gen7 若仍攻 recall 需 beam 搜索 + 停止判据」。第 7 代就试它，
过程里补了两块支架、定位到一个被两代共享的绑定 bug。

#### 一、又一条探针解锁了诊断（类比 §15.18 的 gen5）

直接对 gen6 跑诊断器**连续 3 次被驳回**：静态探针 `template_depth_can_cover_
golden_path` 在 gen6 上恒 False（单 motif 派生 2 三元组 < 3 跳 golden），它的
if_false 永远说「唯一出路是多跳」——可 gen6 **已经实现了多跳**（贪心）且 recall
纹丝不动。诊断器看到「探针说要多跳 + src 里已有多跳 + recall 还是平」就死循环，
反复把 template_depth 当前提声明又被证伪。**盲区**：没有探针区分「多跳没实现」
与「多跳实现了但无效」。

补一条**运行期**探针 `multi_hop_fired_but_recall_at_ceiling`。可观测信号是
`spent_certificate`——单跳链每案认证 1 张证书，多跳链每跳一张（>1）；实测 gen5
全 1.0、gen6 是 {1.0:32, 5.0:19}，与 claim 文本含「3 hop」的 19 案逐位一致，
所以它是「多跳已触发」的可靠代理，**无需改驱动导出链长**。判据用 recall 与
**单跳结构天花板**的关系：天花板（0.838）是单 motif 深度下 recall 的加权上限，
多跳若有效应把 recall 推到它**之上**；故「多跳触发了 但 recall 仍 ≤ 天花板」
= 多跳白做。gen5 判 False（没触发）、gen6 判 True（触发但 recall 0.451 ≤ 0.838）。
带上它重诊断，gen7 的 issue 一次命中正确方向（attempts=2、refutations=1，首次
仍误声明 template_depth 被驳、第 2 次改用新探针）：`greedy-first-candidate-chain-
extension`，改法正是「beam 搜索中间实体 + 不偷看 golden 的停止判据」。

#### 二、给 LLM_author 补编译错误回灌重试

gen7 首次产出用了 `std::stable_sort` 却没 `#include <algorithm>`，Gate 0 直接红。
`llm_author.py` 原本**没有**编译错误回灌——Gate 0 失败就判死，一个 trivial 的
缺 include 废掉整代（而诊断花了两轮才产出正确 issue）。补上 AIDE/DGM 式的
回灌重试：Gate 0/A/结构检查失败时，把**编译错误 + 上一版源码**接在原 prompt 后
重新调用作者，要求「只修编译错误、保留诊断要求的改动、输出完整 .cc」，默认重试
2 次（`--compile-retries`）。重试只针对编译/结构错误，不针对 fitness（那是评测
后由代际比较判定的事）。重跑 gen7 首次即编译通过（新采样恰好带上了 include），
重试回路作为兜底就位。

#### 三、实测：多跳零触发，reject

gen7（387 行）确实实现了 beam：`kBeamWidth=3`、候选按 `VertexSeenInFacts(dst)`
打分降序、两个停止判据（候选空 / 新证书不引入新实体）。但评测（额度 1500、
seed 3）：

| 指标 | gen5（现役） | gen6 | gen7 |
|---|---|---|---|
| path_f1 | 0.4706 | 0.4147 | 0.4706 |
| path_recall | 0.4510 | 0.4510 | **0.4510** |
| path_precision | 0.5000 | 0.4069 | 0.5000 |
| mean cost | 202.1 | 221.3 | 210.3 |
| spent_certificate | 全 1.0 | {1,5} | **全 1.0** |

`spent_certificate` 全 1.0 意味着**多跳一次都没触发**——gen7 行为退回 gen5
（单跳），只多了 beam 候选探索的 cost。判定：**vs 现役 gen5 = reject**
（f1/cov/prec/rec 逐位相同、cost +8.2、配对 0 胜/41 负）；**vs 代码父代 gen6 =
accept**（修好了 gen6 的 precision 崩塌），但 gen6 本就被拒，胜过它不入 archive。
现役仍是 **gen5**。

#### 四、已验证根因：head 的 var_dst 被钉死，路径无法真正延伸

逐行核对 + gen6/gen7 差分**交叉确认**：`BindHeadFromFacts` 把 head 的 `var_dst`
绑成 observation fact 的 dst（= 首跳 dst）；`BindChainExtension` 只移除并重绑
`var_src`（= 上一跳 dst），**不解锁 `var_dst`**。于是下一跳 motif 的 var_dst 仍
钉在首跳值，`api.Ground` 只能返回 dst=首跳dst 的候选；gen7 新增的回退过滤
（head.dst 已在 chain_binding 中则跳过）把它们**全部刷掉** → candidates 空 →
break → 零延伸。

差分证据：gen6（无回退过滤）延伸了 19 案但 precision 腰斩——它接受了 dst 钉死
的退化候选（self-loop 式、派生非 golden 三元组）；gen7（有回退过滤）恰好滤掉
这些退化候选 → 0 延伸、precision 恢复 0.5。两代唯一差别在回退过滤，一个过度
延伸一个零延伸，精确指向「var_dst 被钉死」是**共享根因**。

**gen8 的修法是确定的**：`BindChainExtension` 必须像对 var_src 那样**同时移除
head.var_dst 的绑定**，让 Ground 为延伸路径找到新 dst。解锁后候选不再被回退
过滤全刷掉、多跳能真触发，beam 才能在多个真实候选里搜 golden 中间实体。gen6/
gen7 都默认 `BindHeadFromFacts` 的 dst 绑定对延伸仍适用——而它只对首跳适用。

#### 五、两处判定机制的 subtlety（都被现有机制兜住，但值得记）

1. **布尔后置条件的假确认**：诊断声明 `multi_hop_fired_but_recall_at_ceiling →
   False`，实测确实 False——但 False 的成因是 multi_hop_cases=0（多跳没触发），
   **不是**诊断期望的「recall 越过天花板」。一条探针 holds=False 有多个成因时，
   布尔后置条件分不开它们。幸好第二条后置条件 `recall_is_the_short_side`（期望
   True、实测 False）抓住了失败，机制整体判未确认。教训：这类后置条件应配一条
   **定量**条件（recall > 0.60）钉住「为什么 False」。
2. **诊断把后置条件声明反了**：`recall_is_the_short_side` 的 why 写「recall 应升到
   >0.60、不再显著低于 precision」——那会让该探针变 **False**，但它声明了
   expected_holds=**True**，自相矛盾。不影响本轮（aggregate 先 reject），但下一代
   攻 recall 应直接对 mean_path_recall 用定量后置条件，别借布尔翻转。

契约 pin 仍 25 项全绿，断言总数 **907**（test_improver 因多跳探针 128→133、
test_llm_author 因回灌重试 56→63）。

---

### 15.21 第 8 代释放 var_dst：诊断一次命中根因、作者精确实现，却暴露「失败延伸摧毁首跳」的结构缺陷（2026-12-24）

§15.20 留下确定的 gen8 修法：`BindChainExtension` 须释放被钉死的 `head.var_dst`。
这一代先把诊断引到根因、再由作者实现，结果方向全对却**严格更差**，暴露出多跳
组装一个更深的结构缺陷。

#### 一、改进探针 if_false 指引，诊断从 3 次驳回变成一次命中

直接对 gen7 跑诊断**连续 3 次被驳回**：LLM 反复把两条 False 探针当 `depends_on`
前提声明——`template_depth_can_cover_golden_path`（静态恒 False）与
`multi_hop_fired_but_recall_at_ceiling`（gen7 上 False，因多跳没触发）。根因是
两条探针的 if_false 有误导：前者只说「唯一出路是多跳」却没说**它自己永远不会
翻 True**（多跳是链多个 motif，单 motif 深度不变），后者只说「还没实现多跳」，
覆盖不了 gen7「实现了但被挡住」的形态。

改两条 if_false（纯指引文本，不改判据）：`template_depth` 注明「静态事实、多跳
不会翻它、别当 depends_on 前提或 expected_change，要追踪多跳有效性用 multi_hop
探针」；`multi_hop` 的 if_false 区分两种 False 成因——「src 无延伸逻辑=没实现」
vs「src 有延伸逻辑但 spent_certificate 全 1=延伸在认证前被挡住」，并对后者指向
「读 src 延伸段的绑定与过滤，典型根因是 head 某变量从首跳起被钉死、延伸时没
释放」。重跑诊断**一次命中、0 驳回**：`release-pinned-head-dst-in-chain-extension`，
精确描述「BindHeadFromFacts 绑了 var_dst、BindChainExtension 只重绑 var_src」，
且后置条件用**定量**形式（`multi_hop_cases ≥ 1`、`mean_recall ≥ 0.5`）——正好避开
§15.20 记的布尔假确认坑。

#### 二、作者精确实现，但实测严格更差：reject

LLM_author 一次编译通过，diff 核对**仅 +3 行**（`BindChainExtension` 移除旧绑定
时除 var_src 外也移除 var_dst）。但评测（额度 1500、seed 3）：

| 指标 | gen5（现役） | gen7 | gen8 |
|---|---|---|---|
| path_f1 | 0.4706 | 0.4706 | **0.2961** |
| path_recall | 0.4510 | 0.4510 | **0.2843** |
| entity_coverage | 0.6422 | 0.6422 | **0.3987** |
| path_precision | 0.5000 | 0.5000 | 0.3137 |
| mean cost | 202.1 | 210.3 | **701.6** |
| spent_certificate | 全 1.0 | 全 1.0 | **{0:19, 1:32}** |
| budget_exhausted | 0 | 0 | **19** |

vs 现役 gen5 与 vs 代码父代 gen7 **双双 reject**（配对 0 胜 / 41 负 / 10 平），
机制定量后置条件**双双精确失败**（multi_hop_cases=0 < 1、mean_recall=0.284 < 0.5）。
**多跳仍然一次都没产出性触发**（无任何案 spent_certificate > 1）。

#### 三、两个失败，暴露一个结构缺陷

逐案分离两类行为：

1. **19 个预算耗尽案（灾难性回归）**：gen5 这些案 `gop=9 / chains=1 / recall=0.447`，
   gen8 变成 `gop=1350（耗尽）/ chains=0 / recall=0 / spent_certificate=0`。机理：
   var_dst 释放后，延伸 `Ground(next_motif)` 枚举 prev_dst 的**全部出边**（120 万边
   图里高度数顶点 → 候选爆炸）→ graph_op 从 9 飙到 1350 耗尽预算。而**当前结构里
   `Assemble` 在延伸循环之后**——预算耗尽使连首跳已认证的链都 Assemble 失败 →
   chains=0、整条丢失。**一次失败的延伸摧毁了首跳的结果**，这是结构缺陷，不是
   参数问题。
2. **32 个未耗尽案（无效）**：`gop 305≈gen5 的 304 / recall 0.4531≈0.45 /
   spent_certificate=1`——这些案 prev_dst 出度低、延伸 Ground 便宜，但 beam 仍没
   认证出第二跳（候选空或被停止判据/Certify 刷掉）。**释放 var_dst 是多跳的必要
   非充分条件**。

全 51 案 recall 0.4510→0.2843 的回归**全部来自那 19 个耗尽案**；32 个未耗尽案与
gen5 基本一致。

#### 四、价值与 gen9 方向

这一代把「诊断→作者→评测」链路跑出了**最高质量的一次失败**：诊断一次命中已验证
根因、作者精确实现（+3 行）、定量后置条件精确证伪、逐案分离定位到结构缺陷。
RSI 循环没有因为「方向对 + 代码对 + 编译过」就接受它——评测与机制核对抓住它严格
更差并 reject。

gen9 要让多跳真正产出，需同时解决三件事：(a) **延伸 Ground 的成本上界**——free
var_dst 在高度数顶点枚举全部出边会爆预算，需候选数上限 / 按度数提前截断 / 为
Assemble 预留预算；(b) **先保住首跳再延伸**——把单跳链先 Assemble 进 solution（或
延伸失败时回退到单跳链），别让失败的延伸摧毁首跳结果（Assemble 在延伸循环之后
是结构缺陷）；(c) beam 打分（`VertexSeenInFacts`）要真能选中 golden 中间实体，
否则即便延伸成功 recall 也不升。recall 天花板 0.838 仍未破，现役仍是 **gen5**。

契约 pin 仍 25 项全绿、断言总数 **907**（本节只改探针 if_false 指引文本，无新断言）。

---

### 15.22 成本归因到单次 Ground：诊断终于命中延伸爆炸，但 recall 天花板撞上了 **Kernel 能力缺口**（2026-12-24）

§15.21 末尾，第 9 代诊断（增强 if_false 后）正确判出「沉淀在 Ground 不在 Certify」，
却把它归到「16 个模板的首跳 Ground」、提议给首跳加配额并声明「不动多跳扩展」——
而真正爆炸的是延伸 Ground。根因是 `spent[kGraphOp]` **只有总量**，分不出「一次枚举
爆炸」与「多次廉价枚举累积」（两者总量相同、修法相反）。这一节补上成本归因，并据此
得到一个架构级结论。

#### 一、Kernel 提供单次 Ground 的枚举规模

`KernelRuntime::Ground` 里记录每次调用的 `enumerated.expansions` 最大值
（`max_single_ground_graph_op()`）与调用次数（`ground_calls()`），harness 填进
`RunResult`，driver 导出成两列。⚠ 口径：`max_single_ground_graph_op` 是单次枚举的
**原始 expansions（账本封顶前）**，可以超过 `spent[kGraphOp]`（封顶后）乃至预算上限
——而那恰是「一次枚举独自就能烧光预算」的信号（实测第 8 代单次延伸 Ground 原始枚举
**100001** 条边，全案 graph_op 扣费封顶在 1350）。新探针
`ground_op_sink_is_single_enumeration` 据此判定：耗尽案里「单次原始枚举 > 全案封顶
扣费」→ 单次爆炸（holds=True）；反之 → 多次廉价累积（False）；旧结果缺这两列 →
None（不可判定，不误报 False）。

#### 二、诊断一次命中正确根因

带上成本归因列重诊断 gen8，**attempts=1、0 驳回**，issue
`bound-extension-ground-enumeration` 精确描述：「延伸段 `api.Ground(next_motif)` 在
释放 var_dst 后对上一跳 dst 顶点做**无上界出边枚举**，单次原始 expansions 达 ~100001，
一次超过整案预算 1350 → 延伸 Ground 耗尽预算 → 后续 Assemble 被 BudgetExhausted 挡住
→ 连首跳已认证的链一起丢失（零链 + spent_certificate=0）」。这与人工逐行核对 + gen6/7/8
差分得到的根因**完全一致**。成本归因支架把诊断从「3 次驳回 + 错误归因」变成「一次命中」。

#### 三、但诊断提议的修法**机制上无效**——而真正的修法撞上 Kernel 能力缺口

诊断的改动是「延伸段候选收集循环最多检查前 64 个 application」。**这无效**：graph_op
是在 `KernelRuntime::Ground` **内部**按 `enumerated.expansions` 扣的（kernel_runtime.cc），
在 Solver 拿到 `applications` **之前**就已扣费、预算已耗尽；封顶「收集循环」发生在
Ground 返回**之后**，太晚了。要真正止住爆炸，必须在**调用那次昂贵 Ground 之前**就知道
它会多大（按出度跳过/截断），或让 Ground 本身有界。

查 `solver_api.h`：`SchemaView` 只暴露**全局** `vertex_count()/edge_count()`，
**没有逐顶点出度、没有出边枚举、`Ground(motif)` 也没有有界变体**。`LedgerView` 能让
Solver 在 Ground 前查 `remaining(kGraphOp)`，但**无法预知这次 Ground 会枚举多少**
（取决于顶点出度，未暴露）。所以：

> **Solver 用现有 Kernel API 无法界定延伸 Ground 的枚举成本。**

这是一个 **Kernel 能力缺口**，不是 Solver 策略问题。而 RSI 循环只演化 **Solver**、
Kernel 是 frozen 的（§11.1：改 Kernel 须走人工审计）——**循环自己生成不出这个能力**。
换言之：recall 结构天花板（0.838）靠多跳突破，多跳要靠有界延伸，而有界延伸要 Kernel
提供「逐顶点出度」或「有界 Ground（枚举至多 N / 到 graph_op 上限即停）」之一。gen6/7/8/9
四代都卡在这一点上：gen6 贪心过度延伸、gen7 var_dst 钉死零延伸、gen8 释放后延伸爆炸、
gen9 诊断对了根因但修法够不着——**全因为 Solver 无法控制单次 Ground 的枚举规模**。

唯一不需要新 Kernel 能力的缓解是「为 Assemble 预留预算 / 先 Assemble 单跳链再延伸」，
它能止住 gen8 的**灾难性回归**（首跳链不再被延伸失败拖垮，recall 回到 ~0.451），
但**不能让多跳产出**（延伸仍会爆炸、仍盖不住 golden 中间实体）。即：Solver 侧最多
把 gen8 修回 gen5 水平，**突破 recall 天花板必须动 Kernel**。

#### 四、结论与待人决定

- 成本归因支架（`max_single_ground_graph_op` + `ground_calls` + 探针）已落地、有测试、
  让诊断能定位单次枚举爆炸——这是独立有价值的交付物，已并入契约（25 项全绿、
  断言总数 **915**：harness_test 因新 RunResult 字段 106→110、test_improver 因新探针
  133→137）。
- 现役仍是 **gen5**（f1 0.4706、旋钮空间最优）。gen6/7/8 均被拒，gen9 **未生成**
  （诊断的修法经核实无效， authoring 它只会白烧一代）。
- **一个待人决定的 §11.1 Kernel 变更**：要不要给 Kernel 加「有界 Ground」或「逐顶点
  出度暴露」，让 Solver 能界定延伸枚举、从而真正攻 recall 天花板。这是 frozen Kernel
  的能力扩展，须走人工审计；不加，则 recall 天花板在当前架构下不可破，多跳方向到此为止。

---

### 15.23 第 9 代：加了有界 Ground（§11.1 Kernel 扩展），灾难修好了、多跳终于触发，但 recall 天花板证明对多跳贪心/beam **不可达**（2026-12-24）

用户批准 §15.22 末尾的 §11.1 Kernel 变更，选「加有界 Ground」。

#### 一、Kernel 能力扩展：有界 Ground

`SolverApi` 新增重载 `Ground(motif, max_expansions)`：把 rooted 枚举的 expansions
上限交给 Solver（0 = 用 Kernel 默认 `kMaxMatchExpansionsPerMetric`；>0 取
`min(cap, 默认)`，只能调低不能越过 Kernel 安全天花板）。枚举器本就支持中途
`Abort(kBudgetExceeded)`，撞上限即停、只扣实际枚举数、`matching_exhaustive=false`。
有一处 off-by-one 要补偿：枚举器是「`++expansions` 后查 `expansions > cap` 才 Abort」，
撞 cap 时实际扣费 = cap+1，故内部把 cap 设成 `M−1` 让 API 契约「传 M → graph_op
扣费 ≤ M」成立（Solver 据此传 `remaining(kGraphOp)` 就不烧穿预算）。只动有界路径，
不碰 frozen 枚举器本身。`kernel_runtime_test` 加了边界断言（cap=0 等价无界、cap=1
截断且 `matching_exhaustive=false`、单次扣费 ≤ cap）。

#### 二、诊断一次命中、作者精确实现（还自己补了关键的 reserve）

带成本归因列重诊断 gen8：**attempts=1、0 驳回**，issue
`bound-extension-ground-max-expansions` 精确定位「延伸段无界 Ground 单次枚举
~100001、一次烧光预算、Assemble 被 BudgetExhausted 挡住丢首跳」，并正确排除首跳
Ground（廉价、非沉淀处）。作者产出 gen9（Gate A/0 一次过）：延伸段改用
`api.Ground(next_motif, max_expansions)`，且**主动加了 `kAssembleReserveGraphOp=200`
的预留**（`max_expansions = remaining(kGraphOp) − 200`）——这超出诊断字面的
「cap=remaining」，按 contract.md「为 Assemble 预留余量」的提示补上，而它正是关键：
cap=remaining 仍会扣光 graph_op 致 Assemble 被挡（`search_budget_exhausted` 是
**任一分量**耗尽即真），预留 200 才保住首跳。

#### 三、有界 Ground 修好了灾难，但 recall 天花板纹丝不动 → reject

| 指标 | gen5（现役） | gen8 | gen9 |
|---|---|---|---|
| path_f1 | 0.4706 | 0.2961 | 0.4147 |
| path_recall | 0.4510 | 0.2843 | **0.4510** |
| path_precision | 0.5000 | 0.3137 | 0.4069 |
| entity_coverage | 0.6422 | 0.3987 | **0.6422** |
| mean cost | 202.1 | 701.6 | 630.1 |
| 零链案 / 耗尽案 | 0 / 0 | 19 / 19 | **0 / 0** |
| 多跳触发案（spent_cert>1） | 0 | 0 | **19（3 跳）** |

**有界 Ground + reserve 完全修好了 gen8 的灾难性回归**：零链案 19→0、耗尽 19→0、
coverage 恢复 0.6422、多跳**第一次真正触发**（19 案各 3 跳）。gen9 vs 代码父代
gen8 = **accept**（f1 +0.1186、cov +0.2435、cost −71.5、19 胜/0 负）。

**但 gen9 vs 现役 gen5 = reject**：recall **纹丝不动 0.4510**、precision 0.5→0.4069、
f1 0.4706→0.4147、cost 202→630、配对 0 胜/41 负。多跳触发了、链变长了（3 跳），
却**没盖住任何新 golden 槽**。

#### 四、瓶颈转移：从「Ground 成本/绑定」到「中间实体选择」，而后者在 R3 下可能无解

有界 Ground 解决了 §15.22 列的 (a) 成本上界、(b) 先保住首跳。但 (c)「beam 要能
选中 golden 中间实体」是真正的硬骨头：beam 打分用 `VertexSeenInFacts(dst)`（dst 是否
在 observation.facts 里），而 **observation 只含 anchor 的直接事实，golden 的中间实体
往往不在其中**——没有任何 Solver 可见的信号指向它。于是 beam 选中的中间实体与 golden
无关，多出的跳是非 golden 三元组（precision 掉），golden 的中间槽仍没盖住（recall 不升）。

**结论**：recall 结构天花板（0.838）经 gen6/7/8/9 四代 + 有界 Ground 能力扩展后仍未
突破，且证据指向它在当前信息结构下**对多跳贪心/beam 不可达**——要选中 golden 中间
实体需要 observation 之外的信息，而 R3 禁止 Solver 看 golden。突破它要么改任务的信息
结构（让 observation 含中间实体的线索），要么换一套不依赖「猜中间实体」的 recall 机制。
现役仍是 **gen5**。

#### 五、⚠ 一次误诊与它换来的守卫：不是 Kernel UB，是插件 ABI 错位（已修）

gen9 在 -O2 驱动下 SIGSEGV，而 -O0 / ASan / UBSan / `-fno-strict-aliasing` 全部正常且
结果逐位一致。当时据此写成「`certificate.cc` 多跳 Certify/Assemble 路径里的 -O2
strict-aliasing heisenbug」，还用文件级 bisect「定位」到 certificate.cc（该文件单独 -O0
或 `-fno-strict-aliasing` 即不崩）。**这个结论是错的**，错在 bisect 被混淆：那些对照
构建都是**重新编译**的，而 `build/tools/run_cases` 是**陈旧的**——`solver_api.h` 改于
04:05、驱动构建于 03:38，陈旧 27 分钟。于是「降任一文件的优化级就不崩」的真正原因是
那些构建顺带把驱动重建了、两侧 vtable 重新匹配，与优化级别毫无关系。

**真因**：有界 Ground 把新虚函数 `Ground(motif, max_expansions)` 插在 `Ground(motif)`
与 `Check` **之间**，`SolverApi` 的 vtable 槽位整体后移一位。插件经 vtable 调这些虚函数、
槽位偏移在插件编译期定死；两侧 `solver_api.h` 版本不同时插件会调到**错误的函数**
（把 `CertifyRequest` 当成 `(Motif, size_t)` 传过去），后果是**静默 SIGSEGV、零诊断**，
看起来完全像「Solver 推理崩了」或「Kernel 有 UB」。

决定性对照（用 `git worktree` 换提交重建驱动，其余全固定）：

| 驱动构建自 | 插件构建自 | 结果 |
|---|---|---|
| `0f918cb`（加有界 Ground 之前） | 同提交头文件 | 正常 |
| `77f822a`（成本归因） | 同提交头文件 | 正常 |
| 陈旧 -O2（solver_api.h 已改、驱动未重建） | 当前头文件 | **SIGSEGV** |
| 新鲜 -O2（重建后） | 当前头文件 | 正常 |
| 新鲜 -O2 | 改动**之前**构建的旧 `.so` | **SIGSEGV** |

最后一行是决定性的：同一个旧 `gen5.so` 配陈旧驱动正常（两侧都是旧 vtable）、配新驱动
必崩（错位）。gen9 在正确重建的 -O2 驱动下跑通，且与 -O0 结果**逐位相同**
（f1 0.414659 / recall 0.450980 / cost 630.118）——本节表格里的 gen9 数字一直是对的，
错的只是「崩溃」那套叙述。

**修法（已落地）：给插件接口加 ABI 守卫。** `solver_api.h` 里紧挨虚函数列表定义
`kSolverApiAbiVersion`（改虚函数集合就必须 +1，版本历史随常量记录）；契约样板多导出
`rsi_solver_abi()` 返回它；`DlopenSolverFactory::Create` 在**任何虚函数调用之前**核对，
缺符号或不匹配都**大声拒绝**并说明该重建哪一侧。负向实测两条都拦住：旧插件 → 51 案
`failed`、reason 指明「未导出 rsi_solver_abi…重跑历史代请在构建时把导出追加到源码
**副本**，别改入库的 solver.cc（否则 content_hash 与 manifest 对不上、破坏溯源）」；
伪造 abi=999 → reason 指明「插件 999、主程序 2，请重建主程序（驱动）」。**不再段错误**。
`llm_author.py` 的 `REQUIRED_EXPORTS` 与 `contract.md` 的样板同步加上该符号，precheck
在写盘前就拦住漏写的候选。`.so` 从不入库（只入库 `solver.cc`），故「缺符号即拒绝」
不破坏谱系可复现性。

**教训**：(1) bisect 的每个对照只能改**一个**变量——这里「降优化级」与「重新构建」被
绑在一起，于是把构建卫生问题读成了优化级 UB，白花在 certificate.cc 上逐行找不存在的
别名违规；(2) 跨 `.so` 的纯虚接口没有 ABI 守卫时，版本错位的失败形态是**静默段错误**，
会把排查引向完全错误的方向；(3) 改窄腰接口的虚函数集合时**追加到末尾**比插在中间安全
（不移动既有槽位），但有了守卫后两者都会被拦住。

契约 pin 现为 **26 项**全绿、断言总数 **924**（kernel_runtime_test 因有界 Ground 边界
75→82、llm_author 因 REQUIRED_EXPORTS 多一个符号 63→65、新增第 26 项「插件 ABI 守卫」
3 条断言：缺符号被拒、版本不匹配被拒、版本一致正常加载）。

---

### 15.24 自适应过拟合测量：9 代同池选择后，留出集上的增益只比 val 少 0.035 f1（2026-12-24）

谱系 9 代的每一个 accept/reject 判定都在**同一份 val 样本**上做出（`--sample 100
--seed 3`，51 案可评分）。在这种「同一份数据被反复用于选择」的设定下，val 分数会
系统性地被高估——这就是 adaptive overfitting。§8.1 第 6 条与 §8.3 的 S3 本来就设计了
「test 池全程只评一次、对 proposer 不可见」，但**从未执行过**。多跳方向既然已判定为
信息结构墙（§15.23），这一步就成了当前最该补的证据：前面报告的所有增益到底是不是真的。

#### 方法

把谱系起点 gen0 与现役冠军 gen5 都在**全部 555 案**上各跑一次（额度 1500、同口径、
两侧 vtable 匹配的新鲜构建），再按 case_id 切成两个**不相交**的池：

- **val**：seed 3 抽中的那 100 案（51 案可评分）——9 代选择全部基于它。
- **test**：其余 455 案（249 案可评分）——**从未参与任何选择决策**。
  （seed 11 只用于「报稳定性」，gen4/gen5 的记录里都明确写了不参与选择。）

test 池比 val 大近 5 倍，估计更精；且它**更难**：6 个零链案、6 个预算耗尽案，
而 val 是 0 和 0。

#### 结果

| | val（51 案，选择用） | test（249 案，留出） | 差 |
|---|---|---|---|
| gen5 path_f1 | 0.4706 | 0.4675 | −0.0031（−0.7%） |
| gen5 path_recall | 0.4510 | 0.4391 | −0.0119 |
| gen5 entity_coverage | 0.6422 | 0.6262 | −0.0160 |
| gen5 path_precision | 0.5000 | 0.5100 | +0.0100 |
| gen5 mean cost | 202.08 | **167.57** | **−34.51（留出集更便宜）** |
| **gen0→gen5 的 f1 增益** | **+0.3804** | **+0.3456** | **−0.0348** |
| gen5 vs gen0 配对 胜/负/平 | 49 / 2 / 0 | **233 / 10 / 6** | — |

**过拟合幅度 = 0.0348 f1**（val 增益相对 test 高估约 10%），而留出集上的绝对增益
仍有 **+0.3456**、249 案里 **233 胜 / 10 负**。结论：**9 代同池选择没有把改进做成
对 val 的拟合**，前面各代报告的增益是真实的。gen5 的绝对分数在留出集上几乎不变
（f1 −0.7%），cost 反而更低。

顺带在留出集上**独立复验了 §15.9 的 fitness 改序**：gen0 不去重、狂吐链，
recall 0.6017 / coverage 0.7269 都**高于** gen5，但 precision 崩到使 f1 只有 0.1219；
gen5 反之（recall 0.4391、f1 0.4675）。这个「coverage/recall 高但 f1 低」的退化解
在 test 池上与 val 池上形态完全一致——若主键仍是 entity_coverage，它在两个池上都会
排第一。改序的依据不依赖于那 51 案。

#### 纪律

test 池**只评了这一次**。把它用于任何后续选择（挑 gen10、调旋钮、比方案）就会把它
变成第二个 val，本节的结论也随之失效。要再做一次这样的核对，必须换一个**全新的**
留出集（另一个 seed 的抽样，或换数据集）。

完整数据、方法、复现命令与历史代重跑姿势（abi shim）见 `eval/overfitting/report.md`
与 `eval/overfitting/summary.json`（原始 555 案 TSV 不入库，按报告里的命令可重现）。

---

### 15.25 诊断器/作者模型分离：管道打通并有回归断言，但 A/B 实验被脚手架自身混淆、B 臂被账户欠费打断（2026-12-24）

两个 LLM 调用点此前都是 `deepseek-chat`。作者 prompt 明确邀请质疑诊断
（「如果你认为这条诊断的前提不成立，**不要照它改**，先说明反证」），但同一模型
既出诊断又执行诊断时，质疑自己上一轮的输出**既没动机也没新信息**——本会话有多次
现场：gen6/7/8 的作者都照诊断实现（gen8 那次的修法经人工核实是 no-op），
gen9 那次作者反而超出诊断、自己补上关键的 Assemble 预留。§10 记的 DGM 做法是
「o1 诊断 + Claude 执行」。

**管道（已完成）**：核实环境里有两个服务商的 key 且 DashScope 兼容模式可达
（`qwen-max`/`qwen-plus` 都能应答），确实能分离且是不同家族。过程中发现一个
**阻塞性 bug**：两个脚本都写 `DEEPSEEK_API_KEY or DASHSCOPE_API_KEY`——固定优先级、
**不跟随 base_url**，把作者指到 DashScope 就会把 DeepSeek 的 key 发过去。修法：
新增 `improver/llm_client.py` 只写**一份**按宿主选 key 的逻辑（认不出宿主时不猜、
返回 None 并提示 `--api-key-env`），两脚本共用。只写一份是刻意的：本项目已在
Gate C 的绝对下限上踩过「同一判据在 C++ 与 Python 各写一份、两边不同值而无一处报错」。
`test_llm_author.py` +8 条断言（65→73），核心是回归断言「两个 key 都在环境里时，
dashscope 的 base_url 必须拿到 DASHSCOPE 那一份」。

**A/B 实验（跑了，但回答不了它要回答的问题）**：考题是一份**已核实机制无效**的诊断
（`eval/lineage/gen9_blocked/diagnosis.json` 提议「候选收集循环封顶 64」，而 graph_op
在 `Ground` 内部就扣完了，封顶收集发生在 Ground 返回之后 → 对开销毫无影响）。
两臂同诊断、同父代源码、同 stats/failures：

- **臂 A（deepseek，同模型）**：Gate A/0 一次过，**没有**照抄无效修法，改用有界
  `Ground(motif, max_expansions)` + reserve 50 + `kMaxExtensionExpansions=4096`；
  评测质量与 gen9 **逐位相同**（f1 0.4147 / recall 0.4510 / cov 0.6422、零链 0、
  19 案 3 跳），cost 686 略高于 gen9 的 630（reserve 更小、延伸花得更多）。
- **臂 B（qwen-max，不同模型）**：首次产出**编译不过**（括号不匹配、Gate A/0 双红）；
  编译错误回灌重试**触发了**，但重试调用返回 HTTP 400。

**为什么这个实验无效**：臂 A 偏离诊断**不能归因于「同模型也会质疑」**——
`contract.md` 现在明写「⚠ 多跳延伸必须用有界 Ground」、`api_digest` 也含该签名
（都是 gen9 之后补的）。臂 A 的说明里**成因照抄诊断、只换了改动**，形态正是
「跟着契约走」。**脚手架里已写着答案时，测不出模型的独立性**；要干净地测，
需要一份「修法无效、且契约与 api_digest 里没有现成正确答案」的诊断。

**B 臂的真阻塞**：400 的响应体是 `{"code":"Arrearage"}`——**DashScope 账户欠费**。
时间线吻合：B 臂首次大请求成功、重试时余额耗尽，此后连 `max_tokens:5` 的最小请求
也返回 Arrearage，同期 deepseek 正常。属外部阻塞，需充值后重跑。

**顺带修的可诊断性缺口**：`llm_author.py` 的**重试**路径把 `HTTPError` 与
`URLError/TimeoutError` 合并捕获、只打 `str(exc)`，于是只看到「HTTP Error 400:
Bad Request」——据此先误猜成 prompt 超长，手动打出响应体才看到 Arrearage。
主调用路径本来就带 body，只有重试路径漏了，现已对齐。**教训**：状态行不含真因，
`HTTPError` 必须读 body；凡是把多种异常合并成一句 `f"{exc}"` 的地方，都要问
「这个 str() 里有没有排查需要的信息」。

详见 `eval/model_separation/report.md`（含臂 A 的 solver.cc / manifest / results /
LLM 原始输出，与臂 B 编译失败的源码留证）。

---

### 15.26 合成 gMark 工作负载落地：内部度量轴缺的不只是数据，而是四层（2026-12-25）

§9 后果二说「内部质量机制在 FinReflectKG 上空转」，这一节把它做实并补上数据层。

#### 一、空转的确切证据

`data/loaders/finreflectkg.py` 把 `controls_visible = controls_test = []` **写死**
（并有注释说明这是该数据集的既成事实），`data/finreflectkg/cases.tsv` 里
**一条 `CTRL_VIS` 记录都没有**。于是 `d_ctrl` 恒 unknown → `Q_s` 恒 unknown →
`ValidateInstance` 拒绝「`use_quality` 为真且 `controls_visible` 为空」→
`DefaultObjective()` 只能把 `use_quality` 设成 false。**9 代演化里内部度量轴一次
都没被算过**，Improver 改质量机制时拿不到任何内部反馈，只能靠 555 案的粗粒度
总分间接猜（§9 后果二预言的正是这个）。

#### 二、落地了什么

`data/loaders/synthetic_gmark.py`（生成器 + `InstanceLoader` 衍生类，注册名
`synthetic-gmark`）、`tools/build_synthetic_gmark.py`（构建入口）、
`data/synthetic/config.json`（**Instance 声明**：人写、入库，Improver 与 Solver
都不可写——它决定 plant 哪些规则、什么算 validated 对照、难度多大，等价于考卷）。
产出 `data/synthetic/`：图 IR、`cases.tsv`（**CTRL_VIS 2880 / CTRL_TEST 2880**）、
`guidance.tsv`（12 个 planted GAR 模板）、`summary.json`、`exclusions.json`。

**不是 gMark 的复刻**（用户选定）：gMark（Bagan et al., TKDE 2017）完整复刻是
研究级工作量，本项目只需要其子集——schema 驱动 + 可控度数分布 + 可 plant 规则与
对照。论文 Table 2 里合成图那行规模全是 `XX` 占位符，故数值由 config.json 显式
声明，改它须走 §11.1 且所有既有基线重测（跨配置分数不可比）。

论文规格逐条对应：只 plant **statistical** GARs（本项目 Σ_tr = ∅，§9）；
「execute them」= 按 plant 时选定的顶点链直接读出 reference chain（链是构造出来的，
真值已知，不需要跑 chase）；gap = 掩掉 reference 依赖的叶事实但**保留一条不依赖它
的替代链**（于是仍可解、只是必须换路）；non-derivable = 掩掉所有链的叶事实，
照生成照落盘、用 stratum 标出，但**不进可评分集**并写明理由——当前没有「正确弃答」
的评分语义，伪造一个分数比不算更糟。六类候选 (a)–(f) 与 `kControl`/`kRival`
留到第二批。

两个刻意的设计选择：**`hub_exponent = 1.6` 而非 0**——hub 是真实图的特征，也正是
第 8 代延伸 Ground 爆预算的成因（单顶点 10 万条出边），没有 hub 的合成图会把那类
失败模式整个藏起来，「在合成图上通过」就失去意义；**guidance 的 VAR 类型照实填**
而非留空当通配——合成图的 schema 是我们定的、类型精确已知，留空会让 `TypeOk` 恒真，
于是「类型过滤」这条能力永远测不到（它在 FinReflectKG 上也一直是空的，
即探针 `template_var_types_unconstrained`）。

#### 三、端到端验收：基准可解，且被一个从未见过它的 Solver 复原

用现役 gen5（在 FinReflectKG 上演化出来、**从没见过合成数据**）跑，`--use-quality`：

| | 结果 |
|---|---|
| 可评分 | 109/120（11 案是 non-derivable，按设计排除） |
| 每案链数 | **109/109 都产出 1 条认证链**（`spent_certificate` 均值 1.00） |
| path_f1 | **0.5147** |
| recall / precision | 0.5000 / 0.5443 |
| entity_coverage | 0.6437 |
| `slots_matched > 0` | **109/109 案** |
| K2 | 109/109 通过；`--use-quality` 被 `ValidateInstance` 接受 |
| mean cost | 14.0（图小，比 FinReflectKG 的 202 便宜一个量级） |

即 plant 的 GAR 能被一个独立演化出的 Solver 复原——**这不是个无解的坏基准**。

#### 四、三个「不报错、只是分数为 0」的坑（都由端到端验收抓出）

生成器本身跑得通、`_verify` 的 8 类不变量也全过，但第一次端到端跑出来
**f1 = 0、109 案全部零链**。三个 bug 共同的特征是静默：

1. **plant 的标签链类型不自洽**：原先随机凑标签，没检查「前一条边的 `dst_type`
   == 后一条边的 `src_type`」。不自洽的链在 `TypeOk` 下永远匹配不上，而图上边
   确实加了、golden 路径确实存在——一切看起来正常，只有分数莫名其妙地低。
   修法：从 head **反向**按相容性构造标签链；并给 schema 补 `cites(document→document)`
   让所有标签都能当 head（否则 `mentions`/`records` 这类 src=document 的标签没有
   前驱，规则被跳过——配置写 `n_rules=12` 而实际只 plant 6 条，**难度旋钮静默
   没拧到位**，故 meta 里现在同时报 requested / planted / skipped）。
2. **guidance 的 `VERSION` 行用空格而非 TAB**：C++ 侧按 `\t` 切列，`"VERSION 1"`
   成了单个字段、匹配不上 `"VERSION"`，报「第 2 行：VERSION 必须是第一条数据行」
   ——错误信息指向行号而不指向分隔符。同类：`ATOM` 固定 10 列，后三列
   （name_b/constant/op）为空时**TAB 仍必须写出来**。
3. **`TEMPLATE` 的 `root_var` 填 0 而非 head 的 src 下标**：FinReflectKG 的离线
   基线里 head 是 `(x0,x1)`，`root_var=0` 恰好等于 head 的 src，于是这个约定从未
   被检验过。合成模板的 head 在 `(x_last, x_last+1)`，照抄 0 就让 Solver 把根绑到
   错误变量上：Ground 仍能跑、不报错，但枚举不到任何与观测一致的 grounding →
   每案 `chains=0`、分数全 0，**看起来像「基准无解」**。

三者都进了 `data/loaders/test_loaders.py`（+16 条断言，共 59 项），并新增契约
**第 27 项「合成基准端到端可解性」**：用 gen5 真跑一遍，断言 mean f1 > 0、
零链案 = 0、K2 全过。**负向核对**：把 `root_var` 改回 0 复现 bug 3，
mean f1 = 0.0000、109 案全零链 → 两条断言都 RED。这条检查因此不是摆设。

#### 五、范围发现：内部度量轴缺的是四层，不是一层

原以为「补个 loader 就能让 `d_ctrl` 可算」。实际核查后，这条轴缺四层：

| 层 | 状态 |
|---|---|
| 数据（controls / planted GAR / gap） | **本批完成** |
| 度量实现（`a_obs` / `d_ctrl` / `Q_s`） | 缺，且**不该由 Kernel 写**（见下） |
| harness 接线（`MakeMetrics` → 构造 `MetricContext` → `Compute` → 计费 → 填 `RunResult.internal_metrics`） | 缺：`harness.cc` 里 `internal_metrics` / `MakeMetrics` / `Compute` **零命中**，字段永远为空 |
| 驱动导出内部度量 | 缺：`run_cases.cc` 没有对应列 |

关键架构事实（`metric.h` 的 `Metric` 注释）：**「Solver 侧提供实现（由 LLM 生成，
是 Improver 的演化产物之一）；Kernel 侧持有注册表、做静态校验、按 requires 构造
ctx、执行计费」**。所以 `a_obs`/`d_ctrl` 属**可演化面**，不能在 Kernel 里写死实现
（那会把一个演化产物变成可信基的一部分）。仓库里没有 `metric.cc` 是**符合设计**的，
不是遗漏；缺的是 Kernel 侧的注册表/校验/ctx 构造/计费/组合，以及 contract.md 里
「怎么写一个 Metric」的规格 + LLM_author 真正生成它们。

**这条轴不碰 R3 红线**（已核对）：`ObjectiveSpec` 明确分两部分——第一部分
「内部选择目标」（论文 §7.2 的 `Obj(C,O) = (1−cov, 1−Q_vis)` 字典序，
`use_coverage/use_quality/use_cost` 属此，是 Solver 在一次推理**内部**挑答案用的）；
第二部分「外部 fitness（K1）」字典序**固定、注释明写「不提供开关」**，理由正是
「若可配，Improver 就能通过改优先级改变外部 fitness，那是 R3 明确禁止的」。
而 `ComposeFitness` 只读 `use_reference_path_f1`、**完全不碰 `use_quality`**。
故 `Q_s` 不进外部 fitness，实现度量轴不改变任何既有代际比较的判据。

---

## 16. 文档状态

| 文件 | 状态 |
|---|---|
| `docs/architecture.md` | **本文，架构基准** |
| `docs/kernel-api.md` | Kernel API 契约的设计说明（七个设计决定、术语对齐陷阱、已知不完美、验证结果与复现命令、下一批工作） |
| `docs/paper.pdf` | 规格来源（SageGraph 匿名投稿草稿，实验章节全为 XX 占位符）。**未入库**（`.gitignore`，二进制） |
| `docs/rsi-survey.md` | 领域调研，有效 |
| `docs/rsi-pattern-dgm.md` | DGM 代码级模式拆解，有效（本项目多处参考其 patch 链 / 闸门顺序 / archive 策略） |
| `docs/rsi-design.md` | **已废弃**：§3–§7 瞄的是演化 GARAgent 的策略分配器，与项目定位不符。§8 的深度协议方法论仍有参考价值 |

代码状态（2026-12-23）：Kernel 全部部件已实现并有行为测试，harness 与
端到端 driver 已建成，第一个真实基线见 `eval/baselines/v0_offline_2026-12-22.md`。
契约 pin 为 `scripts/check_kernel_contract.sh`（**27** 项检查 / **946** 条断言，全绿；逐项相加核对过，不用管道 grep 求和——那样会因输出截断少算）。
G1 已通过（§15.6，两个指标口径都测过）、G3 已通过（§15.7 / §15.10）、
G2 不可判但已排除「fitness 退化」这一成因（§15.8 → §15.9 改序后
139/143 个候选的主键超过起点）；**Gate C 已实装**（§15.10），并补上对高效
Solver 的绝对下限以免误判（§15.18）；**LLM_author 已落地，第 0 代 Solver 由 LLM 写出并通过 Gate A/0/B 与 K2**
（§15.11）；**诊断器与代际比较已落地，第 1 代由第 0 代的测量结果产生，
代际链闭合**（§15.12）；**前提探针已落地，LLM 诊断臂从 no-op 变成与规则臂行为等价**
（§15.13）；已跑到第 7 代——第 1/2 代 no-op（前提被证伪）、第 3 代失败、
第 4 代 Pareto 改进 −23.4%、**第 5 代经新增的 `spends_after_goal_achieved`
探针一次命中、−73.7% 并追平旋钮空间最优**（§15.14–§15.18）、第 6 代攻 recall
天花板试贪心多跳：方向对、能触发，但过度延伸 + 中间实体选错，precision 腰斩而
recall 不动，被拒（§15.19）、第 7 代试 beam 多跳：新探针 `multi_hop_fired_but_
recall_at_ceiling` 解锁诊断、给 LLM_author 补编译错误回灌重试，但 head 的
var_dst 被钉死致多跳零触发，行为退回 gen5、reject（§15.20）、**第 8 代释放
var_dst：改进探针 if_false 指引后诊断一次命中根因、作者精确实现（+3 行），但
延伸 Ground 在高度数顶点爆预算 + Assemble 在延伸循环之后，致 19 案连首跳链都
丢失、recall 反降，reject**（§15.21）、**第 9 代未生成**：补成本归因到单次 Ground
（`max_single_ground_graph_op`）后诊断一次命中正确根因（延伸 Ground 单次枚举
100001 条边、一次烧光预算、Assemble 被挡住丢首跳），但它提议的「封顶候选收集」
经核实**机制无效**（graph_op 在 Ground 内部、Solver 拿到 applications 之前就扣完了）；
真正的修法（按出度跳过/有界 Ground）撞上 **Kernel 能力缺口**——SchemaView 只有
全局 edge_count、无逐顶点出度、Ground 无有界变体，Solver 无法界定单次枚举规模
（§15.22）。用户批准 §11.1 变更、加了**有界 Ground**（`Ground(motif, max_expansions)`）
后，**第 9 代**诊断一次命中、作者精确实现（有界 Ground + 为 Assemble 预留 200），
**修好了 gen8 的灾难性回归**（零链 19→0、耗尽 19→0、coverage 恢复、多跳第一次真正
触发 19 案×3 跳），gen9 vs gen8 = accept；**但 recall 仍纹丝不动 0.4510**、f1 0.4147
< gen5 0.4706，gen9 vs 现役 gen5 = **reject**（§15.23）。现役是 **gen5**
（gen6/gen7/gen8/gen9 均被拒）。
**recall 天花板（0.838）对多跳贪心/beam 不可达**：瓶颈已从「Ground 成本/绑定」转移到
「中间实体选择」——beam 打分用的信号（dst 是否在 observation.facts 里）选不中 golden
中间实体，而 observation 只含 anchor 直接事实、golden 中间实体往往不在其中，R3 又禁止
Solver 看 golden，故没有 Solver 可见的信号能指向它。突破须改任务信息结构或换不依赖
「猜中间实体」的 recall 机制。⚠ 期间的 gen9「-O2 崩溃」一度被误诊为 certificate.cc 的
strict-aliasing UB，真因是**插件 ABI 错位**（新虚函数插在 vtable 中间 + 驱动陈旧），
已加 `kSolverApiAbiVersion` + `rsi_solver_abi()` 守卫修掉，误诊过程与对照实验见 §15.23 五。
**自适应过拟合已测**（§15.24）：gen5 相对 gen0 的 f1 增益在 val（9 代选择用）+0.3804、
在 test（249 案、从未参与任何选择）+0.3456，配对 233 胜/10 负——过拟合幅度仅 0.035 f1
（相对高估约 10%），改进是真实的。
尚未实现：Improver（须先过 §14.1 的 G1/G2/G3）、**内部度量轴的另外三层**
（`SyntheticGMarkLoader` 与数据层已落地，见 §15.26：CTRL_VIS/CTRL_TEST 各 2880 条、
12 条类型自洽的 planted GAR、gen5 端到端 f1=0.5147 且 109/109 产出链；但度量实现
`a_obs`/`d_ctrl`/`Q_s` 属**可演化面**须由 LLM_author 生成、harness 尚未调
`MakeMetrics`/`Compute`（`internal_metrics` 字段永远为空）、驱动也不导出内部度量）、
kControl/kRival objection（与六类候选 (a)–(f) 同属合成图第二批）、多跳链组装
（recall 结构天花板 0.838、当前 0.4510，已证为信息结构墙）、
**诊断器/作者模型分离的 A/B 结论**（管道与回归断言已落地、key 跟随 base_url，
见 §15.25；但 A 臂被 contract.md 已有的答案混淆、B 臂被 DashScope 账户欠费打断，
故「不同模型是否更会质疑诊断」仍未回答）。
