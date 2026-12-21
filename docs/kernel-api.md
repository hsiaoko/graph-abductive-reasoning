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

五项检查：

| # | 检查 | 当前结果 |
|---|---|---|
| 1 | 五个头文件各自自包含（`-fsyntax-only -Wall -Wextra`） | GREEN |
| 2 | 契约探针编译 + 链接（`-Wpedantic`） | GREEN |
| 3 | 探针运行期 6 条断言 | GREEN（退出码 0） |
| 4 | `harness_api.h` 在探针 include 树中出现次数 = 0 | GREEN |
| 5 | `solver/` 下无文件 include `harness_api.h` | GREEN（目录尚不存在，规则在生成代码落地时生效） |

**负向测试**（证明第 4、5 项有牙，而不是永不失败的摆设）：

| 注入的违规 | 结果 |
|---|---|
| 探针追加 `#include "rsi/kernel/harness_api.h"` | 第 4 项 RED，脚本退出码 **1** |
| 新建 `solver/bad.cc` 含同一 include | 第 5 项 RED，脚本报出违规文件路径 |
| 还原后复跑 | 全 GREEN，退出码 **0** |

第 4、5 项是**实质性结果**，不只是风格检查：它们证明 R3 的 capability 隔离在文件边界上机械成立。LLM 生成的 Solver 代码若试图 include golden 侧头文件，Gate A 只需查 include 列表就能拒绝，不需要做数据流分析。

第 3 项里最值得说的是「契约可实现」这条：重构前 `MetricContext` 交出两个只有前置声明、全仓库无定义的 opaque 类型，**任何 metric 都写不出来，而五个头文件当时全部通过 `-fsyntax-only`**。语法检查测不到这类缺陷，只有「真的写一个 `a_obs` 出来」才测得到。

---

## 6. 下一批要做的

按依赖顺序：

1. **`kernel/CMakeLists.txt` 与 MatrixGraph 接线**。前置：MatrixGraph 的嵌套子模块（yaml-cpp / gflags / oneTBB / googletest）未 init，其中三个是 HTTPS URL，本机需走 SSH 或配 `insteadOf`；`CUDA_ARCHITECTURES` 要从默认 `sm_70` 改成 **sm_86**（4× RTX 3090）。`dependencies.sh` 会 `sudo apt-get install`，**需要你确认后我才跑**。
2. **`MatchQuery` 的 Kernel 实现**：rooted 匹配 + θ 一致性 + `exhaustive` 判定 + 预算截断。这是最重的一块，也是 `a_obs`、`d_ctrl` 与 `Ground` 的共同基础。
3. **`ValidateInstance` 的实现与 `LoaderRegistry`**：`Instance` 的边界守卫已在头文件声明了七类静默失败模式，需要落地。
4. **`SyntheticGMarkLoader`**：演化期主战场，且是唯一能提供 `A⁻` 的来源。
5. **生产版 `a_obs` / `d_ctrl`**（`solver/metrics_impl`），含 unknown 路径的测试覆盖。探针里的 `ObservationAlignment` 是契约证明，不是生产实现。

`FinReflectKgLoader` 可以晚一点——它只在最终验收用（architecture.md §9.1）。

**仍未决**（architecture.md §15.4 剩余项）：
- metric 容量上限 `kMaxMetrics = 8` / `kMaxAdmissionGateMetrics = 2` 的具体值是我暂定的，需要你确认
- `α`、`β` 初值（论文为 XX 占位符，此处暂用 0.5/0.5）
- `τ_Q`、`b_m`、`n_min`、`τ_ce`（`Instance` 里目前全是 0 占位，且 `ValidateInstance` 会拒绝 `b_m == 0` 与 `n_min == 0`）
