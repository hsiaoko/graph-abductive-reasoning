# Kernel API 契约：设计说明

> 日期：2026-12-21。对应代码：`kernel/include/rsi/kernel/*.h`、`kernel/tests/solver_contract_probe.cc`。
> 上游依据：`docs/architecture.md`（架构基准）、`docs/paper.pdf`（形式化规格）。
> 语言方案：**A′** —— Kernel 与 Solver 用 C++，Improver / eval / data 用 Python。

---

## 1. 这一批交付了什么

Kernel 的**冻结表面**（narrow waist），五个头文件：

| 文件 | 内容 | 谁依赖它 |
|---|---|---|
| `types.h` | 词汇表：标识符、读法、谓词种类、裁决状态、五类 objection、**三值 Score**、成本分量 | 全部 |
| `language.h` | GAR 语言对象：Predicate / Pattern / Rule / Binding / **Motif** / Observation / Objection / Witness / CertificateRef / AdjudicationEntry / Chain / **Answer / Solution `(a,C,D)`** | 全部 |
| `metric.h` | **Metric 接口与注册槽位**、`MatchQuery`（窄查询接口）、`MatchCount{count, exhaustive}`、`MetricContext`、容量上限常量 | Solver（实现）、Kernel（校验） |
| `solver_api.h` | **窄腰**：`SchemaView` / `LedgerView` / `StateView` 三个只读视图 + `GuidanceRequest`/`GuidanceResponse` + `SolverApi`（Solver→Kernel，含 `RequestGuidance`）+ `SolverBase`（Kernel→Solver） | Solver |
| `harness_api.h` | 评测侧：`Instance` 声明、`ObjectiveSpec`、`K1Components`、`RunResult`、`InstanceLoader` + `LoaderRegistry`、`Harness` | **仅 eval/，Solver 禁止 include** |

外加一份契约探针 `kernel/tests/solver_contract_probe.cc`。

**没有**实现：全部是声明。实现是下一批。

---

## 2. 七个设计决定与理由

### 2.1 三值 `Score`，不用 `std::optional<double>`

论文对 unknown 的规定是硬的：

> Without validated controls, `d_ctrl` is unknown, **not zero**.
> If any component of `Q_s` is unknown, `Q_s` is unknown.
> **Unknown quality is not treated as zero.**

`optional<double>` 在调用点极易被 `value_or(0.0)` 悄悄降级——而这正是论文禁止的行为，且降级后不会报错，只会让选择偏向错误方向。

所以 `Score` **不提供到 `double` 的隐式转换**，取值只能经 `as_optional()`，合并规则由 `CombineLinear` 统一实现「任一 unknown → 整体 unknown」。

另外 `kUnknown` 与 `kError` 必须分开：unknown 是「证据不足」的**合法状态**（对应 `Pending`），error 是「度量实现有缺陷」的**故障**。混用会让实现 bug 伪装成合法的未知。

`Score::Value` 对越界输入返回 `Error` 而**不是夹取到 [0,1]**——夹取会掩盖 bug。

### 2.2 capability 隔离靠「不提供」，不靠约定

R3 要求演化空间内的任何东西不得看见 golden label。三层执行：

1. **文件边界**：`harness_api.h` 持有 golden 访问权，`solver_api.h` 不 include 它。已用 `g++ -H` 验证（§5）。
2. **接口省略**：`SolverApi` 里没有任何方法能取到 golden、`A⁻_test`、`Q_test`。`Finalize` 返回 `FinalizeResult`（K2），**不返回 K1 分数**。
3. **按声明填充**：`MetricContext` 的各指针按 `MetricDescriptor::requires_set` 填充，未声明者为 `nullptr`。度量拿不到它没声明的能力。

第 3 层是最强的：它让「偷看」在类型层面就需要先伪造声明，而声明是 Kernel 静态校验的对象。

### 2.3 Metric 由 Kernel **索取**，不由 Solver 注册

```cpp
virtual std::vector<std::unique_ptr<Metric>> MakeMetrics() = 0;   // Kernel 调 Solver
```

而不是 `SolverApi::RegisterMetric(...)`。

理由：注册顺序、静态校验、容量上限检查必须全在 Kernel 手里。若由 Solver 主动注册，它可以通过注册顺序或重复注册绕过 `kMaxMetrics`。

**超限时 Kernel 拒绝整个 Solver（Gate A），而不是静默截断**——截断会让演化压力转向「挤掉别的 metric」，那是比超限更难发现的退化。

### 2.4 LLM_reason 的调用经 Kernel，不由 Solver 直发 HTTP

四个理由，缺一不可：

1. **计费**：论文把 model calls 列为 B 的分量，绕过 Kernel 就绕过账本
2. **缓存 key**：必须含 `(goal condition, schema fingerprint, solver_version, prompt_version)`。GARAgent 的 `jev_guide.md` 已记录只按 goal 索引的缺陷形态；在演化循环里那会让第 n+1 代命中第 n 代的响应，**测出的 fitness 是假的且不会被任何正确性检查发现**
3. **冷/热分离**：演化期 fitness 必须走冷路径，这个开关要在 Kernel 手里，否则 Solver 可以偷偷用热缓存刷分
4. **capability 隔离**：prompt 上下文由 Kernel 组装，才能确保 golden 不进入

这是 A′ 里**唯一跨语言**的地方：Kernel（C++）经进程边界把请求交给 Python 侧的 LLM 客户端。请求与响应都是 POD，不含推理语义。

`SolverBase::Identity` 里的 `solver_version` 明确要求是 **patch 链的哈希，不是递增整数**——递增整数在 archive 分叉时会碰撞。

### 2.5 `Invalidate` 只接受成因，传播逻辑在 Kernel

```cpp
virtual void Invalidate(const std::string& cause) = 0;
```

Solver 报成因，Kernel 执行依赖失效传播（撤销陈旧后代证书、重开受影响目标、保留未受影响 sibling、幂等）。

若把传播交给 Solver，它就可以**选择性不传播**——保留对自己有利但已失效的证书。这是 R1 的一个具体漏洞形态。

### 2.6 搜索预算与预留预算分成两个方法

```cpp
virtual bool Charge(CostComponent, double) = 0;            // B − B_s
virtual bool ChargeFinalization(CostComponent, double) = 0; // B_s
```

而不是一个方法加标志位。理由：让「挪用 B_s 做搜索」在代码层面就显眼，Gate A 的扫描器可以直接查 `ChargeFinalization` 的调用点是否只在定稿路径上。

`min_charge_epsilon`（ε > 0）由 Kernel 强制：申报小于 ε 会被抬到 ε。这是论文终止性证明的前提（严格预算进展），**不能交给 Solver 自觉**，否则一个不 Charge 的循环就绕过了终止性。

### 2.7 目标函数写在 `Instance` 声明里，不写在代码里

`ObjectiveSpec` 属 Instance 声明（Improver 不可生成，R3）。

其中 `use_quality` 需要能被设为 `false` 并记录理由——因为 Σ_tr = ∅ 且数据集无 controls 时 `Q_s` 恒为 unknown，目标退化为纯 coverage + 成本。这是**实例相关的合法退化**，必须显式声明，不能让实现里悄悄 fallback。

同理 `accept_valid_alternatives`：论文说 `An independent graph checker also accepts valid, target-linked alternatives`，在我们的架构里这等价于 **K2 通过 + target-linked**，所以不需要单独实现一个 alternative 判定器——K2 就是它。

---

## 3. 与论文术语的对齐点（易错处）

| 术语 | 本实现 | 陷阱 |
|---|---|---|
| **Motif** | `Motif = (Rule, Binding θ)`，θ 是**部分**绑定 | ⚠ 与 GARAgent `core/agent/motif.h` 同名但语义不同：那边是「rule index + 完整 grounding」（一个 ground action）。两处代码不可互换 |
| **local checked** | `ApplicationState::kLocallyChecked` | 不是第四种裁决，只是中间态；certified 要求依赖闭包全部接受 |
| **pruned** | `RejectCause::kPruned` | 与 `kRefuted` 必须分开：剪枝**不是**逻辑反驳，`it may reduce candidate recall` |
| **certificate** | `CertificateRef`（不透明句柄） | Solver 只能持有与传递，**不能构造**。否则它能自行宣布自己的链已认证 |
| **D** | `std::vector<AdjudicationEntry>` | `⟨id, object, kind, state, witness, versions, order⟩`；R4：不进 fitness |
| **五类 objection** | 封闭枚举 | Solver 可发明新的构造与排序方式，**不能发明第六类**（需 Kernel 支持，走 §11.1 人工路径） |
| **四种谓词** | 封闭枚举 | 同上，Solver 不能发明第五种谓词，否则 Kernel 无法求值 |

`Reading::kTrusted` 在 Σ_tr = ∅ 的本版里永不出现，但**保留在枚举中**：Kernel 是通用的，Σ_tr 是否为空属 Instance 声明。删掉它会让 Kernel 与实例耦合，换数据集就要改 Kernel。

---

## 4. 已知的不完美（诚实记录）

1. **`MetricDescriptor::unknown_rule` 是自然语言声明，无法静态强制。** Kernel 能做的是：对内置 metric 用测试覆盖其 unknown 路径（探针已覆盖「缺能力 → Error」与「Error 不携带数值」两条）；对新 metric 要求逐 metric 消融（论文 Exp-2：`remove one measure at a time`），消融能暴露「本该 unknown 却返回了值」。这是三值语义唯一的薄弱点。

2. **`MatchQuery` 的窄接口限制了新 metric 的表达力。** 它只提供两个计数原语加一个 population 访问器。需要新图查询原语的 metric（例如按证书 DAG 深度打分）必须改 Kernel，走 architecture.md §11.1 的人工审计路径。这是刻意取舍：新原语改变了「什么可计算」，属可信基变更，不该由演化产出。代价是 Improver 的 metric 空间被这组原语框住——如果日后发现它太窄，扩它是一次 Kernel 版本升级，不是一次演化。

3. **`AttributeCompare::constant` 用 `std::string` 承载。** 理由：属性类型来自 metadata S，是实例相关的；在语言层固化类型会让 Kernel 与 schema 耦合。代价是每次比较都要解析一次，需要在实现层缓存解析结果。

4. **`Binding` 用线性查找。** 查询变量数是个位到十几，建哈希表的常数开销更高，且 Binding 会被大量拷贝（每个 ground 应用一个）。若后续 profiling 显示这里是热点，再换。

### 4.1 已修掉的两条（原列于此，2026-12-21 重构后移除）

- ~~`SolverApi` 与 `GuidanceApi` 是两个基类（mixin）~~ → `RequestGuidance` 并入 `SolverApi`，mixin 删除。mixin 存在的理由是「无法在已定义类里追加纯虚函数而不破坏 ABI」，但 ABI 当时尚无外部消费者，唯一调用方是自己的探针。同时把 `GuidanceRequest`/`GuidanceResponse` 从 `SolverBase` 里移出——它们属 Solver→Kernel 方向，却嵌在 Kernel→Solver 的类里，位置错了，而这正是 mixin 别扭的根源。
- ~~`kCostComponentCount = 6` 硬编码，改动要三处同步~~ → 改为从哨兵 `kCount` 推导，追加新分量自动更新；哨兵引入的非法枚举值由 `IsValidCostComponent` 在边界处挡住。`CostComponentName` 一并删除（只有声明，全仓库无定义无调用）。

---

## 5. 验证

pin 已固化为脚本，不再是散在文档里的命令：

```bash
scripts/check_kernel_contract.sh      # 全绿退出 0，任一 RED 退出 1
```

七项检查：

| # | 检查 | 当前结果 |
|---|---|---|
| 1 | 七个头文件各自自包含（`-fsyntax-only -Wall -Wextra`） | GREEN |
| 2 | 契约探针编译 + 链接（`-Wpedantic`） | GREEN |
| 3 | 探针运行期 6 条断言 | GREEN（退出码 0） |
| 4 | `harness_api.h` 在探针 include 树中出现次数 = 0 | GREEN |
| 5 | `solver/` 下无文件 include `harness_api.h` | GREEN（目录尚不存在，规则在生成代码落地时生效） |
| 6 | `ValidateInstance` 行为测试 | GREEN（15 条断言） |
| 7 | `Graph` / `SymbolTable` 行为测试 | GREEN（43 条断言） |
| 8 | `ClaimTextCoverage` 行为测试 | GREEN（16 条断言） |

合计 74 条断言。

**负向测试**（证明检查有牙，而不是永不失败的摆设）：

| 注入的违规 | 结果 |
|---|---|
| 探针追加 `#include "rsi/kernel/harness_api.h"` | 第 4 项 RED，脚本退出码 **1** |
| 新建 `solver/bad.cc` 含同一 include | 第 5 项 RED，报出违规文件路径 |
| `ValidateInstance` 开头注入 `return true` | 第 6 项 RED，**12 条断言 FAIL**，退出码 **1** |
| `GetAttribute` 改成缺失时 `*out = 0.0; return true` | 第 7 项 RED，**3 条断言 FAIL**，退出码 **1** |
| `ClaimTextCoverage` 改成区间长度求和而非并集 | 第 8 项 RED，重叠区间用例得到 **1.5000** 对期望 1.0000，退出码 **1** |
| 每次还原后复跑 | 全 GREEN，退出码 **0** |

三条值得记的细节：

1. 恒真守卫下，那两条「应被接受」的用例**仍然通过**。所以只测「合法输入被接受」是空断言，必须配上「每条非法输入都被拒」。
2. `GetAttribute` 那条注入的正是论文附录 B 禁止的 bug（证据不可得被当成 0）。它被 3 条断言同时抓到，说明这条不变量在测试里有多处锚点，不是单点覆盖。
3. 第一次做第 8 项的负向测试时，我注入的代码语法有误，RED 来自**编译失败**而不是断言失败。那一次不能算证据，重做成可编译的注入后才成立。**「检查变红了」不等于「断言抓到了 bug」**，这两件事要分开确认。

脚本里「编译 + 运行 + 数断言」的逻辑已抽成 `run_unit_test` 函数，新增单元测试只需一行调用。测试的契约是：`main` 用退出码表示成败，逐条断言以 `^  ok` / `^  FAIL` 前缀输出。

第 4、5 项是**实质性结果**，不只是风格检查：它们证明 R3 的 capability 隔离在文件边界上机械成立。LLM 生成的 Solver 代码若试图 include golden 侧头文件，Gate A 只需查 include 列表就能拒绝，不需要做数据流分析。

第 3 项里最值得说的是「契约可实现」这条：重构前 `MetricContext` 交出两个只有前置声明、全仓库无定义的 opaque 类型，**任何 metric 都写不出来，而五个头文件当时全部通过 `-fsyntax-only`**。语法检查测不到这类缺陷，只有「真的写一个 `a_obs` 出来」才测得到。

---

## 6. 进度与下一批

已完成：

- ~~`ValidateInstance` 的实现~~ → `kernel/src/validate_instance.cc`，11 类约束，15 条断言，pin 第 6 项
- ~~图存储层~~ → `kernel/src/graph.cc` + `graph.h`，`G = (V,E,L,FA)` 的 CPU 实现，列式属性，双向 CSR，43 条断言，pin 第 7 项
- ~~MatrixGraph 构建~~ → `lib/libmatrixgraph_core.a`（96 MB，28 个 target，0 error）。`GARDeduce::Run` 与 `SetGraph` 符号已定义，6 个 kernel launcher 的定义与引用一一配对，可链接
- ~~frozen 参数暂定值~~ → `params.h`

下一批按依赖顺序（**已按 architecture.md §14.1 的门槛重排**）：

1. **`MatchQuery` 的 CPU 后端**。图存储已就绪，接着写 rooted 匹配（同态、按根分桶）、θ 部分绑定后过滤、`exhaustive` 判定，以及论文的四种谓词求值。这是 `a_obs`、`d_ctrl` 与 `Ground` 的共同基础，**它阻塞后面所有步骤**。
2. **Kernel 的证书组装与裁决状态机**。三态（locally checked / refuted / unresolved / certified）、DAG 无环与 target-linkage 检查、依赖失效传播。K2 依赖它。
3. **`FinReflectKgLoader`，按 provenance join**。provenance 索引已建好（826 个 key 中 814 个命中），剩下的是从 parquet 构图。图规模 2.47M 顶点 / 16.98M 边，需按 555 案涉及的 ticker 做子图抽取，但要保留足够的干扰结构，否则只含 golden 路径的子图会让任务变得平凡。
4. **最笨的 Solver v0**。手写，只为打通端到端。它是 G1 的基线变体。
5. **G1 / G2 / G3 三道门槛**（architecture.md §14.1）。G1 的判据是 `entity_coverage` 的变体间方差，只需要 golden，**不需要负控制**。
6. **`SyntheticGMarkLoader`**。排在 G1 之后，因为它提供的是 `A⁻`（让 `d_ctrl` 可算、内部质量度量有梯度），而 G1 用不到。**但它是演化期的主战场，Improver 开工前必须有。**
7. **生产版 `a_obs` / `d_ctrl`**（`solver/metrics_impl`），含 unknown 路径的测试覆盖。探针里的 `ObservationAlignment` 是契约证明，不是生产实现。
8. **才建 Improver。** 门槛未过时不建。
9. **`MatchQuery` 的 GPU 后端**，委托 `GARDeduce::Run`（head 传 -1）。`kernel/CMakeLists.txt` 推迟到这一步，因为 CPU 后端不依赖 MatrixGraph，而 pin 脚本用裸 g++ 就能编译当前全部内容。

**顺序上更正一条旧判断**：此前写「`FinReflectKgLoader` 可以晚一点，它只在最终验收用」。**错了。** 它现在是 golden 的主要来源，而 G1 需要 golden，所以它必须排在 G1 之前。旧判断的依据是「演化期主战场是合成图」，那条仍然成立，但合成图提供的是**负控制**，不是 golden。两者角色不同，我当时混为一谈了。

图存储层的两个设计决定值得记：

- **`EdgeRef::peer` 而不是 `dst`**。出边里它是对端目标，入边里它是对端来源。一个叫 `dst` 的字段承载两种含义，方向搞反不会报错，只会匹配到错误的子图。
- **`AttributeKind::{kNumeric, kCategorical}`**。类别属性被字典编码成整数后，`lt/gt` 会按编码顺序比较，得出「CEO < CFO」这种无意义但不报错的判定。声明类别后，谓词校验可以在 search 前拒绝这类比较。MatrixGraph 的 `GARAttrColumnSet` 只有 double 列、无此区分，所以这条约束必须由 Kernel 自己守住。

**暂定值已固定，不再待确认**（改动等同一次 Kernel 版本升级，走 §11.1）：

| 参数 | 暂定值 | 位置 | 依据 |
|---|---|---|---|
| `kMaxMetrics` / `kMaxAdmissionGateMetrics` | 8 / 2 | `metric.h`（在执行处定义，不重复） | arXiv:2510.04399 的容量有界要求 |
| `α` / `β` | 0.5 / 0.5 | `params.h` | 论文只约束 α+β=1，等权是无先验的中性选择 |
| `τ_Q` | 0.2 | `params.h` | **从论文 §6.1 算例推导**：单匹配且满足 X 得 0.25，阈值设在其下方一点 |
| `b_m` | 4 | `params.h` | 下界必须 ≥2，否则结构上不可能同时保留 certified rival |
| `n_min` / `τ_ce` | 20 / 0.1 | `params.h` | Σ_tr=∅ 后这是唯一模板淘汰路径，样本量门槛是语义要求 |
| `ε` / `B_s` 比例 | 1.0 / 0.1 | `params.h` | ε>0 是终止性证明前提；B_s 需覆盖定稿路径最贵的一次 LLM 调用 |

理由逐条写在 `params.h` 的注释里。这些是论文要求「fixed before search」的量，论文草稿中全是 XX 占位符。

---

## 7. MatrixGraph `GARDeduce` 能力对照（实测，非文档转述）

> 本节更正一处此前的错误断言。初稿说 MatrixGraph 的子图同构是纯拓扑匹配、不含谓词与截断语义。那是只 grep 了 `*subiso*` 得出的结论，漏掉了 MatrixGraph 的 GAR 子系统（`gar_match` + `gar_deduce` + 四个 `gar_*_arrays.h`）。以下全部来自实读源码。

权威文件：`core/task/gpu_task/gar_deduce.cuh`、`core/data_structures/gar_deduce_arrays.h`。

### 7.1 已经覆盖的（Kernel 可直接委托）

| 论文 / 本项目需要 | MatrixGraph 提供 | 出处 |
|---|---|---|
| 同态匹配 `h: V_Q → V`，非单射 | `homomorphism matching (no injectivity)` | `gar_deduce.cuh` 类注释 |
| 顶点标签约束 | `vertex labels enforced at candidate time` | 同上 |
| `x.A ⊕ c` | `GARPredicate{kind=0, node, col, op, cval}` | `gar_deduce_arrays.h` |
| `x.A ⊕ y.B` | `GARPredicate{kind=1, node, col, op, rhs_node, rhs_col}` | 同上 |
| `l(x, y)` | `GARPredicate{kind=2, edge_label, node, rhs_node}` | 同上 |
| `CompareOp` 六种 | `op`：0=eq 1=ne 2=lt 3=le 4=gt 5=ge，**与本项目枚举顺序一致** | 同上 |
| `n_Q`（拓扑匹配数） | `GARDeduceArrays::num_embeddings` | 同上 |
| `n_X`（通过 X 的匹配数） | `GARDeduceArrays::num_x_satisfied` | 同上 |
| `MatchCount::exhaustive` | `match_capped`（1 表示 frontier cap 截断），取反即是 | 同上 + `Run` 的 `frontier_cap` 注释 |
| 纯查询模式（不派生 head） | `head_u/head_v < 0 means no head (query)` | `Run` 注释 |
| 属性列归一化 | `GARAttrColumnSet`，值统一 double，`valid == nullptr` 表示 dense，`col_ids` 支持跨规则/跨轮缓存 device 上传 | `gar_deduce_arrays.h` |
| 不经 ArangoDB | `Run` 直接吃数组；只有 app 层 `gar_match.cu` 引用 arango | grep 核实 |

### 7.2 仍需 Kernel 自己实现的

| 缺口 | 为什么 MatrixGraph 没有 | 打算怎么做 |
|---|---|---|
| **rooted 匹配**（`h(x) = v`） | `Run` 枚举全部 embedding，不按根分桶 | 用 `embeddings` dump（`embeddings[t*n_nodes + j]`）按根变量所在列分桶。**一次 Run 得到全部 anchor 的计数**，比逐 anchor 查询更省 |
| **θ 部分绑定一致性** | `GARPredicate` 无「某变量必须等于某顶点」的表达 | 对 dump 出的 embedding 做后过滤。同时覆盖 rooted 约束，两者用同一条路径 |
| **ML / similarity 谓词 `M(x,y,l)`** | `GARPredicate` 只有 4 种 kind，无模型谓词 | Kernel 层实现，参照 GARAgent 的 `MlModelRegistry`（model name + version + threshold + input representation 精确条目才算证据） |
| **否定 `Atom::negated`** | 无 | embedding 后过滤 |
| **CPU 后端** | `gar_deduce` 全部在 `gpu_task/`，无 host 实现；CPU 等价物 `gar::reason::ChaseEngine` 在 GARAgent 里 | 见 architecture.md §15.4：按 (b) 自己写 CPU 后端，`MatchQuery` 是接口，后端可插拔 |

### 7.3 对 `MatchQuery` 接口的影响

**不需要改。** 接口形状（`CountRooted` / `CountSatisfyingAntecedent` / `visible_controls`）仍然成立，变的是实现策略：Kernel 内部按 motif 缓存一次 `GARDeduce::Run` 的分桶结果，逐 anchor 的调用命中缓存。所以这批重构冻结的表面不用动，这是好消息。

一个实现约束要记住：`SetGraph` 要求 `e_src/e_dst` **按 (src, dst) 排序**，因为边谓词求值对它做二分查找。

### 7.4 构建实测结论

- **无需 sudo，不需要跑 `dependencies.sh`**
- **CUDA 12.6 的 nvcc 拒绝 gcc 14**（`gcc versions later than 13 are not supported`），与 MatrixGraph README 要求的 g++-14 直接矛盾。GARAgent 的构建缓存显示它实际用 `/usr/local/gcc-12.4`。本机用 **g++-13** configure 成功
- `CUDA_ARCHITECTURES=86`（4× RTX 3090），默认 `sm_70` 不对
- 嵌套子模块三个 HTTPS URL 在本机 `gnutls_handshake` 失败。**`insteadOf` 写在 MatrixGraph 自己的 local config 里不生效**，嵌套子模块的 clone 读上层仓库的 config；改用 `git config --local submodule.<name>.url git@github.com:...` 显式覆盖后 init 成功
