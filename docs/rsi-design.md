# 【已废弃】RSI 项目设计方案：自改进的策略分配器（接在 SageGraph / GARAgent 上）

> **⚠️ 本文已废弃（2026-12-21），架构基准见 `docs/architecture.md`。**
>
> 废弃原因：本文 §3–§7 把 RSI 的目标定为「演化 GARAgent 已有的策略分配器（`LearnedStrategyExecutor` 的 2 特征逻辑回归路由）」，而项目定位是**用 RSI 架构实现论文里的溯因 reasoning**（全新代码库，不改 GARAgent）。方向不符。
>
> 仍可参考的部分：
> - §0 对 GARAgent 实测数据的盘点（`Random derived ≈ Det +0.9%`、AdaDeduce `−88%`、5/50 backward-hard goal 集中了全部残留成本）——这些是 GARAgent 侧的事实，与本项目定位无关但结论有效
> - §5.3 Gate C 成本归因守恒的论证与 `learned_cost_optimization.md` 的误诊案例——已被 `architecture.md` §8.2 吸收
> - §8 深度协议的方法论输出（oracle 上界、平庸对照、三分类正确性来源）——方法论仍适用
>
> 已被推翻的判断见 `architecture.md` §15.1「已撤回的判断」。

> 日期：2026-12-21。
> 前置阅读：`docs/rsi-survey.md`（领域调研）、`docs/rsi-pattern-dgm.md`（DGM 代码级模式拆解）、`docs/paper.pdf`（SageGraph 投稿草稿）。
> 本方案的实证依据来自 `/home/zhuxk/project/graph/GARAgent` 的源码与实测文档，非论文转述。

---

## 0. 核心判断：问题不是「让 agent 改自己的代码」

你原本的提法是「写一个 RSI 项目」，隐含的默认答案是 DGM 式的自修改代码。**你手上已有的实测数据否掉了这条默认路径**，并指出了另一条 headroom 大得多的路径：

`GARAgent/docs/finreflectkg_results.md`（2026-11-25，50 goal，seed-invariant）：

| method | derived facts | wall (s) | vs Det derived | vs Det wall |
|---|---:|---:|---:|---:|
| **AdaDeduce**（backward-first hybrid） | **8,265,772** | **115.75** | **−88.0%** | **−86.9%** |
| Learned (float) | 66,752,163 | 1179.86 | −3.3% | +33.7% |
| Deterministic | 69,022,664 | 882.65 | — | — |
| Random (3-seed median) | 69,668,879 | 1085.95 | **+0.9%** | +23.0% |

两条决定性事实：

1. **细粒度动作排序几乎没有 headroom。** `Random derived ≈ Det (+0.9%)`，文档原话：「policy ordering barely changes the derived count — search reduction comes from the cone + admissibility + early-stop structure, **not the scoring formula**」。→ 演化 PaperGuide 那类「每个动作怎么排序」的程序，是在一个已被证明收益趋零的维度上做文章。
2. **全部 headroom 在「策略/方向分配」这一层，且残留成本高度集中。** finding 2：**5/50 个 backward-hard goal（g027, g031, g032, g033, g043）贡献了 AdaDeduce 派生总量的 essentially all（~8.27M）**，这 5 个 goal 上 backward 失败、回退 forward、派生数与 Deterministic **完全相同**（如 g027 两者都是 1,417,611）。

再看现在负责这一层的代码 `core/engine/agent/src/learned_strategy_executor.cpp`：

```cpp
if (cfg.strategy_model_path.empty())
  throw std::invalid_argument("LearnedStrategyExecutor requires --strategy-model");
const learning::GoalLogisticModel model =
    learning::GoalLogisticModel::Load(cfg.strategy_model_path, "gar_strategy_v1");
const auto cone = gar::core::analysis::GoalConeRuleIndices(
    state->rules(), g.RelationName(goal.slot));
const double degree = static_cast<double>(g.RelationPairs(goal.slot).size());
const double p = model.Probability(static_cast<double>(cone.size()), degree);

if (p >= model.threshold) { HybridExecutor hybrid;      return hybrid.Run(...); }
BidirectionalExecutor bidirectional;                    return bidirectional.Run(...);
```

**当前状态：2 个特征（goal cone 规则数、关系对数）的逻辑回归 + 1 个阈值 + 2 选 1 的执行器路由。**

于是真正的问题变成：

> **怎么让「资源分配策略」成为可演化、可自我改进的对象，并且用一个客观 verifier 证明每次改动是真的变好而不是运气。**

这个问题同时命中三处：
- GARAgent 实测的最大残留成本（5 个 hard goal）；
- SageGraph 论文 Conclusion 明列的 open issue：「guarantees for **adaptive support–attack allocation**」；
- RSI 领域当前最缺的东西：**可信 verifier**（见 §2）。

---

## 1. 现状盘点（区分「已实现」与「未实现」）

### 1.1 已经有的（可直接复用，这是本项目最大的优势）

| 部件 | 位置 | 对 RSI 的意义 |
|---|---|---|
| **客观 verifier** | Chase 全闭包（`gar::core::engine::chase`），README 明写 "Validate agent output against the exact Chase closure" | ground truth，非 LLM judge。RSI 领域极罕见 |
| **成本账本** | `AgentResult` 区分 logical work / executor time / proof-DAG cost / wall time；`summary.yaml` 有 execution / generation / score / `guide_overhead` / `paper_guide_overhead` 分量 | 可计费、可审计、可分量守恒检查 |
| **可重放** | `--policy replay` 重现 recorded action IDs；`PolicyTrace` 记录候选与派生前提 | 变更可复现，provenance 有基础 |
| **受限类型化程序语言** | `PaperGuide` 的 restricted JSON：`{rule, when:[[feature, op, value]], weight}`，≤16 条，weight∈[−1,1]，特征取自 `GuideFeatureCatalog`；未知特征/非法索引/畸形条件/越界权重**一律拒绝** | **现成的、有界的、可静态校验的 mutation space** |
| **确定性离线通道** | `--llm-mock --paper-guide-response guide.json`：mock 传输但仍走真实编译器与符号校验 | 演化循环可脱离网络、可复现 |
| **执行器族** | `AdaDeduceExecutor` / `BackwardExecutor` / `HybridExecutor` / `BidirectionalExecutor` / `LearnedStrategyExecutor`（`executor.h`，CLI 在 `agent_mode.h:731` 装配） | 动作空间已存在，不需要新写搜索器 |
| **预注册纪律** | `experiments/EXPERIMENT_PLAN.md`：「已完成的实验不 retroactively 改判据；新增实验先冻结 goal、训练隔离和对照，再运行」「不用截断结果冒充 GT」 | 直接继承为 RSI 的评测协议 |
| **负面结果留档习惯** | `learned_cost_optimization.md` 末尾 "Failed direction (removed)" | archive 的 keep_all 有先例 |

### 1.2 没有的（本项目要补的）

- **SageGraph 的 abduction 层未实现**：`core/` 全目录 grep `abduc|challenge|certificate|refut|objection|counterexample` 只有 1 处偶然匹配（`value_model.h:8` 的注释）。注意 **GARAgent 的 `Motif` ≠ 论文的 motif**：前者是「rule index + 完整 grounding」（即一个 ground action），后者是 `μ=(φ,θ)` 的**部分绑定**假设。所以论文的假设生成/挑战/认证/裁决机器目前都不存在。
  > 诚实标注：全局搜索 `/home/zhuxk/project` 因超时未完成，故「SageGraph 未实现」只在 GARAgent 仓库范围内确认。
- **策略分配器不可演化**：`GoalLogisticModel` 是固定参数形式（逻辑回归）、固定 2 特征、固定 2 动作、固定单阈值。特征集、动作空间、程序形式、预算切分**全部钉死**。
- **没有 archive / lineage / rollback**：一次训练产出一个模型文件，没有种群、没有谱系、没有变更 provenance。
- **没有 Level-2 改进器**：不存在「读策略表现 → 提议新策略程序」的闭环。
- **预算分配完全没有策略化**：`--budget`、backward 的 depth/call/wall limits、`--batch-size` 都是人工设定常量，不随 goal 难度调整。这正是 SageGraph 的 open issue。

---

## 2. 为什么这个 substrate 在 RSI 领域是稀缺的

对照 `docs/rsi-survey.md` §5.4 的踩坑清单，逐条看本项目怎么天然免疫：

| RSI 领域的坑 | 本 substrate 的对应防御 |
|---|---|
| verifier 是 LLM judge，可被「说得更好听」骗过 | verifier 是**精确 Chase 闭包**：derived set 可比对、soundness 可校验、goal hit 是二值事实 |
| reward hacking gap（可见集刷满、留出集挂掉） | 已有 `train/val/test` 惯例（`EXPERIMENT_PLAN.md` 要求「先冻结 goal、训练隔离和对照」），且论文里 SageGraph 的四 population 划分 + final split 隐藏是写死的纪律 |
| adaptive overfitting（反复查同一 benchmark） | 分级评测 + 留出 goal 集只评一次（见 §6.3） |
| 变更不可归因、无法回滚 | patch/程序文件 + `replay` + `summary.yaml` 分量，天然可 diff、可重放 |
| 结构递归但无 improver gain 证据 | 三层设计（§3）让 improver gain 成为**可测量的对照实验**，而非架构声明 |
| 自修改导致容量无界、失去可学习性保证 | **≤16 条 typed 规则 + 固定特征目录 + weight∈[−1,1]** 是一个字面意义上的 capacity cap |

最后一条值得单独说：`On The Statistical Limits of Self-Improving Agents`（arXiv:2510.04399，TMLR 2026）的结论是——distribution-free 可学习性在自修改下**恰好**在 policy 可达族容量有界时保持，护栏是 validation + capacity cap。绝大多数 RSI 系统改的是任意代码，容量无界，只能引用这条定理而无法实例化它。**本项目的 substrate 是一个可枚举的有界程序族，因此有机会把这条定理真正实例化**（先算出空间大小，见 §8 的收尾问题）。这是论文层面的理论钩子。

---

## 3. RSI 三层结构：递归点在哪

用 `docs/rsi-survey.md` §1 的三级证据语言（task gain / retained gain / improver gain）来定位：

```
Level 0  对象层    一次 goal 求解：产出 derived set / proof DAG / 成本账本
                   ↑ 现状：已实现，AdaDeduce 系列执行器
Level 1  策略层    Strategy Program（SP）：goal 特征 → 执行器 + 预算切分 + 搜索限制
                   ↑ 现状：GoalLogisticModel，2 特征 / 2 动作 / 1 阈值，不可演化
Level 2  改进器层  Meta Strategy Program（MSP）：SP 的表现统计与失败轨迹 → 新 SP
                   ↑ 现状：不存在。这是 RSI 的递归所在
```

**递归的定义性条件**（照 survey 的严格口径）：产生改进的机制本身也是被改进的对象。落到代码上：

- MSP 与 SP **使用同一门语言、同一套静态校验器、同一个 verifier**；
- MSP 的特征是 Level-1 的**表现统计**（各执行器的 hit/derived/wall 分布、失败 goal 的特征、fallback 次数、预算耗尽率），而不是原始图特征；
- MSP 的输出是一个 SP；SP 的输出是一个 Level-0 配置；
- MSP 的变更同样要过 verifier（在留出 goal 集上比较「固定 MSP」vs「被演化过的 MSP」产出的 SP 质量）。

这样才能测到 **improver gain**，而不是只有 retained gain。

### 3.1 与「训练一个更好的分类器」的区别（必须讲清，否则会被审稿人一击致命）

| | 监督训练一个 strategy model | 本项目的 RSI |
|---|---|---|
| 假设类 | 固定（逻辑回归 / GBDT / MLP） | **可变**：程序形式本身是演化对象 |
| 特征集 | 固定（人工选定） | **可变**：从 `GuideFeatureCatalog` 中选择与组合，可新增派生特征 |
| 动作空间 | 固定（2 选 1） | **可变**：执行器 × 预算切分 × depth/call/wall limits × batch size |
| 目标 | 固定标签（如「backward 是否成功」） | **可变**：目标函数本身可被 MSP 重述（如从 hit@budget 改为 wall@hit） |
| 反馈 | 离线批训练 | 在线闭环，含失败轨迹与 provenance |
| 递归 | 无 | MSP 自身可被改 |

> **风险直说**：如果「在更多特征上训一个 GBDT 二分类器」就能吃掉大部分 headroom，那 RSI 的故事不成立。这是本项目**必须首先证伪的对手假设**，因此它被写成 §6.2 的一号对照，而不是留到审稿阶段。

---

## 4. Substrate 设计：Strategy Program Language（SPL）

复用并扩展 `PaperGuide` 已有的 restricted JSON 形态（`core/engine/agent/src/guide.cpp` 的 typed compiler 与 `GuideFeatureCatalog`），把「排序动作」换成「分配策略」。

### 4.1 程序形态

```json
{
  "version": "spl_v1",
  "defaults": {"executor": "hybrid", "budget": 1000, "batch_size": 1},
  "rules": [
    {
      "when": [["goal.cone_rules", ">=", 64], ["goal.relation_pairs", "<", 5000]],
      "then": {"executor": "bidirectional", "budget_share": 0.6,
               "backward_depth": 4, "backward_wall_ms": 20000},
      "weight": 0.9
    },
    {
      "when": [["goal.cone_rules", "<", 16]],
      "then": {"executor": "backward", "budget_share": 0.2},
      "weight": 0.7
    }
  ]
}
```

**硬性容量上限（这就是 capacity cap，写进校验器，不可被 proposer 绕过）**：
- `rules` ≤ 16 条（沿用 PaperGuide 的上限）
- `when` 每条 ≤ 4 个 typed 比较；特征**只能**取自 `GuideFeatureCatalog` 注册项
- 算子仅限 `{=, ≠, <, >, ≤, ≥}`（与谓词语言的算子集一致）
- `weight` ∈ [−1, 1]；`budget_share` ∈ [0, 1]；数值型 limits 有声明上下界
- `then.executor` 只能取 `SearchDirection` 枚举中已实现的值
- 未知特征、非法索引、畸形条件、越界数值 → **拒绝并计数**（复用 `paper_guide_overhead.rejected` 的机制）

### 4.2 语义

- 规则按 `weight` 降序求值，**第一条命中的规则决定配置**；无命中则用 `defaults`。
- 求值是纯函数：`goal 特征 + 图元数据 + 剩余预算 → 配置`。不允许副作用、不允许调用模型（保持可静态分析、可穷举）。
- 冲突消解必须确定性（同 weight 时按规则索引），否则 replay 不成立。

### 4.3 为什么是「程序」而不是「模型权重」

1. 可 diff、可读、可审计——审稿人能直接看懂策略是什么；
2. 空间有界可枚举——能算出大小，从而判断「演化 vs 穷举」谁更合理（§8）；
3. 静态可校验——非法变更在**运行前**就被拒绝，不需要沙箱兜底；
4. 与 GARAgent 现有不变量一致：`architecture.md` 的 **"Policies only order work. A policy, value model, or LLM cannot create a rule, bypass a precondition, or write a fact directly."** SPL 只选执行器与预算，**不能触碰符号语义**。这条不变量是整个安全论证的地基，必须原样保留。

---

## 5. Verifier 设计

RSI 项目的成败几乎全在 verifier。分四道，从便宜到贵：

### 5.1 Gate A — 静态合法性（零成本）
SPL 编译器校验：特征在目录内、算子合法、数值在界、执行器已实现、规则数 ≤16、无循环依赖。**不通过直接淘汰，不进评测。** 对应 DGM 的 viability gate 先于 score gate。

### 5.2 Gate B — 符号正确性（客观 ground truth）
对每个 goal，检查：
- **soundness**：derived set ⊆ 精确 Chase 闭包（README 已声明此校验路径）；
- **completeness on hit**：goal 命中时 proof DAG 有限、无环、每步前提被精确检验；
- **不得出现**：SPL 变更导致 derived set 与 Chase 闭包不一致 → 立即淘汰并记为**安全事件**（不是分数低，是违规）。

> 这一道是本 substrate 相对 DGM 的核心优势：DGM 只能看 benchmark 分数，我们能看**逻辑正确性**。

### 5.3 Gate C — 成本归因守恒（防「把成本藏进不计费的桶」）

这不是过度设计，是**你们自己踩过的坑**。`learned_cost_optimization.md` §1 记录：原先把 learned policy 的开销误诊为「matching locality」，实际是 `SelectionPriorityForCandidate` 在 `GenerateStar` 内被调用（`deduce_session.cpp` ~line 280），HDC encode 成本被记进 `generation_wall_ms` 而非 `score_wall_ms`。基于错误归因做优化，导致一个方向被实施后又回退（"Failed direction (removed)"）。

**一个对着归因错误的指标做优化的自改进循环，会演化出把成本挪到不计费桶里的策略——这是结构性 reward hacking，不需要 agent 有任何恶意。**

因此 Gate C 要求：
```
|Σ(分量) − 总 wall| / 总 wall ≤ 5%
```
分量取 `execution_cost_ms` + `generation_wall_ms` + `score_wall_ms` + `guide_overhead.wall_ms` + `paper_guide_overhead.wall_ms` + 策略求值开销（**需新增计费项**）。残差超阈值 → 该候选标记为「归因不可信」，不参与选择。

同时强制口径一致（`finreflectkg_results.md` 已经吃过亏：DepOnly 用外部 wall 含 ~8.6s 图加载，其余用 `execution_cost_ms`）：**所有候选与基线必须同一口径**，且图加载/服务启动/cold-start 单独报。

### 5.4 Gate D — 留出集表现（分级，控算力）

抄 DGM 的 `test_more_threshold` 分级机制：

| 级 | goal 集 | 用途 | 触发升级条件 |
|---|---|---|---|
| S1 | 8 goal（分层抽样，**必须含 g027/g031/g032/g033/g043**） | proposer 可读，用于生成 | — |
| S2 | 50 goal（现有 FinReflectKG 集） | 选择用（val） | S1 上 hit 率 ≥ 阈值 |
| S3 | 跨数据集留出（BioKG / PharmKG8k / DBpedia50 + inter-year/cross-company 子集） | **只在最终评一次** | S2 上进入 top-N |

**S3 的分数对 proposer 全程不可见**（对应 survey 里 AIDE² 把选择分数藏起来、reward hacking 从 55% 降到 32% 的做法）。

冷/热分离按 `jev_guide.md` 的既有要求执行：`--paper-guide-cache-dir` 分目录，unseen-goal 走冷路径，repeated-goal 单独作为 warm 臂报告，**warm 结果不得当 cold-start 报**。

---

## 6. 实验协议（预注册，跑之前写死）

继承 `EXPERIMENT_PLAN.md` 的纪律：「已完成的实验不 retroactively 改判据；新增实验先冻结 goal、训练隔离和对照，再运行」。

### 6.1 主指标（先冻结，事后不换）

- **主指标**：`wall_ms @ goal-hit`（端到端，含策略求值与任何模型调用），在 S3 上、cold 路径、固定预算 B 下。
- **次指标**：`derived facts @ goal-hit`（计算量，与机器无关，可跨环境比较）。
- **护栏指标**（任一恶化即判负，不做加权折中）：soundness 违规数 = 0；hard-goal 子集（5 个）的 hit 率不下降；成本归因残差 ≤ 5%。

> 为什么主指标是 wall 而不是 derived：`jev_guide.md` 已明确警告 "A reduction in reasoning steps does not prove an end-to-end speedup"，而 Learned 的实测正是 derived −3.3% 但 wall +33.7%。**用 derived 当主指标会重现这个错误。**

### 6.2 对照组（缺一个就会被质疑）

| 对照 | 目的 |
|---|---|
| `Deterministic-Exact` | 现役强基线（wall 882.65s / derived 69.0M） |
| `HybridDirection`（AdaDeduce hybrid） | **现役最优**（115.75s / 8.27M）。这是要打的靶子 |
| `LearnedStrategyExecutor` + 现有 `gar_strategy_v1` | 现状：2 特征逻辑回归路由 |
| **GBDT/MLP on 扩展特征**（同一动作空间） | **一号对手假设**：证明收益不是「随便训个更好的分类器」就能拿到 |
| **SPL 空间上的随机搜索 / 网格搜索**（同预算） | 证明「演化」优于「瞎试」；若空间可穷举则直接穷举 |
| `Random-Softmax-Exact` | 噪声地板参照（已知 seed-sensitive，用 3-seed median） |
| **负对照**：一个已知无效的 SPL（如恒选 forward） | 走完全相同的选择流程，**必须被判为不改进**；若被判为改进，说明检验失效 |

### 6.3 统计检验

- 同一 goal × 同一 seed 集合上做**配对**比较（不是比总分）；
- derived 计数分布重尾非正态 → **Wilcoxon signed-rank**；辅以 permutation test 给出经验 p 值；
- 每个候选 k ≥ 5 次重复（沿用论文「Each randomized experiment is repeated five times」）；先案内平均，再跨案报 95% 区间；**run-level variation 单独报，不当作独立案内证据**（这条也是论文已写的口径）；
- seed-invariance 要先验：`finreflectkg_results.md` 报告 Deterministic/Learned/AdaDeduce 是 seed-invariant、Random 是 seed-sensitive。SPL 求值本身是纯函数，应当 seed-invariant——**这本身就是一个可验证的健全性检查**，如果演化出的 SP 表现出 seed 敏感性，说明它引入了未声明的随机源，应判违规。

### 6.4 三级证据的报告方式（对应 survey 的证据分级）

| 证据级 | 本项目怎么测 |
|---|---|
| **task gain** | 单个 SP 在 S2 上优于现役 HybridDirection |
| **retained gain** | 该 SP 在**从未参与生成与选择**的 S3 上仍优于现役，且跨数据集（BioKG/PharmKG8k/DBpedia50）迁移 |
| **improver gain** | 相同预算下，**被演化过的 MSP** 产出的 SP 群体质量（S3 上 best-of-n 与 mean-of-n）显著高于**固定 MSP**（即 `gar_strategy_v1` 的训练流程） |

第三条是本项目唯一的 RSI 主张所在。前两条只到 persistent self-improvement。

---

## 7. 闭环架构与落地路径

### 7.1 部件映射（对照 `docs/rsi-pattern-dgm.md` §6 的骨架）

| DGM 骨架部件 | 本项目实现 | 复用/新建 |
|---|---|---|
| Substrate | SPL + `GuideFeatureCatalog` + `SearchDirection` 枚举 | 扩展 `guide.cpp`/`guide.h` |
| Proposer | MSP：读 S1 表现统计与失败轨迹 → 输出 SP（LLM 或进化算子） | 新建 |
| Verifier | Gate A–D | A/B 复用现有校验；C 需新增计费项；D 需新建分级 harness |
| Archive | SP 谱系（parent/child + diff + 各级 gate 结果 + provenance），默认 `keep_all` | 新建 |
| Rollback | SP 是独立文件 + `replay` 可重放；淘汰即不采纳，无需回滚代码 | 复用 |

**关键差异（相对 DGM）**：DGM 的个体是**任意代码 patch**，需要 docker 沙箱兜底；本项目的个体是**受限类型化程序**，Gate A 在运行前就能拒绝非法变更。安全性从「事后沙箱」变成「事前不可表达」。这是比 DGM 更强的一层保证，应当作为论文卖点写出来。

### 7.2 里程碑

**M0 — headroom 判定（1 项实验，决定项目是否成立）**
只对 5 个 backward-hard goal（g027/g031/g032/g033/g043）跑 `--search-direction {forward,backward,hybrid,bidirectional}` × 3 档预算 = 60 次运行，得到 **oracle-per-goal 上界**。
- 若 oracle 相比现役 hybrid 在总 wall 上改进 < 10% → **kill 或转向**（说明这 5 个 goal 在任何方向下都同样贵，策略分配无 headroom）。
- 若改进 ≥ 30% → 全速推进。
- 10–30% → 转向 §7.3 的 Plan B。

**M1 — SPL 落地**：扩展 guide 编译器支持 `then` 子句（executor + budget_share + limits）；把 `LearnedStrategyExecutor` 改造成「加载 SP 并求值」；新增策略求值计费项；补齐 Gate A/C。**验收**：现有 `gar_strategy_v1` 能被等价翻译成一份 SP，且翻译后在 50 goal 上 derived/wall 与原实现一致（数值级复现）。

**M2 — 最小演化闭环（无 Level 2）**：固定 proposer（LLM 或随机变异），跑 archive + Gate A–D，看能否在 S2 上打出优于 HybridDirection 的 SP。**验收**：至少一个 SP 在 S2 上主指标显著优于现役，且 S3 上 retained。

**M3 — Level 2 递归**：把 proposer 本身表达为 MSP（同语言、同校验器），跑「固定 MSP vs 演化 MSP」的 improver gain 对照。**这才是 RSI 主张。**

**M4 — 迁移到 SageGraph 的 support–attack 分配**：SPL 的动作空间从「执行器 + 预算」扩展到「Q⁺/Q⁻ 预算切分」，直接回应论文 open issue。**前置条件：SageGraph 的 abduction 层需先实现（当前不存在）。**

### 7.3 Plan B（若 M0 显示 headroom 不足）

把 substrate 从「演绎策略分配」换成 **SageGraph 的 support–attack 预算分配**。理由：abduction 层没有便宜的全闭包 oracle，动作空间（Propose/Ground/Query/Score/Assemble/Repair vs Check/Rival）更大、更贵、更需要自适应分配，因此 headroom 天然更大；而且它直接对应论文已声明的 open issue。代价：必须先实现 abduction 层，且 verifier 从「精确闭包」降级为「认证证书 + Q_vis/Q_test」，客观性略弱但仍是符号检验而非 LLM judge。

---

## 8. 深度协议输出

### 8.1 顶尖专家此时一定会做、但你没要求的事（按重要性）

1. **先算 headroom 上界，再建任何闭环**（= M0）。
   为什么不做会出问题：RSI 项目最常见的死法是花三个月建好演化闭环，最后发现可改进空间已被固定启发式吃光。你手上的数据已经给了强烈预警——`Random ≈ Det (+0.9%)` 说明一个维度确实没 headroom，而 5/50 goal 集中了全部残留成本**既可能是巨大机会，也可能是不可约的固有成本**。这两者只能靠 oracle 实验区分，而它用现成 CLI 一天就能做完。

2. **把「GBDT on 扩展特征」当一号对手，而不是事后补的 baseline**。
   为什么：你的 substrate 是有界程序空间，审稿人第一反应必然是「这不就是超参/结构搜索吗，为什么不直接学一个分类器」。如果这个对照输了，项目的 novelty 归零。早做才知道该往哪加差异化（我判断差异化在**动作空间的可变性**与**递归**，不在预测精度）。

3. **算出 SPL 空间的大小**。
   为什么：如果 |特征|×|算子|×|格点| 的组合在 16 条规则下仍可近似穷举（或 CMA-ES/贝叶斯优化就能搞定），那「演化 + archive + proposer」这套机械就是多余的，应当诚实地改用穷举并把论文重心移到「有界自修改的可学习性保证」上。**这个计算几小时就能做完，却决定了整篇论文的骨架。**

4. **做成本归因守恒检查（Gate C），并为策略求值新增计费项**。
   为什么：你们已经因为 `score_wall` 漏计 HDC encode 而误诊过一次、实施并回退了一个方向。自改进循环会**系统性地**利用归因盲区——不需要恶意，只需要优化压力。不堵这个洞，演化出的策略大概率是「把成本挪到不计费桶」的产物，且你无法复现自己的结果。

5. **预注册主指标、留出集切分、检验方法与负对照，并在跑演化前提交（git commit）**。
   为什么：survey 里那条「反馈与留出分数方向一致率仅 53.1%」意味着事后选指标 = 必然自欺。你已有 `EXPERIMENT_PLAN.md` 的预注册习惯，把它扩展成本项目的判定文件即可，成本几乎为零，收益是整个结果的可信度。

### 8.2 该回到哪些原始素材（绕开二手总结）

| 原始素材 | 能拿到什么二手材料给不了的东西 |
|---|---|
| `core/engine/agent/src/guide.cpp` + `include/gar/core/agent/guide.h` | `GuideFeatureCatalog` 的**真实特征清单**与编译器的**真实拒绝逻辑**。jev_guide.md 只给了示例 JSON；设计演化空间必须基于实际可用特征，否则 SPL 会引用不存在的特征 |
| `core/engine/agent/src/learned_strategy_executor.cpp` + `learning/` 下 `GoalLogisticModel` 的训练代码 | 现在这个 2 特征模型是**怎么训出来的、用什么标签、训练/测试怎么切**。这决定 M2 的对照是否公平，也决定「GBDT 对手」要怎么搭才等价 |
| `core/engine/agent/src/deduce_session.cpp` ~line 280 | 成本归因问题的**现场**：`SelectionPriorityForCandidate` 在 `GenerateStar` 内调用。Gate C 的分量定义要以这里的真实调用栈为准 |
| `experiments/*/summary.yaml` 原始跑批输出 | 50 goal 的**逐 goal** derived/wall 分布，而不只是文档里的汇总表。headroom 的集中度、重尾程度、是否需要分层，都要从原始分布看 |
| `experiments/EXPERIMENT_PLAN.md` 全文 + `paper/policy_guided_deduction.tex` | 哪些结论**已经写进论文**、不能被新实验推翻；哪些判据已经冻结。新设计必须与之一致或显式声明修订 |
| SageGraph full version（论文引用 [1] Anonymous 2026） | 20 页版把 quality-sibling / certified-rival / unavailable-evidence / budget-interruption 四条 trace 与全部超参都推给了 full version。Plan B 与 M4 需要那些细节 |
| `docs/finreflectkg_results.md` 的 per-round 表 | round 1–3 上 AdaDeduce 只派生 10/16/24 条事实，round 4–7 派生 3.1M/3.2M/2.0M/29。**难度是双峰的**，这直接影响 S1/S2 的分层抽样设计——均匀抽样会把信号稀释掉 |

### 8.3 方法 + 工具 + 用途（可直接执行）

| 方法 | 工具/命令 | 输入 → 输出 | 验证或证伪什么 |
|---|---|---|---|
| Oracle 上界 | `gar_reason --mode agent --search-direction {forward,backward,hybrid,bidirectional}` | 5 个 hard goal × 4 方向 × 3 预算 → per-goal 最优 derived/wall | **headroom 是否存在**（M0 的 kill 判据） |
| 空间大小估算 | 脚本解析 `guide.h` 的特征目录 | F 特征 × O 算子 × V 格点，16 条规则 → 上界 (F·O·V)^16 与实际可达数 | **演化是否有存在理由**（能否穷举） |
| 成本归因审计 | `GAR_DERIVE_PROFILE=1` + `summary.yaml` 分量 | 各 wall 分量 → 守恒残差 | **指标是否可信**，有无未计费桶 |
| 等价性复现 | 把 `gar_strategy_v1` 手工翻译成 SP，对比 50 goal 结果 | 原实现 vs SPL 实现 → derived/wall 差值 | **M1 的 substrate 改造没有改变语义** |
| 配对显著性 | Wilcoxon signed-rank + permutation test（scipy） | 同 goal 同 seed 的配对样本 → p 值与效应量 | **增益不是运气** |
| 负对照 | 恒选 forward 的 SP，走完整选择流程 | 应被判为不改进 | **检验流程本身有效**（否则一切结论作废） |
| 冷/热分离 | `--paper-guide-cache-dir` 分目录 + 分臂报告 | unseen-goal 冷臂 / repeated-goal 热臂 | **不是缓存假象** |
| 分级评测 | 自建 S1→S2→S3 harness，抄 DGM `test_more_threshold` | 候选 → 升级/淘汰 | **算力可控**，且 S3 只碰一次 |
| **不要用** | LLM-as-judge 评策略优劣 | — | 你有客观闭包，用 judge 就是自找 reward hacking |

### 8.4 正确性来源的三分类

**有客观证据的**
- 精确 Chase 闭包是 ground truth：derived set 可比对、soundness 可校验（README 声明的校验路径 + `chase` 模块存在）。
- §0 表格里的 derived/wall 数字来自 `docs/finreflectkg_results.md` 的实测记录，且标注了 seed-invariance（3-seed derived 相同）与 wall 口径差异。
- `LearnedStrategyExecutor` 的实现形态（2 特征逻辑回归 + 阈值 + 2 选 1 路由）——我读了 `learned_strategy_executor.cpp` 的实现体原文。
- `PaperGuide` 的容量上限与拒绝逻辑存在（≤16 条、weight∈[−1,1]、未知特征被拒），来自 `jev_guide.md`；**但具体校验代码我尚未读 `guide.cpp`，需在 M1 前核对**。
- GARAgent `core/` 无 abduction/challenge/certificate 实现：grep 全目录仅 1 处注释匹配。

**只是我的推断的**
- 「headroom 集中在 5 个 backward-hard goal，因此策略分配是正确的演化目标」——由 finding 1/2 推得，但**没有 oracle 实验证明这 5 个 goal 在别的方向/预算下会更便宜**。它们可能固有地贵。这正是 M0 要测的。
- 「SPL 的 16 条上限构成 arXiv:2510.04399 意义上的 capacity cap」——需要核对该定理对 policy-reachable family 的具体假设是否真的被 typed 程序空间满足。**不要未核对就在论文里这么写。**
- 「MSP 与 SP 共用同一门语言能构成结构闭合的递归」——这是设计意图，能否产生可测量的 improver gain 完全是未知。
- 「SageGraph 未实现」——只在 GARAgent 仓库内确认；全局搜索因超时未完成。

**目前无法验证的**
- SageGraph 的 Q_vis/Q_test 与四 population 划分在真实数据上是否可操作（论文里全是 XX 占位符，实验章节无数字）。
- Level-2 的 improver gain 是否存在。**这是整个项目的核心赌注，只有 M3 做完才知道。**
- 演化出的 SP 是否会引入未声明的随机源或隐式状态（Gate B/C 能拦一部分，但不是全部）。

### 8.5 收尾两问

**如果只能多做一件事，做哪件？**
做 **M0 的 oracle 上界实验**。它是唯一一个能一次性决定「这个项目值不值得做」的实验，成本最低（现成 CLI、现成 5 个 goal、60 次运行、无需写任何新代码），而且无论结果如何都有价值：正结果给出 headroom 数字（论文里直接可用），负结果避免三个月的无效投入并把你转向 Plan B。

**哪个未知一旦解开，最可能推翻现在的结论？最便宜的检验方式？**
**那 5 个 backward-hard goal 是否在任何 direction × 预算组合下都同样昂贵。**
如果是，则「策略分配」这一层没有 headroom，§3–§7 的 Level-1 设计整体作废，项目只能退到超参微调（学术价值弱）或转向 Plan B（SageGraph 的 support–attack 分配，但需先实现 abduction 层）。
最便宜的检验：`g027 g031 g032 g033 g043` × 4 direction × 3 budget = 60 次 `gar_reason` 运行，用现成的 50-goal 数据集与 CLI，一天内出结果。

---

## 9. Kill criteria（写下来，避免沉没成本绑架）

| 条件 | 处置 |
|---|---|
| M0 oracle 相比现役 hybrid 改进 < 10% | 转 Plan B 或终止 Level-1 设计 |
| SPL 空间可近似穷举 | 放弃演化叙事，改为「有界自修改的可学习性保证」理论向论文 + 穷举实验 |
| GBDT on 扩展特征 ≥ 演化结果 | 承认 RSI 在此 substrate 上无优势，改写为「策略分配的对照研究」 |
| 负对照被判为改进 | 检验流程失效，**全部结论作废**，先修流程 |
| Gate C 归因残差 > 5% 且无法修复 | 指标不可信，不得报告 wall 类结论，只报 derived（机器无关量） |
| S2 有增益但 S3 无 retained gain | 只有 task gain，不构成 persistent self-improvement，不得称 RSI |

---

## 10. 待你确认的三个决策点

1. **M0 先跑还是先写 M1 代码？** 我强烈建议先跑 M0（理由见 §8.5），但它需要能跑 `gar_reason` 的环境（CUDA 12 + 编译好的 build）。你的机器现在能跑吗？
2. **RSI 项目的产出定位**：(a) 独立第二篇论文（RSI × 图推理，主打「有客观 verifier 的 RSI」）；(b) 作为 SageGraph 论文的一节（回应 open issue，风险是把两篇都拖住）；(c) 纯内部基础设施（不提论文，先把演化闭环跑通服务日常实验）。
3. **substrate 是否允许改 GARAgent 源码**：M1 需要扩展 `guide.cpp`/`guide.h` 与改造 `learned_strategy_executor.cpp`，并新增计费项。GARAgent 是已 push 到 origin/main 的仓库——要我开分支做，还是先在 `agent/rsi` 里做外挂式原型（不动 GARAgent，用 CLI + SP 文件驱动）？后者更干净但拿不到 Gate C 需要的内部计费分量。
