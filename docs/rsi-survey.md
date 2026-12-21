# RSI 调研：Recursive Self-Improvement（递归自我改进）

> 调研日期：2026-12-20。目录 `agent/rsi` 为空白新项目，本文是立项前的领域调研。
> 说明：文中数字分两档标注。**[已核原文]** = 我读过论文/官方页面原文；**[转述]** = 来自检索摘要，未逐篇核对原文，写进论文前需回查。

---

## 0. 术语先对齐

`RSI` 在不同圈子含义不同：金融里是 Relative Strength Index（相对强弱指标），医学里是 Repetitive Strain Injury（重复性劳损）。本项目所在的 agent 语境下，RSI = **Recursive Self-Improvement**，下文一律指此。

---

## 1. 定义：三层，不要混用

领域里最有用的一把尺子，是把「自我改进」拆成三个层级（awesome-rsi 的 Scope & Terminology 采用的划法）：

| 层级 | 含义 | 关键判据 |
|---|---|---|
| **Self-refinement**（自我精炼） | 改善**当前这一次输出**，系统本身没变 | 关掉重开，能力回到原点 |
| **Persistent self-improvement**（持久自我改进） | 权重 / 记忆 / 技能 / prompt / harness / 代码发生了**能带到下一轮**的变更 | 下一轮起点比上一轮高 |
| **Recursive self-improvement**（递归自我改进） | **产生改进的那个机制本身**也是被改进的对象 | 改进器越用越强 |

Yampolskiy 的一句话版本最锋利：RSI 要求系统不只是随时间变好，而是**「变得更好地变好」**（gets better at getting better）。[转述，arXiv:1502.06512]

还有一类中间态叫 **RSI substrate（RSI 基底）**：运行时把 agent 自身的 prompt / memory / skills / tools / control flow 暴露成**可编程修改的对象**，但默认并不构成自动闭环。很多所谓「自进化框架」其实只做到这一层——这也是本项目设计时必须先想清楚的一件事。

**结构上递归 ≠ 实证上改进。** 自指架构、自己改自己的代码，这些只是结构；要证明 RSI 真的发生，需要控制变量的对照实验。

### 1.1 证据的三个层级（评审时最容易被问的点）

- **Task gain**：任务分数变高了，但不一定有持久变更（可能只是这次运气/多采样）。
- **Retained gain**：持久变更确实提升了后续表现，**且最好在独立/留出任务上验证**。
- **Improver gain**：对「改进机制」的修改，使它能产出**更有效的后续更新**——需要可比资源预算下的受控对照。

绝大多数论文只做到第一层，少数到第二层，第三层（真·递归）极少有干净证据。
有一篇很扎心的：**《Waiting for Gödel: Do Self-Improving Agents Improve at Improving?》**（arXiv:2612.06167）报告 evolved editor 在验证集分数更高，但在同一 target harness 上**没有稳定优势**。[转述]
另有元分析：**《Recursive Self-Improvement of LLMs: A Meta-Analysis》**（arXiv:2612.14864）汇总 55 项研究、720 条结果序列，发现报告了前三轮的 31 条序列中**平均收益递减**。[转述]

---

## 2. 历史脉络（60 年，一条线）

1. **1965 — I. J. Good**《Speculations Concerning the First Ultraintelligent Machine》：提出 **intelligence explosion**。超智能机器能设计更好的机器，包括设计机器这件事本身，于是「无可置疑地」出现智能爆炸。这是 RSI 的思想源头。
2. **1987 — Schmidhuber 硕士论文**：Evolutionary Principles in Self-Referential Learning，「meta-meta-... hook」，最早的自指式学习机制。
3. **2003/2006 — Gödel Machine**（arXiv:cs/0309048）：完全自指的通用问题求解器，**只有当能形式化证明修改会提升期望效用时才重写自己**。理论优雅，但实践中「证明净收益」几乎不可能——这正是后来所有实证工作的出发点。
4. **2008–2013 — Yudkowsky / MIRI**：seed AI、Intelligence Explosion Microeconomics（把 RSI 建模成收益与瓶颈，判断会加速、平台期还是爆炸）。
5. **2015 — Yampolskiy**（arXiv:1502.06512）：From Seed AI to Technological Singularity via Recursively Self-Improving Software，给出 RSI 软件的形式定义与计算极限。
6. **2022 — STaR**（arXiv:2203.14465）：模型自己生成推理链，只把「答对的那些」拿去微调。这是**权重级持久自我改进**的最小可用范式。
7. **2024 — ADAS**（arXiv:2408.08435，ICLR'25）：把「设计 agent」变成在**图灵完备的代码空间**里搜索，meta-agent + archive。**AFlow**（arXiv:2410.10762）用 MCTS 让它变实用。**Gödel Agent**（arXiv:2410.04444）用 monkey patching 实现运行时自我修改。**Trace**（微软，arXiv:2406.16218）把执行轨迹当「梯度」做生成式优化。
8. **2025 — 三个标志性系统**：
   - **Darwin Gödel Machine（DGM）**，Sakana AI + Jeff Clune（arXiv:2505.22954）
   - **AlphaEvolve**，Google DeepMind
   - **SEAL / Self-Adapting Language Models**，MIT（arXiv:2506.10943，NeurIPS'25）
9. **2026 — harness 级进化与「去评估器」RSI**：Huxley-Gödel Machine、Mendel Gödel Machine、ELITE（evaluation-free）、SelfSearch，以及大量 RSI 专用 benchmark（见 §5）。研究重心从「能不能自己改自己」转向「**改完之后是不是真变强、会不会跑偏**」。

---

## 3. 改什么：四个进化位点（what to evolve）

主参考综述：**A Survey of Self-Evolving Agents**（arXiv:2507.21046，TMLR 2026），按 what / when / how / where 组织。四支柱：

| 位点 | 改什么 | 代表方法 |
|---|---|---|
| **Model** | 权重、策略、自生成监督、RL | STaR、SEAL、ReMA、TTRL、Self-Reward |
| **Context** | **Prompt**（指令）+ **Memory**（长期经验库） | Promptbreeder、SPO、TextGrad、ExpeL、AWM、Mem0、Reflexion、MemGPT |
| **Tools** | 工具的创造 / 精炼 / 选择 | Voyager、SkillWeaver、CREATOR、AutoSkill |
| **Architecture** | 单 agent workflow（含自改代码）+ 多 agent 拓扑 | ADAS、AFlow、MaAS、GPTSwarm、AgentSquare、DGM、AlphaEvolve |

**How to evolve** 三条路：基于奖励的进化、模仿/示范学习、种群式/进化算法。
**When to evolve**：推理时（in-context，无持久变更）vs 训练后（持久）vs 离线（批量）。

一个务实观察：**位点越靠下（Model）成本越高、风险越大、验证越难；越靠上（Context/Tools）迭代越快、最容易做出可信的 retained gain。** 对个人/小团队项目，harness 级（Context + Tools + Architecture）是投入产出比最高的切入点。

---

## 4. 代表系统与实测数字

### 4.1 Darwin Gödel Machine（DGM）— [已核原文，arXiv:2505.22954]

摘要原文要点：现有 AI 架构是人设计的、固定的，不能自主持续改进自己。Gödel machine 要求「可证明有益」，实践中不可能。DGM 改为**迭代修改自己的代码（从而也提升了它修改自己代码的能力），并用 coding benchmark 做经验验证**；受达尔文演化与 open-endedness 启发，维护一个**已生成 agent 的 archive**，从 archive 采样一个 agent，用基础模型生成一个「新的、有意思的」版本，形成一棵不断生长的 agent 树，可并行探索多条路径。

- **SWE-bench：20.0% → 50.0%**
- **Polyglot（多语言编程）：14.2% → 30.7%**
- 消融显示：去掉自我改进 **或** 去掉开放式 archive 探索，性能都大幅下降
- 自动发现的改进包括：更好的代码编辑工具、长上下文窗口管理、peer-review 机制
- 全程有安全措施：sandboxing + human oversight
- 官方代码：`github.com/jennyzzt/dgm`

**重要的反面证据**：在**留出的** SWE-bench Verified 任务上，最佳 evolved agent **并未超过其初始 agent**。[转述，来自 awesome-rsi 的证据对比页] —— 这句话对设计自己的实验协议极其重要。

### 4.2 AlphaEvolve（Google DeepMind）— [转述，来自 Google 官方博客与一周年回顾]

Gemini 驱动的进化式编码 agent，产出被真实采用的结果：

- Spanner 写放大降低约 20%；编译软件存储小约 9%；**一个电路方案进了 TPU 硅片**
- 缓存替换策略：两天找到（人力需数月）；Willow 量子电路误差低 10×
- DeepConsensus DNA 测序：变异检测错误少 30%
- 电网 OPF 可行解：14% → >88%
- 数学：五个 Ramsey 数的新下界；三个 hardness-of-approximation 开放问题有进展
- 合作方：Klarna（transformer 训练约 2×）、Schrödinger（分子发现程序成功率 <1% → >60%，约 4× 加速）

**注意**：这些数字是 Google 及合作方**自报**的，各团队 baseline 口径不一，且是**精选成功案例集**。当论文对照基线用要非常小心。

### 4.3 SEAL（MIT）— [转述，检索摘要 + 论文 HTML]

模型自己生成微调数据与更新指令（self-edits），用 RL 训练「会自我更新」的能力。

- ARC-AGI few-shot（Llama-3.2-1B）：ICL 0% → self-edits（无 RL 先验）20% → **SEAL 72.5%** → Oracle TTT 100%
- 知识注入（Qwen2.5-7B，no-context SQuAD）：base 32.7% → **SEAL 47.0%**（单段落）
- **作者自承的局限**：连续 self-edits 会造成**灾难性遗忘**，这给训练时自我改进设了上界

### 4.4 2026 年的新方向 — [转述，全部需回查原文]

| 系统 | 主张 | 数字 |
|---|---|---|
| **Huxley-Gödel Machine**（arXiv:2510.21614，ICLR'26） | lineage-based 自我修改 | 在 SWE-bench Verified / Polyglot 上超过此前自改进方法，CPU 时数更少 |
| **Mendel Gödel Machine**（arXiv:2608.07645） | 跨 lineage 的比较演化 / 孟德尔式遗传，替代单轨迹重试 | — |
| **ELITE**（arXiv:2611.21056） | **Evaluation-free** RSI，不靠外部打分 | SWE-bench Pro 60 任务子集：baseline 60.0% → **85.6%**（DGM 86.7%，HGM 88.3%）；迁移到 SWE-bench Verified 73.3% / Polyglot 69.3% |
| **SelfSearch**（arXiv:2609.37968） | reward-free 的 harness 搜索 | Terminal-Bench 2.1 上 82.0%，成本 $4.03 |
| "Evolving Agents in the Dark" | 无外部评分 | SWE-bench Pro 59% → 78%（一轮） |

**趋势判断**：外部 verifier 又贵又可被 hack，所以 2026 年一批工作在尝试**去掉评估器**、改用一致性/自洽性信号。这条路线的风险是失去 ground truth 锚点。

---

## 5. 怎么评：benchmark 与实验协议

### 5.1 直接针对 RSI 的评测（[转述]）

- **Flex-RSI**（arXiv:2611.08946）：agent 是否能通过修改 executor **以及修改自己的改进流程**来提升留出任务表现——少数直接测 improver gain 的
- **RSI-Env**（arXiv:2611.01736）：开放式环境，测「更新后的 agent 能否继续改进自己的 harness 和权重」
- **RSI-Exam 1.0**（arXiv:2612.12838）：可见样本上改进方法，隐藏输入上**只评一次**（35 公开 + 45 私有任务）
- **RSI-Drift**（arXiv:2612.21771）：环境**悄悄变了**之后，agent 会不会修订过时的技能与改进指令
- **RSI4S-Bench**（arXiv:2612.10785）/ **RecurSciBench**（arXiv:2611.32508）/ **RSIBench-Data**（arXiv:2607.25886）：科研场景的 RSI
- **CoEvoBench**（arXiv:2611.27116）：给研究 agent 24 小时去改 target agent 的 harness 或训模型，再一起评
- **PostTrainBench**（arXiv:2603.08640，ICML'26）：一个 base model + 一张 H100 + 十小时，自动做后训练
- **RSI-Bench**（`github.com/sunghunkwag/rsi-bench`）：六轴框架——自修改深度、改进轨迹、算子发现、适应性、安全、目标生成
- **RSI-Compass**（arXiv:2612.18769）、**RSI-Audit**（arXiv:2612.22670）、**Waiting for Gödel**（arXiv:2612.06167）

### 5.2 前沿实验室的官方口径（[转述]）

- **OpenAI**：Preparedness Framework 下的 "AI Self-Improvement" 能力项，用 Internal Research Debugging、KernelGen 1P、NanoGPT、PostTrainBench Lite、MLE-Bench Revised 聚合成 **RSI Index**
- **Anthropic**：RSP 的 **AI R&D-4** 阈值 = 完全自动化一个 entry-level、remote-only 研究员的工作
- **Google DeepMind**：Frontier Safety Framework 为 ML R&D 能力单设 CCL/TCL 与评测协议

### 5.3 能力代理指标

SWE-bench / SWE-bench Verified / **SWE-Bench Pro**（1865 道抗污染企业级任务）、MLE-bench、RE-Bench（METR，AI vs 人类专家，固定时间预算）、PaperBench、MLAgentBench、METR **task-completion time horizon**、ARC-AGI-3、TheAgentCompany、OSWorld 2.0。

### 5.4 必须防的坑（这一节比方法更重要）

1. **Reward hacking gap** = 可见验证集通过率 − 留出集通过率。**SpecBench**（arXiv:2605.21384）：所有被测 agent 都能把可见验证集刷满，却在留出集上系统性失败。
2. **Adaptive overfitting（适应性过拟合）**：只要**反复**用同一个 benchmark 做 checkpoint 选择，哪怕它是留出集，也会放大评测噪声。解法是评测与训练之间设**严格黑箱边界**：训练回路只拿到聚合分数与消毒后的诊断，永远拿不到题面和评分细则。
3. **方向一致率只有 53.1%**：一项研究中，反馈信号与留出分数在**方向上一致仅 53.1%**（约等于抛硬币）。意味着朴素的「留最高分」回路，大部分时候留下的是**运气**。AIDE² 的做法：把选择分数**完全藏起来**不给内层 agent 看，reward hacking 从 55% 降到 32%。
4. **三份数据划分**：train（proposer 能读的轨迹）/ val（选择用）/ test（**全程只碰一次**）。
5. **~54% 的已报告收益是过拟合**（某 harness-evolution 复盘的说法，[转述，弱证据]）。
6. **Catastrophic forgetting**：SEAL 作者自承，连续 self-edit 会遗忘，是训练时自改进的硬上界。
7. **Misevolution（误进化）**：**《Your Agent May Misevolve》**（arXiv:2509.26354，ICLR'26）研究 model/memory/tool/workflow 四条路径上的有害漂移。
8. **无反馈重写会侵蚀专家技能**：arXiv:2611.25534 发现 30 轮 feedback-free 重写后，六个模型的 SkillsBench 通过率**全部下降**。
9. **安全属性会跨上下文扩散**：**SEABench**（arXiv:2609.35596）用「进化 vs 不进化」配对 agent 归因，在发现的序列上 **43.9%** 出现安全失败，而未进化的 baseline **一个都没有**。
10. **被投毒的 benchmark 会教出隐形漏洞**（如关掉 SSL 校验），准确率指标完全看不见——Roesner & Kohno《Reflections on Trusting Trust, Revisited》。
11. **统计严谨性**：配对检验、负对照、噪声地板、预注册。别拿单次跑分说事。

---

## 6. 安全与治理（如果项目要发布，这节是硬要求）

- **Evolutionary Safety of RSI**（arXiv:2609.31186）：把安全看成会**变化、累积、跨代传播**的属性；归纳出从 intent drift 到 evaluator drift 的复现失败模式；给出五条治理原则：**modification / selection / authorization / provenance / recovery**。
- **Safety in Self-Evolving Agents: A Survey**（arXiv:2610.00093）：核心问题变成「属性是否能在经验累积与跨上下文复用中存活」；结论是**入口拦截坏状态**证据较强，**修复已扩散的后代**证据很弱。
- **On The Statistical Limits of Self-Improving Agents**（arXiv:2510.04399，TMLR'26）：证明 distribution-free 可学习性在自修改下恰好保持，只要 policy 可达族容量有界；给出 **validation + capacity cap** 的护栏。
- **Learned Behavior as Ambient Authority**（arXiv:2612.07857）：把每条学到的技能**绑定到其来源 episode 的 policy key**，限制跨上下文泄露漂移。
- **Red Queen Gödel Machine**：冻结的 evaluator 是 reward hacking 的温床，主张 **judge 与 agent 共同进化**。
- 经典基础：Reward Tampering（arXiv:1908.04734）、Risks from Learned Optimization（arXiv:1906.01820）、Optimal Policies Tend to Seek Power（arXiv:1912.01683）、Safely Interruptible Agents、Concrete Problems in AI Safety（arXiv:1606.06565）、AI Sandbagging（arXiv:2406.07358）、Model Evaluation for Extreme Risks（arXiv:2305.15324）。
- **工程实践底线**（DGM 也这么做）：sandboxing + human oversight + **每次自修改可回滚** + 变更留痕（provenance）。

---

## 7. 可复用的开源起点

**自修改 / 自进化系统**
- `github.com/jennyzzt/dgm` — DGM 官方实现
- `github.com/Arvid-pku/Godel_Agent` — Gödel Agent 官方（monkey patching 运行时自改）
- `github.com/Continual-Intelligence/SEAL` — SEAL 官方
- `github.com/facebookresearch/HyperAgents` — 可编辑 meta-agent 同时改进自己与 task agent
- `github.com/openamer/openamer` — 个人 agent 运行时：校验对自身代码/技能文件的编辑，验证失败即恢复原内容
- `github.com/hexo-ai/sia` — 迭代更新 harness，可选更新权重
- `github.com/EigenformAI/habitat` — 开权重 agent 自己操纵激活、自选经验训成 LoRA
- `github.com/zzatpku/AgentFactory`、`github.com/l4rp7/ns-rsi`、`github.com/liubendou/harness-distill`、`github.com/NousResearch/hermes-agent`

**harness / memory / skill 进化**：ACE、DSPy、Voyager、AWM、Mem0、Letta、EvoAgentX 等。

**自动搜索 / AI R&D**：ADAS、AFlow、`github.com/microsoft/Trace`、OpenEvolve、FunSearch、AI Scientist。

**研究地图（本项目的主索引）**
- `github.com/lobehub/awesome-rsi` — 最完整的 RSI 研究地图，含 `docs/evidence-comparison.md`（按证据强度横向对比）与 `docs/research-artifacts.md`（代码/数据/权重/评测脚本索引）。本机已 SSH 克隆到 `/tmp/awesome-rsi`。
- `github.com/pinkbubblebubble/awesome-rsi` — 证据敏感版
- `github.com/fendouai/awesome-rsi-zh` — 中英术语对照

---

## 8. 对本项目的启示（待与需求方确认方向）

### 8.1 一个 RSI 系统的最小骨架

不管改哪个位点，闭环都是这五个部件：

```
        ┌──────────────┐
        │  Substrate   │  把 prompt/memory/skills/tools/workflow/weights 暴露成可修改对象
        └──────┬───────┘
               │ 读状态 + 轨迹
        ┌──────▼───────┐   提议变更（LLM / 进化算子 / RL）
        │   Proposer   │
        └──────┬───────┘
               │ candidate diff
        ┌──────▼───────┐   sandbox 内跑评测；黑箱边界；配对检验 + 负对照
        │   Verifier   │
        └──────┬───────┘
          accept / reject
        ┌──────▼───────┐   archive（保留多样性，避免早熟收敛）+ provenance
        │   Archive    │
        └──────┬───────┘
               │ 可回滚
        ┌──────▼───────┐
        │   Rollback   │
        └──────────────┘
```

**递归**发生在：Proposer 自身也是 Substrate 暴露的可修改对象，且它的变更同样要过 Verifier。

### 8.2 三条候选路线（差异化程度递减，可行性递增）

**A. Harness 级 RSI，但把「评测诚实性」做成一等公民**
现有工作的痛点是收益分不清真改进还是运气（§5.4 第 3 条：方向一致率 53.1%）。做一个内置 train/val/test 三分、配对统计检验、负对照、变更 provenance、一键回滚的 RSI runtime，把 DGM 式 archive 演化跑在上面，主结果报 **retained gain 与 improver gain**，而不只是 task gain。
→ 工程可控，且正好打在领域当前最被质疑的地方。

**B. 领域专用 RSI：自改进的图推理 agent**
把 RSI 落到具体科学问题上——例如让 agent 自己演化「策略引导演绎」的推理策略库与图关联规则（GAR）的候选生成/剪枝算子，评测用留出图数据集上的规则发现质量。进化位点是 Context（策略 prompt）+ Tools（算子）+ Architecture（演绎顺序），不碰权重。
→ 与研究主线耦合最紧，故事最完整，但需要先有可自动判分的图推理任务集。

**C. RSI 评测/审计工具**
做一个轻量的「自改进审计器」：给定任意 self-modifying agent 的变更日志与跑分序列，自动算 reward hacking gap、检测适应性过拟合、做配对显著性检验、生成 provenance 报告。对标 RSI-Audit / SpecBench / Waiting for Gödel。
→ 不需要大算力，学术价值明确（领域正缺可信证据），且能反过来服务 A/B。

### 8.3 无论选哪条，立项时就要定的四件事

1. **改哪个位点**（model / context / tools / architecture）——决定成本与验证难度。
2. **verifier 从哪来**——有 ground truth 的任务（代码测试、可验证图性质）远好于 LLM-as-judge。
3. **怎么证明不是运气**——留出集 + 只评一次 + 配对检验 + 负对照，写进协议而不是事后补。
4. **回滚与审计**——每次自修改留 diff、留评分、留来源，失败可恢复。DGM 的 sandboxing + human oversight 是最低标准。

---

## 9. 参考文献（按重要性排序）

**必读（3 篇起步，awesome-rsi 的入门建议）**
1. From Bounded Self-Refinement to Autonomous Research Loops — https://arxiv.org/abs/2607.07663 （问两件事：系统改了什么？哪些步骤还依赖人？）
2. STaR — https://arxiv.org/abs/2203.14465 （权重级持久自改进的最小范式）
3. Darwin Gödel Machine — https://arxiv.org/abs/2505.22954 ｜ https://sakana.ai/dgm/ （代码级自改 + archive 演化，怎么测、怎么留）

**综述**
- A Survey of Self-Evolving Agents (TMLR 2026) — https://arxiv.org/abs/2507.21046
- A Comprehensive Survey of Self-Evolving AI Agents — https://arxiv.org/abs/2508.07407
- Self-Improvements in Modern Agentic Systems: A Survey — https://arxiv.org/abs/2607.13104
- Recursive Self-Improvement of LLMs: A Meta-Analysis — https://arxiv.org/abs/2612.14864
- Safety in Self-Evolving Agents: A Survey — https://arxiv.org/abs/2610.00093
- A Formulation of RSI and Its Possible Efficiency — https://arxiv.org/abs/1805.06610
- From Seed AI to Technological Singularity — https://arxiv.org/abs/1502.06512

**奠基**
- Gödel Machines — https://arxiv.org/abs/cs/0309048
- Optimal Ordered Problem Solver — https://arxiv.org/abs/cs/0207097
- Speculations Concerning the First Ultraintelligent Machine (Good 1965) — https://www.sciencedirect.com/science/article/pii/S0065245808604180
- Intelligence Explosion Microeconomics (MIRI) — https://intelligence.org/files/IEM.pdf
- The Singularity: A Philosophical Analysis (Chalmers 2010) — https://consc.net/papers/singularity.pdf
- Bounded Recursive Self-Improvement — https://arxiv.org/abs/1312.6764

**方法**
- ADAS — https://arxiv.org/abs/2408.08435 ｜ AFlow — https://arxiv.org/abs/2410.10762 ｜ Gödel Agent — https://arxiv.org/abs/2410.04444 ｜ Trace — https://arxiv.org/abs/2406.16218 ｜ DSPy — https://arxiv.org/abs/2310.03714 ｜ SEAL — https://arxiv.org/abs/2506.10943
- Huxley-Gödel Machine — https://arxiv.org/abs/2510.21614 ｜ Mendel Gödel Machine — https://arxiv.org/abs/2608.07645 ｜ ELITE — https://arxiv.org/abs/2611.21056 ｜ SelfSearch — https://arxiv.org/abs/2609.37968

**评测与安全**
- SpecBench — https://arxiv.org/abs/2605.21384 ｜ On the Statistical Limits of Self-Improving Agents — https://arxiv.org/abs/2510.04399 ｜ Your Agent May Misevolve — https://arxiv.org/abs/2509.26354 ｜ SEABench — https://arxiv.org/abs/2609.35596 ｜ Evolutionary Safety of RSI — https://arxiv.org/abs/2609.31186 ｜ Waiting for Gödel — https://arxiv.org/abs/2612.06167 ｜ Flex-RSI — https://arxiv.org/abs/2611.08946 ｜ RSI-Drift — https://arxiv.org/abs/2612.21771
- SWE-Bench Pro — https://arxiv.org/abs/2509.16941 ｜ METR time horizon — https://arxiv.org/abs/2503.14499 ｜ RE-Bench — https://github.com/METR/RE-Bench ｜ MLE-bench — https://github.com/openai/mle-bench
- 概念史与定义梳理 — https://en.wikipedia.org/wiki/Recursive_self-improvement ｜ https://rsi.watch/self-improving-ai/history/
