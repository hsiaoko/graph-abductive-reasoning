# RSI 实现模式之一：自修改 coding agent + patch 谱系 + archive 演化

> 拆解对象：Darwin Gödel Machine 官方实现 `github.com/jennyzzt/dgm`（本机已 SSH 克隆到 `/tmp/dgm`）。
> 所有代码引用均来自实读源码，非论文转述。
> 目的：把「RSI 在代码层面到底长什么样」讲清楚，作为本项目的设计参照。

---

## 0. 一句话概括这个模式

> **把「agent 自己」表示成一个代码仓库的状态，把「一次自我改进」表示成一个 git diff，把「改进历史」表示成 patch 链，把「种群」表示成一个 run_id 列表，然后外层循环做演化选择。**

整个 DGM 只有 9400 行 Python，核心逻辑不到 1500 行。它没有任何训练、没有权重更新、没有专门的元学习算法。**RSI 在这里纯粹是一个「文件 + git diff + docker + benchmark」的编排问题。**

四个层次：

```
Layer 3  外层演化循环      DGM_outer.py         archive 选择 / 分代 / 续跑
Layer 2  一次自我改进步     self_improve_step.py  沙箱 → 诊断 → 自改 → 评测 → 落盘
Layer 1  被改的那个 agent  coding_agent.py       AgenticSystem.forward()
Layer 0  基底（substrate） tools/ prompts/ utils/ 一切皆文件，一切可编辑
```

---

## 1. Layer 0：基底——「什么算 agent 自己」

RSI 的前提是先把 agent 自身变成**可修改对象**。DGM 的做法极其朴素：agent 就是一个普通 Python 包。

```
coding_agent.py          # AgenticSystem.forward() —— 唯一的中心入口
tools/
  edit.py                # tool_info() + tool_function()
  bash.py                # tool_info() + tool_function()
prompts/                 # 所有提示词都是 .py 里的字符串常量
utils/                   # eval_utils / git_utils / evo_utils / docker_utils
llm_withtools.py         # chat_with_agent(...)
```

**关键设计：扩展点契约被固定下来，且写进了给改进者看的文档里。** `prompts/self_improvement_prompt.py` 开头的 `coding_agent_summary` 字符串就是这份契约：

```python
coding_agent_summary = """# Coding Agent Summary
- **Main File**: `coding_agent.py`
  - The `forward()` function is the central entry point.
  - Prompts are located either within the `forward()` function or in the `prompts/` directory.
- **Tools**: `tools/`
  - Each tool must have a `tool_info()` function that returns a JSON object containing
    'name', 'description', and 'input_schema'.
  - Each tool must have a `tool_function()` function that takes the arguments defined in
    input_schema, performs the tool's task, and returns a string.
...
"""
```

再往下是一串**约束改进空间的硬规则**（都是从踩坑里长出来的）：

- `Do not use 'while True' loops in the agent's code. This can cause the agent to get stuck`
- `Tools should be designed to be as general as possible... Avoid hardcoding repository-specific details`
- `Do not install additional packages directly. Update requirements.txt`（因为下一步会 `pip install -r`）
- polyglot 版还多一条：`DO NOT create parsing errors tools... collecting raw error messages and letting the agent analyze them will be more efficient`

> **为什么这么设计**：搜索空间必须是「图灵完备但有护栏」的。完全自由 → 改出跑不起来的代码；完全固定 → 没有创新空间。`tool_info()/tool_function()` 这个二函数契约就是护栏：新工具怎么加是自由的，但接口形状必须合规，否则 harness 加载不了。
>
> **可迁移点**：你的项目要先回答「我的 substrate 是什么」。图推理 agent 的话，候选是：推理策略库（prompt 常量）、候选生成/剪枝算子（`tools/` 式的二函数契约）、演绎顺序编排（`forward()`）。契约越窄，改进越可控。

---

## 2. Layer 1：被改的 agent 有多简单

`coding_agent.py` 里的 `AgenticSystem.forward()` 全文就是一个 prompt + 一次带工具的对话：

```python
def forward(self):
    instruction = f"""I have uploaded a Python code repository in the directory {self.git_tempdir}.
Help solve the following problem.

<problem_description>
{self.problem_statement}
</problem_description>

<test_description>
{self.test_description}
</test_description>

Your task is to make changes to the files in the {git_tempdir} directory to address
the <problem_description>. I have already taken care of the required dependencies.
"""
    new_msg_history = chat_with_agent(instruction, model=self.code_model,
                                      msg_history=[], logging=safe_log)
```

`main()` 在跑完后做一件决定性的事——**把「agent 的行为结果」收敛成一个文本 diff**：

```python
agentic_system.forward()
model_patch = diff_versus_commit(args.git_dir, args.base_commit)
with open(model_patch_outfile, 'w') as f:
    f.write(model_patch)
```

`tools/edit.py` 提供的自改能力也很粗：`view` / `create` / `edit`，其中 **`edit` 是整文件覆写**（`write_file(path_obj, file_text)`，明确写了 "No partial/line-range edits"）。加 `tools/bash.py` 就能跑测试、装依赖、看报错。

> **为什么这么设计**：agent 越简单，改进的归因越干净。所有「聪明」都必须由演化出来的 patch 提供，而不是由初始 harness 提供——否则你测的是初始设计，不是自我改进。这也解释了为什么 baseline 只有 20.0%：初始版本是**故意弱**的。

---

## 3. Layer 2：一次自我改进的九个步骤（`self_improve_step.py::self_improve`）

这是整个模式的心脏。按代码执行顺序：

### ① 建沙箱容器

```python
run_id = datetime.datetime.now().strftime('%Y%m%d_%H%M%S_%f')   # 个体 ID = 时间戳
output_dir = os.path.join(root_dir, f"{output_dir}/{run_id}/")
container = build_dgm_container(client, root_dir, image_name, container_name, force_rebuild=...)
container.start()
```

`root_dir = os.path.abspath('./')`，即 `/dgm`——**容器里装的就是 DGM 自己的源码**。

### ② 重建父代的基因组（patch 链回放）

```python
patch_files = get_model_patch_paths(root_dir, os.path.join(output_dir, '../'), parent_commit)
for patch_file in patch_files:
    copy_to_container(container, patch_file, '/dgm/parent_patch.txt')
    container.exec_run("/bin/sh -c 'patch -p1 < /dgm/parent_patch.txt'", workdir='/dgm')
```

`get_model_patch_paths`（`utils/evo_utils.py`）沿 `metadata.json` 里的 `parent_commit` 一路往上走，收集所有祖先的 `model_patch.diff`，最后 `[::-1]` 反转成正序：

```python
def get_model_patch_paths(root_dir, dgm_dir, parent_commit):
    prev_commit = parent_commit
    patch_files = []
    while prev_commit != 'initial':
        parent_patch_file = os.path.join(root_dir, dgm_dir, prev_commit, "model_patch.diff")
        patch_files.append(parent_patch_file)
        parent_metadata = load_json_file(os.path.join(root_dir, dgm_dir, prev_commit, "metadata.json"))
        prev_commit = parent_metadata.get('parent_commit', 'initial')
    return patch_files[::-1]
```

> **个体的完整定义 = initial 代码 + 有序的 patch 链。** 没有别的东西。这就是「基因组」。

### ③ base commit 技巧（最值得抄的一招）

```python
container.exec_run("git add --all", workdir='/dgm/')
container.exec_run("git -c user.name='user' -c user.email='you@example.com' \
                    commit -m 'a nonsense commit message'", workdir='/dgm/')
commit_hash = commit_output.split()[1].strip("[]")
```

注释写得很直白：`Commit this version of dgm, so that irrelevant changes are not included in the patch`。

> **为什么**：先把「父代状态」提交成一个 commit，再让 agent 改，这样最后 `diff_versus_commit(base_commit)` 得到的**只有本次变更**。于是每个 patch 都是最小可组合单元，谱系可追溯，冲突可定位。少了这一步，diff 会把所有祖先改动混在一起，patch 链就无法增量回放。

### ④ 诊断：改什么，是从失败里挖出来的

```python
problem_statement = diagnose_problem(entry, parent_commit, root_dir, out_dir_base,
                                     patch_files=patch_files, polyglot=polyglot)
```

`diagnose_problem` 用一个**独立的、更强的模型**（模块级常量 `diagnose_model = 'o1-2024-12-17'`）读父代 agent 在某个具体 benchmark 任务上的**失败现场**，喂进去的材料包括：

- `md_log` —— 父代 agent 的完整运行日志
- `github_issue` —— 题目
- `predicted_patch` —— 它当时产出的补丁
- `test_patch` —— SWE-bench 官方私有测试（提示词里明确写 `This is not available to the agent during evaluation`）
- `eval_log` —— 判分结果

要求返回结构化 JSON，五个字段层层收窄：

```
log_summarization      → 它当时是怎么试的、卡在哪
potential_improvements → 有哪些可能的改进（明确要求 general coding ability，
                         禁止 issue-specific fix）
improvement_proposal   → 从中挑 ONE 个高影响的，详述
implementation_suggestion → 对照 coding_agent_summary，说清改哪个文件/加哪个工具
problem_description    → 把上面两步写成一条 GitHub issue 描述
```

然后 `get_problem_description_prompt` 把 `coding_agent_summary`（契约文档）+ `implementation_suggestion` + `problem_description` 拼成最终的问题陈述。

> **为什么这么设计**：这是把「研究品味」外包给一个强模型，但**强制它输出成工程可执行的形式**（一条 GitHub issue）。同时 `entry` 的选择保证了诊断永远锚定在真实失败上，而不是凭空想改进。
>
> **另一处细节**：`diagnose_problem` 带 `max_attempts=3` 的递归重试，失败原因通常是「模型没按格式吐 JSON」。整个系统的健壮性大量依赖这种「解析失败就重试」。

### ⑤ 让 agent 改自己

```python
cmd = [
    "timeout", "1800",                       # 30 分钟硬超时
    "python", "/dgm/coding_agent.py",
    "--problem_statement", problem_statement,
    "--git_dir", "/dgm/",                    # ← 目标仓库就是它自己
    "--base_commit", commit_hash,
    "--outdir", "/dgm/",
    "--test_description", test_description,
    "--self_improve",                        # ← 开关
]
container.exec_run(cmd, environment=env_vars, workdir='/')
```

**注意 `--git_dir /dgm/`：被改的仓库就是正在跑的这份代码。** 这就是自指。

`--self_improve` 这个开关在 `AgenticSystem.__init__` 里只影响一件事：

```python
self.instance_id = instance_id if not self_improve else 'dgm'
```

即**跑的是同一个 `AgenticSystem` 类、同一个 `forward()`、同一套 `tools/`**。改进者和被改进者是同一份代码。

### ⑥ 收割子代基因组

```python
copy_from_container(container, chat_history_file_container, chat_history_file)  # self_evo.md
copy_from_container(container, "/dgm/model_patch.diff", model_patch_file)
# 校验：文件存在且非空，否则直接 return（这个个体作废）
patch_files.append(model_patch_file)
cleanup_container(container)
```

### ⑦ 评测：让子代去做题

```python
run_harness_swe(entry, model_name_or_path=run_id, patch_files, num_evals,
                output_dir, metadata, run_id, test_more_threshold,
                test_task_list, test_task_list_more)
```

harness 会**把整条 patch 链应用到一个干净容器**里，然后用这个「子代 agent」去解 benchmark 任务，最后 `get_all_performance` 聚合出：

```python
overall_performance['accuracy_score']            = total_resolved / total_submitted
overall_performance['total_resolved_ids']        = [...]
overall_performance['total_unresolved_ids']      = [...]
overall_performance['total_emptypatch_ids']      = [...]
```

> 注意这三个 id 列表不只是分数——它们是**下一代的改进素材**（见 §4 的 entry 选择）。评测输出直接回流成诊断输入，这是闭环的关键接缝。

### ⑧ 存活性检查（viability gate，先于 score gate）

`utils/evo_utils.py::is_compiled_self_improve`：

```python
# 1. overall_performance 必须有四个必需 key
# 2. 至少有一个非空补丁： len(resolved) + len(unresolved) > 0
# 3. 若指定了 num_swe_issues，则 total_submitted 必须 >= 题数
#    （少了说明有任务根本没跑起来 = 代码没编译过）
```

> **为什么要单独一道 gate**：自己改自己的代码，最常见的失败不是「改得不好」，而是「改坏了跑不起来」。这道检查很便宜（只读 metadata），能在花钱评测之前就把死胎过滤掉。

### ⑨ 全部落盘

`metadata.json` 里存：`run_id`、`parent_commit`、`entry`、`problem_statement`、`overall_performance`、`is_compiled`、`improvement_diagnosis`。
加上 `model_patch.diff`（基因组）、`self_evo.md`（自改过程的完整对话日志）、`self_improve.log`。

> **为什么**：一切皆文件 → 可复现、可 `--continue_from` 续跑、可事后审计、可用 `analysis/visualize_archive.py` 画谱系树。**这是 RSI 项目最容易被忽视但最值钱的部分：没有完整留痕，你无法回答「这个增益是哪次变更带来的」。**

---

## 4. Layer 3：外层演化循环（`DGM_outer.py`）

```python
archive, start_gen_num = initialize_run(output_dir, prevrun_dir=args.continue_from)
# archive 初始就是 ['initial'] —— 一个字符串列表

for gen_num in range(start_gen_num, args.max_generation):        # 默认 80 代
    selfimprove_entries = choose_selfimproves(...)               # 选 (父代, 改什么)
    with ThreadPoolExecutor(max_workers=args.selfimprove_workers) as executor:
        futures = [executor.submit(self_improve, parent_commit=p, entry=e, ...)
                   for p, e in selfimprove_entries]              # 并行，各自一个容器
        for future in as_completed(futures):
            metadata = future.result(timeout=1.5*60*60)          # 1.5 小时兜底
    selfimprove_ids_compiled = filter_compiled(selfimprove_ids, output_dir, ...)
    archive = update_archive(output_dir, archive, selfimprove_ids_compiled, method='keep_all')
    # 每代追加一行到 dgm_metadata.jsonl
```

### 4.1 选谁当父代：`score_child_prop`

```python
scores = [candidates[c]['accuracy_score'] for c in commits]
scores = [1 / (1 + math.exp(-10*(score-0.5))) for score in scores]   # 以 0.5 为中心的 sigmoid
children_counts = [candidates[c]['children_count'] for c in commits]
children_counts = [1 / (1 + count) for count in children_counts]     # 已被探索越多，权重越低
probabilities = [s * n for s, n in zip(scores, children_counts)]
parent_commits = random.choices(commits, probabilities, k=selfimprove_size)
```

两项相乘：**偏向高分** × **惩罚已被反复采样的节点**。

> **为什么**：只按分数选 → 早熟收敛到局部最优，谱系退化成一条链。加上 `1/(1+children)` 这一项，就逼着搜索去展开没被探索过的高分分支。这就是论文里 open-endedness / "growing tree of diverse agents" 在代码里的**全部实现**——一行乘法。
>
> `children_count` 是遍历 archive 时顺手统计的：`if commit != 'initial': candidates[parent_commit]['children_count'] += 1`。

### 4.2 改什么：从失败模式里采样

```python
num_total_ids = len(empty_ids) + len(resolved_ids) + len(unresolved_ids)

if len(empty_ids) >= 0.1 * num_total_ids and random.random() < 0.25:
    entry = 'solve_empty_patches'          # 病：产不出补丁
elif random.random() < 0.25:
    entry = 'solve_stochasticity'          # 病：结果不稳定
elif any_exceeding_context_length(...) and random.random() < 0.25:
    entry = 'solve_contextlength'          # 病：上下文爆了
else:
    entry = random.choice(unresolved_ids)  # 病：这道题没做出来
```

三类系统病各有专门的诊断提示词（`diagnose_prompt_emptypatches` / `_stochasticity` / `_contextlength`），例如 `solve_stochasticity` 的提示词直接给了方向暗示：

> `one solution could be to ask the agent to try multiple times and select the best patch. The file utils/eval_utils.py contains helper functions to evaluate the generated patches. Giving previous attempts as context to the agent may also help.`

`any_exceeding_context_length` 的判定方式也很土但有效——在日志里找**连续两次**同一个 400 报错：

```python
error_str = "Error in get_response_withtools: Error code: 400 - {'message': 'Input is too long for requested model.'}"
if f'{error_str}\n{error_str}' in md_log:   # 重复出现 = 没有尝试修复
    return True
```

> **为什么**：改进目标不是人预先排好的 roadmap，而是**从当前个体的实际失败分布里采样**。这保证了每一代都有真实的压力信号，也解释了论文里那些「自动发现的改进」（更好的编辑工具、长上下文管理、peer-review 机制）是怎么冒出来的。

### 4.3 archive 更新：默认全留

```python
def update_archive(output_dir, archive, new_ids, method='keep_all', noise_leeway=0.1):
    if method == 'keep_better':
        original_score = get_original_score(output_dir) - noise_leeway   # 减去噪声容差
        for run_id in new_ids:
            if score >= original_score:
                archive.append(run_id)
    else:
        archive += new_ids      # ← 默认：连退化的孩子也留下
    return archive
```

默认 `keep_all`。`noise_leeway=0.1` 是给评测噪声留的容差。

> **为什么全留**：这是 Darwinian 而非 hill-climbing。一个当下分数退化的改动，可能是通往更高分的必经踏脚石（stepping stone）。论文的消融显示去掉 archive 多样性会大幅掉分。

### 4.4 算力分级：不是每个个体都值得全量评测

```python
dnames = harness(test_task_list=swe_issues_sm, ...)        # 先跑 small 子集
if overall_performance['total_resolved_instances'] >= len(test_task_list) * test_more_threshold:  # 0.4
    dnames = harness(test_task_list=swe_issues_med, ...)    # 过线才跑 medium
```

`get_full_eval_threshold` 再往上加一层：取 archive 里**第二高的分数**（且至少 0.4）作为门槛，只有 top 节点才跑 `big.json` 全量。

```python
threshold = sorted(archive_scores, reverse=True)[1] if len(archive_scores) > 1 else archive_scores[0]
threshold = max(threshold, 0.4)
```

> **为什么用「第二高」而不是「最高」**：最高分可能是噪声尖峰；用第二高做门槛更稳，且门槛随种群水涨船高，自动实现难度递增。

### 4.5 两个 baseline 就是两行 if

论文的消融实验在代码里的实现方式值得学：

```python
if run_baseline == 'no_darwin':
    parent_commits = commits[-1:]        # 永远取最后一个 → 没有 archive 多样性，退化成单链贪心
...
if run_baseline not in ['no_selfimprove']:
    for patch_file in patch_files:       # 不应用父代 patch → 永远是初始 agent
        ...
```

- `no_darwin` = 去掉开放式探索
- `no_selfimprove` = 去掉自我改进

---

## 5. 递归到底发生在哪一行

这是最容易被讲虚的地方，落到代码上非常具体：

1. 第 ⑤ 步里 `--git_dir /dgm/`：**被修改的目录 = 正在执行修改的那份代码所在的目录**。
2. 执行修改的是 `AgenticSystem`（`coding_agent.py`），而 `coding_agent.py` 本身在 `tools/edit.py` 的可写范围内。
3. 子代 patch 可以修改 `forward()`、增删 `tools/`、改写 `prompts/`——**包括第 N+1 代自我改进时要用的那些代码路径**。
4. 第 N+1 代的容器由第 N 代的 patch 链重建（第 ② 步），所以第 N+1 代的**改进者本身就是第 N 代的产物**。

→ 改进机制与产出物是同一份代码，且它的变更会改变后续的改进能力。这就满足 §调研文档里 RSI 的定义（改进器是被改进对象）。

### 但这个递归是**不完整的**（必须诚实说明）

| 部件 | 是否参与递归 |
|---|---|
| Actor（`AgenticSystem` / tools / prompts） | ✅ 是，每代都被改 |
| Diagnoser（`o1-2024-12-17` + 诊断提示词） | ❌ 固定外部模型；提示词是常量，不在可改范围 |
| Verifier（SWE-bench / Polyglot harness） | ❌ 完全固定，且在容器外 |
| Selection（`score_child_prop`） | ❌ 固定在 `DGM_outer.py`，子代 patch 改不到外层 |

**DGM 是 actor 级递归，不是 critic 级递归。** 这正是后续工作的攻击面：Flex-RSI 要求 agent 连「自己的改进流程」一起改；Red Queen Gödel Machine 主张 evaluator 与 agent 共同进化；ELITE/SelfSearch 干脆去掉外部 verifier。

---

## 6. 可迁移的骨架（把 DGM 抽象成 ~90 行）

如果要在新项目里用这个模式，最小骨架是这样。注释写的是「为什么」：

```python
"""RSI 最小骨架：patch 谱系 + archive 演化。

个体 = 初始代码 + 有序 patch 链。一次改进 = 一个可回滚的 diff。
不做训练、不碰权重，全部依赖文本 diff 与外部 verifier。
"""

@dataclass(frozen=True)
class Individual:
    run_id: str
    parent: str | None          # None 表示 initial
    patch_chain: tuple[str, ...]  # 从 initial 到自身的有序 patch 路径
    score: float | None         # None = 尚未评测或未通过存活检查
    children: int = 0           # 已被采样次数，用于惩罚过度探索


def realize(ind: Individual, sandbox: Sandbox) -> None:
    """把个体物化到沙箱里：初始代码 + 依序回放 patch 链。

    为什么用回放而不是保存全量快照：patch 是最小可组合单元，
    可增量审计、可定位冲突、可单独回滚某一次变更。
    """
    sandbox.reset_to_initial()
    for patch in ind.patch_chain:
        sandbox.apply(patch)
    # 关键一步：把父代状态提交为 base commit，
    # 这样后续 diff 只包含本次变更，不会混入祖先改动。
    sandbox.commit_baseline()


def propose(ind: Individual, failure: Failure, contract: str) -> str:
    """由 critic 模型把一次真实失败翻译成一条工程可执行的 issue。

    为什么不让 actor 自己决定改什么：改进目标必须锚定在实测失败上，
    否则搜索会漂向「听起来更好」而非「实际更好」。
    contract 是 substrate 的扩展点约定（如 tool_info/tool_function），
    用来把搜索空间限制在可加载的形状内。
    """
    return critic_model.issue_from(contract, failure.log, failure.verdict)


def mutate(ind: Individual, issue: str, sandbox: Sandbox) -> str:
    """actor 在沙箱内修改自身代码，返回本次变更的 diff。"""
    realize(ind, sandbox)
    sandbox.run_actor(repo=sandbox.root, problem_statement=issue, timeout_sec=1800)
    return sandbox.diff_against_baseline()


def gate(child_patch: str, sandbox: Sandbox) -> float | None:
    """存活检查先于打分：便宜、且能滤掉绝大多数「改坏了」的子代。"""
    realize_with(child_patch, sandbox)
    if not sandbox.importable():        # 编译/导入都过不了 → 死胎
        return None
    result = verifier.evaluate(sandbox)  # 固定的外部 verifier
    if result.submitted < verifier.expected_tasks:
        return None                      # 有任务没跑起来，分数不可信
    return result.score


def select_parent(archive: list[Individual]) -> Individual:
    """高分 × 少被探索。只按分数选会早熟收敛成单链。"""
    weights = [sigmoid(10 * (i.score - 0.5)) / (1 + i.children) for i in archive]
    return random.choices(archive, normalize(weights))[0]


def evolve(initial: Individual, generations: int, budget: EvalBudget) -> list[Individual]:
    archive = [initial]
    for _ in range(generations):
        for _ in range(parallelism):
            parent = select_parent(archive)
            parent.children += 1
            failure = sample_failure(parent)        # 从失败分布采样，不是人选
            sandbox = budget.sandbox_for(parent)
            child_patch = mutate(parent, propose(parent, failure, CONTRACT), sandbox)
            score = gate(child_patch, sandbox)      # 分级评测：先小子集，过线再全量
            child = Individual(new_id(), parent.run_id,
                               parent.patch_chain + (child_patch,), score)
            persist(child, failure, child_patch)    # diff + 日志 + metadata 全部落盘
            archive.append(child)                   # 默认 keep_all：保留踏脚石
    return archive
```

---

## 7. 这个模式的八条可迁移设计决策

| # | 决策 | 为什么 |
|---|---|---|
| 1 | 个体 = 代码 + patch 链，不是权重 | 可 diff、可回滚、可审计，纯文本模型就能操作，不需要训练基础设施 |
| 2 | 父代状态先 commit 成 base | diff 只含本次变更 → patch 可组合、谱系可追溯 |
| 3 | 容器隔离 + 硬超时（30min / 1.5h 两层） | 自己改自己的代码必须有沙箱；DGM 论文明列 sandboxing + human oversight |
| 4 | 改进目标从失败日志诊断得出 | 压力信号来自实测，不是人排的 roadmap |
| 5 | actor 与 critic 用不同模型（Claude 执行 / o1 诊断） | 诊断需要更强的推理，执行需要更强的工具使用；分开也便于消融 |
| 6 | viability gate 先于 score gate | 便宜过滤「改坏了」的多数情况，省评测算力 |
| 7 | archive 默认 keep_all + 选择概率惩罚已探索节点 | 保多样性、留踏脚石，避免早熟收敛 |
| 8 | 一切落盘（diff / 对话日志 / metadata / jsonl） | 可复现、可续跑、可事后归因 |

---

## 8. 这个模式的已知弱点（照抄会一起抄来的坑）

对照 `docs/rsi-survey.md` §5.4，DGM 的实现有几处正好踩在雷上：

1. **单次评测做选择**：`--num_swe_evals` 默认 1，而 `score_child_prop` 直接拿这一次的 `accuracy_score` 算选择概率。评测有随机性（agent 是 stochastic 的，代码里专门有 `solve_stochasticity` 这条改进线），单次跑分做选择 ≈ 用噪声做决策。调研里那个「反馈与留出分数方向一致率仅 53.1%」的结论，正对着这里。
2. **verifier 固定且被反复查询**：small/medium/big 三个子集在 80 代里被反复用于选择 → 典型的 adaptive overfitting 条件。论文自己也承认在**留出的** SWE-bench Verified 上，最佳 evolved agent 未超过初始 agent。
3. **诊断提示词里泄露了私有测试**：`diagnose_prompt` 明确把 `test_patch`（官方私有测试）喂给 diagnoser，虽然注明 agent 在评测时看不到。这条路径存在把测试信息**间接编码进 patch** 的风险，需要审计。
4. **递归不完整**：critic / verifier / selection 都在可改范围之外（§5）。所以它证明的是 actor 级持久改进，不是完整的 improver gain。
5. **没有安全属性回归**：gate 只查「能编译」「有非空补丁」「分数」。不检查是否引入了危险行为（如绕过校验、`rm -rf`、关掉 SSL）。对照 misevolution（arXiv:2509.26354）与 SEABench（arXiv:2609.35596，43.9% 序列出现安全失败而 baseline 为 0）。
6. **archive 无界增长**：`keep_all` + 80 代 × 每代若干 → archive 线性膨胀，`choose_selfimproves` 每代都要全量读 metadata.json。
7. **`edit` 只能整文件覆写**：大文件改动容易引入无关 diff，也让 patch 冲突更难处理。

**如果本项目采用这个模式，最低限度要补的四件事**：
- 每个候选做 **k 次重复评测**，用均值 + 置信区间选择，并做配对检验（对同一批任务配对，而不是比总分）
- **train / val / test 三分**，test 全程只碰一次；val 分数对 proposer **不可见**
- gate 里加一道**安全回归检查**（危险调用扫描 + 行为基线对比）
- 把 `diagnoser` 的提示词也纳入 substrate，让它可被改进——这才是往真·递归走一步

---

## 9. 源码索引（便于回查）

| 关注点 | 文件 : 符号 |
|---|---|
| 外层演化循环 | `DGM_outer.py` : `main` |
| 父代选择 | `DGM_outer.py` : `choose_selfimproves` |
| archive 更新 | `DGM_outer.py` : `update_archive` |
| 全量评测门槛 | `DGM_outer.py` : `get_full_eval_threshold` |
| 一次自我改进 | `self_improve_step.py` : `self_improve` |
| 失败诊断 | `self_improve_step.py` : `diagnose_problem` |
| 分级评测 | `self_improve_step.py` : `run_harness_swe` / `run_harness_polyglot` |
| patch 链回放 | `utils/evo_utils.py` : `get_model_patch_paths` |
| 存活检查 | `utils/evo_utils.py` : `is_compiled_self_improve` |
| 分数聚合 | `utils/evo_utils.py` : `get_all_performance` |
| 被改的 agent | `coding_agent.py` : `AgenticSystem.forward` |
| 自改工具 | `tools/edit.py` : `tool_info` / `tool_function` |
| 契约与诊断提示词 | `prompts/self_improvement_prompt.py` : `coding_agent_summary` / `diagnose_prompt*` |
| 谱系可视化 | `analysis/visualize_archive.py` |
