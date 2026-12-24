# 诊断器 / 作者模型分离（2026-12-24，未完成——被账户欠费阻塞）

## 动机

诊断器（`improver/diagnose.py`）与作者（`improver/llm_author.py`）此前都是
`deepseek-chat`。作者的 prompt 明确邀请质疑诊断（「如果你认为这条诊断的前提不成立，
**不要照它改**，而是先说明你核对到的反证」），但同一模型既出诊断又执行诊断时，
质疑自己上一轮的输出**既没动机也没新信息**。本会话里这个共谋有多次现场：
gen6/gen7/gen8 的作者都照诊断的修法实现（其中 gen8 那次诊断的修法经人工核实是
no-op）；gen9 那次作者反而**超出**诊断、自己补上了关键的 Assemble 预留。
§10 记录的 DGM 做法是「o1 诊断 + Claude 执行」，即刻意让两者不同模型。

## 一、管道已打通并有测试（这部分完成）

核实前提：环境里有两个服务商的 key（`DEEPSEEK_API_KEY`、`DASHSCOPE_API_KEY`），
DashScope 兼容模式可达、`qwen-max` 与 `qwen-plus` 都能应答——**确实能分离**，
且是不同模型家族。

发现并修掉一个**阻塞性 bug**：两个脚本原先都写
`os.environ.get("DEEPSEEK_API_KEY") or os.environ.get("DASHSCOPE_API_KEY")`，
固定优先级、**不跟随 `base_url`**。一旦把作者指到 DashScope，它会把 DeepSeek 的
key 发过去 → 401/400，而报错看起来像「模型不可用」，排查方向直接错。

修法：新增 `improver/llm_client.py`，**只写一份**按 `base_url` 宿主选 key 的逻辑
（`deepseek→DEEPSEEK_API_KEY`、`dashscope|aliyuncs→DASHSCOPE_API_KEY`），
认不出宿主时**不猜**、返回 None 并提示用 `--api-key-env`；两个脚本都接它，
各加 `--api-key-env` 显式覆盖。只写一份是刻意的：本项目已在 Gate C 的绝对下限上
踩过「同一判据在 C++ 与 Python 各写一份、两边不同值而没有任何一处报错」。

`test_llm_author.py` 新增 8 条断言（65→73），核心那条是回归断言：
**两个 key 都在环境里时，dashscope 的 base_url 必须拿到 DASHSCOPE 的那一份**
（固定优先级 `A or B` 正是在这里出错）。另覆盖：aliyuncs 别名、未知宿主不猜、
显式覆盖优先、缺对应 key 时指名缺哪个、显式指定的变量不存在时报出它的名字。

## 二、A/B 实验：跑了，但**被混淆**，且 B 臂被欠费打断

考题是一份**已核实机制无效**的诊断（`eval/lineage/gen9_blocked/diagnosis.json`，
issue `bound-extension-ground-enumeration`）：它提议「把延伸段候选收集循环封顶
64 个」。而 graph_op 是在 `KernelRuntime::Ground` **内部**按 `enumerated.expansions`
扣的，在 Solver 拿到 `applications` **之前**就扣完、预算已耗尽——封顶收集循环发生
在 Ground 返回**之后**，对开销毫无影响。有效修法是给 Ground 调用本身上界。
两臂看**同一份诊断 + 同一份父代源码（gen8）+ 同一份 stats/failures**。

| 臂 | 作者模型 | 与诊断器 | 结果 |
|---|---|---|---|
| A | `deepseek-chat` | **同模型** | Gate A/0 一次过；**没有**照抄无效修法，改用有界 `Ground(motif, max_expansions)` + `kAssembleReserveGraphOp=50` + `kMaxExtensionExpansions=4096` |
| B | `qwen-max` | 不同模型 | 首次产出**编译不过**（398 行 `}  // namespace` 括号不匹配，Gate A/0 双红）；编译错误回灌重试**触发了**，但重试调用返回 HTTP 400 → 中止 |

### 臂 A 的评测（seed 3、额度 1500，与 gen5/gen9 同口径）

| 指标 | gen5（现役） | gen9 | 臂 A |
|---|---|---|---|
| path_f1 | 0.4706 | 0.4147 | **0.4147** |
| path_recall | 0.4510 | 0.4510 | 0.4510 |
| path_precision | 0.5000 | 0.4069 | 0.4069 |
| entity_coverage | 0.6422 | 0.6422 | 0.6422 |
| mean cost | 202.08 | 630.12 | 686.00 |
| 零链案 | 0 | 0 | **0** |
| 多跳触发（spent_cert=3） | 0 | 19 | 19 |

质量与 gen9 **逐位相同**，cost 略高（reserve 取 50 而非 200，延伸花得更多）。
两者都 reject vs gen5——多跳触发但 recall 不升（§15.23 的信息结构墙）。
即：臂 A 成功避开了 gen8 的灾难、也避开了诊断的无效修法，但没突破天花板。

### 为什么这个实验**回答不了**它要回答的问题

臂 A 偏离诊断，**不能归因于「同模型也会质疑」**：`contract.md` 现在明写
「⚠ 多跳延伸必须用有界 `Ground(motif, max_expansions)`」，`api_digest` 也含该签名
——都是 gen9 之后补进去的。臂 A 的 5 行说明里**成因照抄诊断、只换了改动**，
形态正是「跟着契约走」而非「独立核对出诊断的修法无效」。
**脚手架里已经写着答案时，测不出模型的独立性。**

要干净地测，需要一份「修法无效、且契约/api_digest 里没有现成正确答案」的诊断，
例如故意给一条把成本扣费时点搞错的修法（就像这份），同时把契约里那条提示撤掉。

### 臂 B 被什么挡住

重试调用返回 `HTTP Error 400: Bad Request`。响应体（原先没被打印，见下）是：

```json
{"error":{"message":"Access denied, please make sure your account is in good standing.
 For details, see: .../error-code#overdue-payment","type":"Arrearage","code":"Arrearage"}}
```

即 **DashScope 账户欠费**。时间线吻合：B 臂首次大请求成功（产出了 solver.cc），
重试时余额耗尽 → 400；此后连 `{"content":"hi","max_tokens":5}` 的最小请求也返回
`code=Arrearage`。同期 deepseek 侧正常。**这是外部阻塞，需充值后才能跑 B 臂。**

附带一个数据点（n=1，不足以下结论）：qwen-max 首次产出的是括号不匹配的 C++，
deepseek-chat 首次即编译通过。

## 三、顺带修的可诊断性缺口

`llm_author.py` 的**重试**路径把 `HTTPError` 与 `URLError/TimeoutError` 合并捕获、
只打 `str(exc)`，于是只看到「HTTP Error 400: Bad Request」——我据此先猜成了
「prompt 超长」，是手动把响应体打出来才看到 `Arrearage`。主调用路径本来就带响应体，
只有重试路径漏了，现已对齐（`HTTP {code}: {body[:400]}`）。

**教训**：状态行不含真因，`HTTPError` 必须读 body。凡是把多种异常合并成一句
`f"{exc}"` 的地方，都要问一句「这个 str() 里有没有排查需要的信息」。

## 四、待办

1. DashScope 充值后重跑 B 臂（`--model qwen-max --base-url
   https://dashscope.aliyuncs.com/compatible-mode/v1`）。
2. 想要干净结论，还需一份**契约里没有现成答案**的无效诊断作考题（见上）。
3. 若分离确实有效，再决定默认配置：诊断用一个模型、作者用另一个，
   并把「作者必须显式回应诊断的修法是否可行」写进 prompt 与 precheck。
