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
| 1 | 十个头文件各自自包含（`-fsyntax-only -Wall -Wextra`） | GREEN |
| 2 | 契约探针编译 + 链接（`-Wpedantic`） | GREEN |
| 3 | 探针运行期 6 条断言 | GREEN（退出码 0） |
| 4 | `harness_api.h` 在探针 include 树中出现次数 = 0 | GREEN |
| 5 | `solver/` 全目录**传递性** include 检查 | GREEN（v0.h / v0.cc / v0_test.cc 各 0 次） |
| 6 | `ValidateInstance` 行为测试 | GREEN（15 条断言） |
| 7 | `Graph` / `SymbolTable` 行为测试 | GREEN（43 条断言） |
| 8 | `ClaimTextCoverage` 行为测试 | GREEN（16 条断言） |
| 9 | `CpuMatchQuery` 行为测试 | GREEN（36 条断言） |
| 10 | `CertificateStore` 行为测试 | GREEN（33 条断言） |
| 11 | `Ledger` 行为测试 | GREEN（35 条断言） |
| 12 | `KernelRuntime` 端到端 + 计费 + 终止性 | GREEN（75 条断言） |
| 13 | `GraphIr` 图 IR 读取器 | GREEN（27 条断言） |
| 14 | `CaseIr` case IR 读取器 | GREEN（47 条断言） |
| 15 | `K1` 行为测试 | GREEN（29 条断言） |
| 16 | 答案文本指标跨语言核对（Python，555 案逐案） | GREEN（最大逐案差 0.000e+00） |
| 17 | loader 纯函数与数据集事实（Python） | GREEN（45 项断言） |
| 18 | `SolverV0` 端到端（从 Solver 侧穿过窄腰） | GREEN（32 条断言） |

合计 437 条断言。第 16 项是唯一一条**跨语言**核对，第 18 项是唯一一条从
**Solver 侧**发起的端到端测试（此前都是直接调 `SolverApi`）。

**负向测试**（证明检查有牙，而不是永不失败的摆设）：

| 注入的违规 | 结果 |
|---|---|
| 探针追加 `#include "rsi/kernel/harness_api.h"` | 第 4 项 RED，脚本退出码 **1** |
| 新建 `solver/bad.cc` 含同一 include | 第 5 项 RED，报出违规文件路径 |
| `ValidateInstance` 开头注入 `return true` | 第 6 项 RED，**12 条断言 FAIL**，退出码 **1** |
| `GetAttribute` 改成缺失时 `*out = 0.0; return true` | 第 7 项 RED，**3 条断言 FAIL**，退出码 **1** |
| `ClaimTextCoverage` 改成区间长度求和而非并集 | 第 8 项 RED，重叠区间用例得到 **1.5000** 对期望 1.0000，退出码 **1** |
| `CpuMatchQuery` 去掉播种后拓扑验证 + 退回自环漏检 | 第 9 项 RED，「顶点 4 无自环 → 0 匹配」FAIL，退出码 **1** |
| `CertificateStore::Certify` 跳过 E_O 叶前提检查 | 第 10 项 RED，「叶前提不在 E_O 内被拒」FAIL，退出码 **1** |
| `DeriveFromChains` 不检查 `invalidated_by` | 第 15 项 RED，「撤销 hop2 后 entity_coverage 下降」FAIL，退出码 **1** |
| `Ground` 去掉预算拦截 | 第 12 项 RED，**2 条断言 FAIL**（「有限轮内 Ground 开始失败」跑满 1000 轮、「耗尽后 Ground 被拦」），退出码 **1** |
| `solver/src/` 放一个直接 include `harness_api.h` 的文件 | 第 5 项 RED，报出「include 树里 harness_api.h 出现 1 次」，退出码 **1** |
| `solver/src/` 放一个引用已移走类型、因而**编译失败**的文件 | 第 5 项 RED，报出「编译失败，无法判定 include 边界」并附 error 行 |
| `answer_metrics.py` 第一版凭「标准 SQuAD 长什么样」写而非读原件 | 第 16 项 RED，**58 处不一致**，最大逐案差 1.588e-02 |
| `Ledger` 去掉 ε 下界（`max(amount, epsilon)` → `amount`） | 第 11 项 RED，**4 条断言 FAIL**，含「申报 0 成本时仍在 9 步内耗尽」与「未触及硬上限」，退出码 **1** |
| `KernelRuntime::Finalize` 让 `claims_cover_text` 恒真 | 第 12 项 RED，**3 条断言 FAIL**（零 claim 自由文本、覆盖率如实报告、夹带未登记内容），退出码 **1** |
| 每次还原后复跑 | 全 GREEN，退出码 **0** |

十一条值得记的细节：

1. 恒真守卫下，那两条「应被接受」的用例**仍然通过**。所以只测「合法输入被接受」是空断言，必须配上「每条非法输入都被拒」。
2. `GetAttribute` 那条注入的正是论文附录 B 禁止的 bug（证据不可得被当成 0）。它被 3 条断言同时抓到，说明这条不变量在测试里有多处锚点，不是单点覆盖。
3. 第一次做第 8 项的负向测试时，我注入的代码语法有误，RED 来自**编译失败**而不是断言失败。那一次不能算证据，重做成可编译的注入后才成立。**「检查变红了」不等于「断言抓到了 bug」**，这两件事要分开确认。
4. 第 9 项注入的两个 bug 是**开发过程中真实写出过又修掉的**，不是假想的。测试先失败、然后修实现，顺序是对的；负向测试只是把当时的失败重演一遍以确认断言仍然有效。
8. 第 16 项抓到的漂移不是假想的。第一版 `eval/answer_metrics.py` 是凭「标准 SQuAD 脚本长什么样」写的而不是读原件，三处与原件不同：去标点与去冠词的**先后顺序反了**（原件先去标点）、`f1_score` 的双空边界原件返回 **1.0** 而我写了 0.0、空输入的早返回缺失。555 案中 58 处不一致。改成逐字照抄后最大逐案差 `0.000e+00`，mean 精确等于既有基线的 `0.194225174533`。
10. 第 5 项的第一版**只看 grep 计数**，于是编译失败的文件没有 `-H` 输出、计数为 0、报 GREEN。负向测试正是这样漏掉的：探针引用了已被移走的 `GoldenEntity` 而编译失败，检查却报「0 次泄漏」。**「受检对象编译失败时检查仍然通过」等于没有检查**，这与「RED 来自编译失败不算证据」是同一类错误的镜像。修法是分别看 grep 计数与 g++ 退出码。
11. 第 5 项从字面 grep 升级为**传递性**检查，是因为发现了一条真实泄漏路径：`solver/tests/v0_test.cc` 字面上没有 include `harness_api.h`，却经 `kernel_runtime.h` → `ledger.h` → `harness_api.h` 传递引入，字面 grep 完全看不出来。根因修法是**结构性的**而不是加检查：`ledger.h` 依赖 `harness_api.h` 只为了一个 `Budget` 结构体，把 `Budget` 移到 `types.h`（它本来就是论文里预算向量 B 这个词汇项）依赖链就断了。**消除路径优于增设守卫。**
9. 同一轮里还有一次更贵的漂移：曾在 C++ 里复刻 `normalize_answer`，14/555 案不一致，根因是 Python 正则的 `\w` 是 Unicode 感知的（U+2019 `’` 不是词字符，所以 `the’` 里的 `the` 会被当独立词删掉），而 C++ 版为了让 `éa` 不被拆开把 >= 0x80 的字节一律当词字符。精确复刻需要 UTF-8 解码加 Unicode 类别表，为一个**只报告、不进 fitness** 的指标付这个代价不值得，因此把文本相似度整个移出 C++，只留 Python 一份实现。

5. 第 10 项写测试时我自己犯了两次错，都是**测试错而不是实现错**：一是 `app_child` 没登记就去 Certify，导致它在第一步就被拒、根本没走到派生前提那条检查（假通过）；二是漏算了另一条也依赖 `stake(0,1)` 的证书，把撤销数写成 2 而实际是 3。两处都靠 RED 暴露。
7. 第 11 项的终止性断言是论文终止性论证的**可执行形式**：循环里每次申报 0 成本（最坏情况），若 ε 失效就会跑到硬上限 1000 步。注入去掉 ε 后它确实 FAIL，说明这条断言真的在测终止性而不是在测别的。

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
- ~~`MatchQuery` 的 CPU 后端~~ → `kernel/src/match_query_cpu.cc` + `match_query_cpu.h`，rooted 同态枚举、θ 部分绑定、四种谓词求值、预算截断、三值原子语义，36 条断言，pin 第 9 项。详见 §8
- ~~证书组装与裁决状态机~~ → `kernel/src/certificate.cc` + `certificate.h`，自下而上 Certify、链级 AssembleChain（无环 / target-linkage / 叶属 E_O）、Invalidate 传递撤销与幂等、Replay，33 条断言，pin 第 10 项。详见 §9
- ~~谓词求值抽出共享~~ → `kernel/src/predicate.cc` + `predicate.h`，匹配器与证书器共用一套三值语义，避免两处判据漂移
- ~~枚举核心暴露为共享入口~~ → `EnumerateRootedMatches`（`match_query_cpu.h`）。`CpuMatchQuery` 只要计数、`Ground` 要完整绑定，两处各写一套枚举会重现谓词求值当时的漂移风险。抽取后原有 36 条断言未改且全过，即等价性证明
- ~~预算账本~~ → `kernel/src/ledger.cc` + `ledger.h`，ε 下界、钳制、搜索与预留分离，35 条断言，pin 第 11 项
- ~~`SolverApi` 的 Kernel 侧实现~~ → `kernel/src/kernel_runtime.cc` + `kernel_runtime.h`。`Ground` / `Check` / `Certify` / `Assemble` / `Invalidate` / `Charge` / `Finalize`(K2) / `RequestGuidance` 全部接通，50 条断言，pin 第 12 项。**端到端首次跑通**：Ground → Certify → Assemble → Finalize。详见 §10

下一批按依赖顺序（**已按 architecture.md §14.1 的门槛重排**）：

1. ~~C++ 侧读 case IR~~ → 已定为 **TSV** 并实现（`kernel/src/case_ir.cc`，47 条断言，pin 第 14 项）。不引 JSON 库的理由：case IR 结构扁平，逐行读加按首列分派几十行就够，且格式错误能精确定位到行号，而 JSON 解析器给的位置通常没这么有用。Python 侧同时写 JSON 供人排查，两份产物同一次运行产生因此不会不一致。
   **真实数据往返已验证**：C++ 读 `data/finreflectkg/cases.tsv`（706 KB）得到 CASE 555 / excluded 255 / has_golden 300、GP_ENT 1016、GP_NODE 1016、GP_REL 716、GP_PROV 707、STRATUM 1665、ANCHOR 300、槽数分布 3槽=184 / 4槽=116，与 Python 发射端逐项一致；另对三案做了内容级比对（问题前缀、答案字节数、答案头 40 字节、答案尾 25 字节）。
2. ~~K1 的实现~~ → `kernel/src/k1.cc` + `k1.h`，29 条断言，pin 第 15 项。三个结构分量：
   - `entity_coverage`：集合成员判定而不是逐位置比对，因为链的长度与顺序不必与 golden 一致（论文允许 valid target-linked alternatives），逐位置比对会把「路径不同但合法」的替代解释判成 0 分
   - `path_f1`：三元组集合级 P/R/F1
   - `certified_target_coverage`：按「某条认证链的 `target_anchor`」判定，**不是**「锚点出现在派生顶点里」。后者会把只是路过该顶点的链也算成解释了它
   - `narrative_token_f1` **不在 C++ 里**，改由 `eval/answer_metrics.py` 计算，理由见上面第 9 条细节；`K1Components` 已移除该字段
   - `ComposeFitness` 返回类型从 `std::optional<double>` 改成 `std::optional<FitnessKey>`。字典序压成单个 double 必须选权重，而任何权重都会让低位在高位接近时翻盘（权重 0.9/0.1 时 coverage 差 0.05 可被 path_f1 差 0.45 翻盘）。`CompareFitness` 用精确相等而非 epsilon，因为带 epsilon 的比较不满足传递性，会让排序结果依赖比较顺序

   剩下未做的 Kernel 工作：`Check` 的 `kControl` 与 `kRival` 两类 objection 仍返回 `kUnavailable`（§10.3）。这两类在 FinReflectKG 上都用不上（该数据集无 validated negative controls，`A⁻_vis` 恒空；`kRival` 需要多条认证链），真正需要它们是在合成 gMark 图上，因此留到 `SyntheticGMarkLoader` 那一批一起做。

3. ~~手写 Solver v0~~ → `solver/include/rsi/solver/v0.h` + `solver/src/v0.cc`，32 条断言，pin 第 18 项。
   **它是测试夹具，不是演化第 0 代**（见 architecture.md §11 的对照表）：不进 archive、不参与演化、`solver_version` 是常量 `"handwritten-v0"` 而非 patch 链哈希。
   v0 刻意做得很笨：只用 guidance 通道提议模板，不做局部规则挖掘、不做 objection 排序、不做模板缓存、单轮即止、每个认证应用单独成一条链不做多跳组装。这样它与后续变体的差异才全部来自策略而不是实现质量，G1 才有意义。
   v0 **不提供内部度量**（`MakeMetrics` 返回空集）。若它自带一个 `a_obs` 实现，G1 测出的方差就分不清是来自调度策略还是来自度量实现，两个变量混在一起。
   一条设计修正：v0 原本在 guidance 无产出时提前 return，跳过了合成与 Finalize，于是「无模板可用」与「Solver 崩在中途」在输出上不可区分（两者都给出空 Solution）。改成任何情况都走完合成与定稿自检，`trace_.finalized_ok` 才有区分力。
3. **最笨的 Solver v0（手写）**。
   ⚠ 这一条与 `architecture.md` §11「Solver 初始版由 LLM_author 借助 Improver 产出」看似冲突，实际是两个不同的东西，必须分清：

   | | 手写 v0 | 演化第 0 代 |
   |---|---|---|
   | 谁写 | 人 | LLM_author 借助 Improver |
   | 身份 | **测试夹具 / 参照实现** | 演化谱系的起点 |
   | 用途 | 验证 Kernel 端到端可用；充当 G1 的基线变体 | 被 Improver 迭代改进 |
   | 进 archive | 否 | 是 |
   | 何时存在 | 第 3 步，Improver 之前 | 第 7 步之后 |

   为什么必须有一个手写 v0：**如果唯一的 Solver 是 LLM 生成的，端到端失败时无法判断是 Kernel 错还是 Solver 错。** 需要一个已知正确的参照把两边分开。这也是 G1 的基线变体来源之一。

   它不进 archive、不参与演化，因此不违反「Solver 一行都不手写」那条原则的精神。那条原则约束的是**演化谱系里的个体**，不是测试夹具。
4. **G1 / G2 / G3 三道门槛**（architecture.md §14.1）。G1 的判据是 `entity_coverage` 的变体间方差，只需要 golden，**不需要负控制**。
5. **`SyntheticGMarkLoader`**。排在 G1 之后，因为它提供的是 `A⁻`（让 `d_ctrl` 可算、内部质量度量有梯度），而 G1 用不到。**但它是演化期的主战场，Improver 开工前必须有。**
6. **生产版 `a_obs` / `d_ctrl`**（`solver/metrics_impl`），含 unknown 路径的测试覆盖。探针里的 `ObservationAlignment` 是契约证明，不是生产实现。
7. **才建 Improver。** 门槛未过时不建。
8. **`MatchQuery` 的 GPU 后端**，委托 `GARDeduce::Run`（head 传 -1）。`kernel/CMakeLists.txt` 推迟到这一步，因为 CPU 后端不依赖 MatrixGraph，而 pin 脚本用裸 g++ 就能编译当前全部内容。

**顺序上更正一条旧判断**：此前写「`FinReflectKgLoader` 可以晚一点，它只在最终验收用」。**错了。** 它现在是 golden 的主要来源，而 G1 需要 golden，所以它必须排在 G1 之前。旧判断的依据是「演化期主战场是合成图」，那条仍然成立，但合成图提供的是**负控制**，不是 golden。两者角色不同，我当时混为一谈了。

---

## 8. CPU 匹配后端的三个语义决定

### 8.1 `n_Q` 是拓扑支持，`n_X` 是条件支持

论文 §6.1 原文：「The first count measures **topological support**, and the second measures **condition support**」。据此划分：

| | 包含的原子 | 在哪一阶段保证 |
|---|---|---|
| 拓扑（计入 `n_Q`） | **正**边原子 | 候选生成 + `Consistent` 增量剪枝 + `VerifySeedTopology` |
| 条件（计入 `n_X`） | **否定**边原子 + 全部属性原子 | 叶子节点 `ConditionsHold` |

我第一版把所有原子都塞进叶子判定，导致 `n_Q` 退化成「类型一致的完整赋值数」，对已绑定 root 的模式恒为 1。自环测试抓到了这个错误。

否定边原子归入条件而非拓扑，理由是否定不能用来生成候选：「不存在这条边」不给出任何候选顶点，用它剪枝会得到空候选集，从而把本应计入 `n_Q` 的赋值整个剪掉。

### 8.2 属性缺失是三值，不是假

`x.A > 10` 而 A 缺失时，该匹配**不计入 `n_X`，但枚举仍然是穷尽的**（`status` 保持 `kComplete`）。

理由：若把缺失当成「假」记进日志，它与「属性确实不满足」就无法区分；若升级成整体 `kUnevaluable`，则属性稀疏的真实图上 `n_X` 几乎永远算不出来。三值逻辑是唯一同时满足两者的选择。

但**属性列根本未声明**是另一回事，那是模式与 schema 不匹配，报 `kUnevaluable`。两者的区分点在 `Graph::FindAttribute` 返回 nullptr 还是 `GetAttribute` 返回 false。

### 8.3 不可求值一律 `kUnevaluable`，绝不当成 false

以下五种情况全部报 `kUnevaluable`，`exhaustive()` 为假，依赖它的 metric 必须返回 `Unknown`：

- `MlPredicate`（CPU 后端 v1 无 `MlModelRegistry`）
- 引用未声明的属性列
- 类别属性上使用 `lt/le/gt/ge`（字典编码序比较无意义，见 `graph.h` 的 `AttributeKind`）
- 常量无法解析为数值
- `var_types` 非空但长度与 `query_vars` 不符（半长会被静默当成「无约束」，把建模错误变成一次错误但看起来正常的匹配）

把 ML 谓词当成 false 是最危险的一种：它会让 `n_X` 偏低、`d_ctrl` 偏高、`a_obs` 偏低，全部不报错。

### 8.4 开发过程中真实写出又修掉的两个 bug

都由测试先抓到，不是事后补测。

1. **两端都预先绑定的边原子从未被检查。** `Consistent` 只在某个变量被赋值的时刻检查经过它的原子，而由 root 或 θ 预先绑定的变量没有这个时刻。后果是自环与 θ 绑定的边被无条件当成成立，`n_Q` 偏高且不报错。修法是加 `VerifySeedTopology`。
2. **自环在递归赋值路径上漏检。** `Consistent` 原判据是 `if (!bound[sv] || !bound[dv]) continue;`，而调用点的 `bound[v]` 还是 0，于是 `var_src == var_dst == v` 的自环永远被跳过。修法是判据改为「已绑定**或**就是正在试探的 v」。

两个 bug 的共同形态是**静默偏高**，即 `n_Q` 比真值大。在本项目里这会直接抬高 `a_obs`，让一个错误的 motif 通过质量剪枝。这正是 architecture.md §15.3 第 1 条（C++ 的静默错误会污染 fitness）的具体实例，也说明为什么每个后端都要配行为测试而不只是编译通过。

### 8.5 接口上的一处调整

`MatchQuery` 原有 `CountRooted` 与 `CountSatisfyingAntecedent` 两个方法，合并为 `CountRootedAndSatisfying` 一次返回 `MatchPairCount{rooted, satisfying}`。

理由：`H_X ⊆ H_Q`，求 `n_X` 必须先把 `H_Q` 枚举出来。分成两个方法会让 `a_obs` 对每个 anchor 把同一套枚举跑两遍，而在 2.47M 顶点的图上枚举是主要成本。合并后只需要 `n_Q` 的 metric 也不会更贵，因为 `n_X` 的判定就发生在枚举每个匹配的那一刻。

`MatchOptions`（预算上限）从 `CpuMatchQuery` 的嵌套类型移到 `metric.h`。两个理由：CPU 与 GPU 后端共用同一套上限语义；而且 C++ 不允许在定义嵌套类型的同一个类里用该类型做默认参数（`default member initializer required before the end of its enclosing class`）。

`MatchCount::exhaustive` 从字段改为 `MatchStatus` 三态加 `exhaustive()` 访问器。`kBudgetExceeded` 与 `kUnevaluable` 对 metric 的含义相同（都返回 Unknown），但对诊断完全不同：前者调大 cap 或换枚举顺序就能解决，后者是能力缺失、调 cap 无用。混成一个 bool 会让两类问题在日志里长得一样。默认值取非 `kComplete`，即安全侧。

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

---

## 9. 证书存储的五个设计决定

### 9.1 `Certify` 核对 application_id 的来源

`CertifyRequest` 用 `application_id` 引用 `Ground` 的产出，而不是重新提交 grounding。`RegisterGroundedApplication` 登记合法应用，`Certify` 核对 id 已登记且 grounding 与登记时一致（顺序无关比较，因为绑定是映射，`entries` 顺序不携带信息）。

没有这一步，Solver 可以凭空造一个 id 并为任意绑定申请证书。那等于绕过「匹配由 Kernel 执行」这条 R1，而且绕得很安静：证书看起来完全合法。

### 9.2 叶前提必须属于 E_O

论文 §3.3 要求掩掉目标事实 F 及其 provenance 依赖项，剩下的是 E_O。`Certify` 逐个核对 `leaf_premises ⊆ E_O`，不在里面就拒绝。

这道检查防的是「用结论解释结论」：如果链的叶前提就是被解释的目标事实本身，那么这条链在形式上完整、在语义上是循环。它不会触发任何别的检查，因为每一步局部看都合法。负向测试第 10 项注入的就是去掉这道检查。

### 9.3 `VerifyGrounding` 由 Certify 与 Replay 共用

两者问的是同一个问题：「这条证书声称的匹配在当前图版本上是否仍然成立」。分两处写会让「认证时通过、重放时不通过」（或反之）成为可能，而那正是 K2 要防的。

它返回四态之一。属性缺失或存在不可求值原子 → `kUnresolved`；有原子为假 → `kRefuted`；全部为真 → `kLocallyChecked`。**不可求值走 `kUnresolved` 而不是 `kRefuted`**，因为论文的规定是「Unavailable evidence or an unfinished check leaves it unresolved」，而 refuted 需要正面的反证。

### 9.4 两个不可达分支的处理方式不同

**`state != kCertified` 且未撤销**：不可达，因为 `Certify` 建节点时只写 `kCertified`，而 `Invalidate` 必然同时写 `invalidated_by`。第一版把它降级成 `unresolved` 返回，那是错的：`unresolved` 在论文里是「证据不可得」的**合法状态**，用它掩盖内部不变量破坏会让一个 bug 看起来像一次正常的证据不足。改成显式的契约违反（`ok = false`）。

**依赖闭包中的环**：同样不可达，因为 `Certify` 要求派生前提在调用时就已 certified，证书 id 因此严格单调递增。但这一条**保留**，理由是它同时提供遍历的终止保证，且论文把 acyclic 列为证书的必需性质。测试里有一条断言盯着单调性（`parent_cert.id > leaf_cert.id`），那是这个不可达性唯一可测的形式。

两者的区别在于：前者的错误处理会**掩盖** bug，后者的检查只是**多余**。多余的检查可以留，掩盖性的错误处理必须去掉。

### 9.5 失效传播用两个反向索引

`dependents_`（字符串 cause → 证书下标）与 `premise_dependents_`（证书 id → 证书下标）。分开是因为键类型不同，且传播要同时沿两种边走：被撤销的叶前提走前者，被撤销的证书走后者。

没有索引就要全表扫描并对每个节点递归查依赖，在证书数量随演化轮次增长时是平方级。

三个性质都有断言：

- **传递性**：撤销 `stake(0,1)` 会连带撤销依赖它的证书，以及依赖那条证书的证书（测试里是 3 条）
- **sibling 保留**：依赖 `discloses(1,2)` 的独立分支不受影响。论文要求「preserve unaffected siblings」，全部清空会让一次局部反驳的代价被放大到整棵树
- **幂等**：对同一 cause 重复调用返回 0。否则重复调用会让账本重复收费，并让「撤销了多少」这个诊断量失去意义

被撤销的节点**保留而不删除**，`invalidated_by` 记录成因。裁决记录 D 需要能回答「这条为什么被撤」，删掉就答不了。`state()` 对已撤销的证书返回 `kUnchecked`，即它不再授予任何状态。

### 9.6 一个已知的 API 陷阱

`Find` 返回 `const CertificateNode*`，而 `nodes_` 是 `vector`。下一次 `Certify` 可能触发扩容，届时所有已返回的指针悬垂。头文件里写明了「返回的指针在下一次 Certify 之前有效」。

这是 C++ 里典型的静默悬垂：不报错，只是读到已被释放的内存。若日后这个指针需要跨越 `Certify` 持有，应改成返回拷贝或返回下标。目前没有这样的调用方，所以先留引用语义并写明约束。

---

## 10. KernelRuntime 的六个设计决定

### 10.1 `StateView` 的所有权更正

第一版 `StateView` 要求 Kernel 报告 `|Q⁺|`、`|Q⁻|`、`|U|`、`|M_val|`、`|M_keep|`、`|C*|`、`|R|` 以及三条提议通道的产出率。**这是所有权错误**：按 §3，Λ 是 Solver 自己的搜索状态，Kernel 不知道。

要让 Kernel 报告这些量只有两条路。Solver 上报，或者 Kernel 猜。前者让 Solver 能谎报自己的搜索状态，而那会让 provenance 里的状态记录不可信；后者不可能。

更正后 `StateView` 只含 Kernel 真正拥有的事实：证书计数（按状态）、撤销计数、guidance 三个计数、`Ground` 与 `Check` 的调用次数。队列与候选池由 Solver 直接读自己持有的 Λ。

`guidance_fallbacks` 留在 Kernel 侧是有理由的。GARAgent 的 `jev_guide.md` 记录过「fallbacks 非零则不能声称模型排序有收益」这条判据。若计数由 Solver 上报，一个想显得自己 guidance 有效的 Solver 只需少报 fallbacks。

`adjudication_count` 目前返回 0。裁决记录 D 由 harness 在 Finalize 后聚合，运行中 Kernel 只有调用计数。**返回 0 而不是猜测**，因为一个假的计数比一个明显缺失的计数更危险。

### 10.2 `Check` 用统一断言契约，不为五类 objection 各写一套语义

契约是：`objection.assertion` 里的原子**若全部成立则该 objection 成立**。Kernel 用 `EvalAtom` 判定，全真 → `kValidated` + `Reject`，有假 → `kRefuted` + `Accept`，有 unknown → `kUnavailable` + `Pending`。

这样 Challenge Agent 构造 objection 时就把「什么算反驳」编码进了断言，而裁决权仍在 Kernel（R1）：Solver 只能提出断言，不能决定后果。

### 10.3 `kControl` 与 `kRival` 返回 `kUnavailable`，不是 `kRefuted`

这两类需要 Kernel 侧尚未建成的支持。`kControl` 需要按 motif 遍历 `A⁻_vis` 并统计（与 `d_ctrl` 是同一次计算），`kRival` 需要在已认证链集合里查同根不同依赖集的链。

**返回 `kUnavailable` + `Pending` 而不是 `kRefuted` 是关键选择。** 论文规定「An unresolved objection cannot count as a successful defense of the candidate」。把未实现报成「反驳失败」会让候选白拿一次成功防御，从而在账本上显得比实际更稳固。

### 10.4 LLM 提议的读法由 Kernel 强制降级

`RequestGuidance` 收到响应后，把 `proposed_rules` 里每条的 `reading` 强制设为 `kProposed`、`source` 设为 `"llm"`。

这一步必须由 Kernel 做而不是信任 Solver 转述。否则 Solver 可以把 LLM 的提议标成 `kStatistical` 甚至 `kTrusted`，从而跳过「一个反例即拒绝整个模板」的检验路径。依据是论文的「An LLM assertion alone is not evidence」。

测试里假通道故意返回 `reading = kTrusted`，断言它被降级。

### 10.5 `Ground` 只登记 locally checked 的应用

`EnumerateRootedMatches` 的每个命中按 `MatchHit` 的两个标志映射到论文三态：`satisfies_x` → `kLocallyChecked`；`!satisfies_x && x_unknown` → `kUnresolved`；`!satisfies_x && !x_unknown` → `kRefuted`。

只有 `kLocallyChecked` 的会 `RegisterGroundedApplication`。refuted 的登记了也发不出证书，unresolved 的等证据到位后会由新一轮 `Ground` 重新产出。

这要求 `MatchHit` 有 `x_unknown` 这个独立字段。只有一个 `satisfies_x` bool 时，「不满足」与「证据不可得」不可区分，而两者后果不同：refuted 触发依赖失效传播，unresolved 只是挂起。

`Ground` 还要求 motif 的根变量已被 θ 绑定，否则拒绝并说明原因。论文的 `A(μ)` 是「与 θ 一致的完整 grounding」的集合，而枚举必须从确定的根出发；提议流程里模板先绑定到观测锚点才成为 motif，因此到这一步根必然已绑定，未绑定说明调用方跳过了绑定。

### 10.6 `SchemaView::attributes_of` 的已知信息损失

`Graph` 的属性列是全局的、不按顶点类型分列，所以该方法对任何 `vertex_type` 都返回全部已声明列。这是信息损失，已在接口注释里写明。

FinReflectKG 没有属性列（只有 `entity_type` 作顶点标签），因此当前无影响。等出现真正需要按类型区分属性的数据集时，`Graph` 要加分列能力，此处才有意义。

`ml_inventory()` 返回空而不是造假条目。declared inventory 为空时 LLM 就不该提出 `M(x,y,l)` 谓词，而提出后也会在 `Ground` 被判 `kUnevaluable`。

### 10.7 计费接线与预算拦截（已完成）

接线之前最严重的洞是 **`Ground` 完全不计费**，而它是整个系统里最贵的操作（在 491,139 顶点的子图上做 rooted 枚举）。一个 Solver 可以无限次调用它，预算永不递减，论文的终止性保证当场失效。

现在的计费映射：

| 操作 | 计费分量 | 计量依据 |
|---|---|---|
| `Ground` | `kGraphOp` + `kPredicateEval` | `EnumerateRootedMatches` 返回的 `expansions` 与 `predicate_checks` |
| `Check` | 边原子 → `kGraphOp`，属性原子 → `kPredicateEval` | 逐原子，各 1 单位 |
| `Certify` | `kPredicateEval` | `StoreCost::predicate_checks` |
| `Assemble` | `kCertificate` | `StoreCost::closure_nodes` |
| `Invalidate` | `kInvalidation` | 本次撤销的证书数 |
| `RequestGuidance` | `kModelCall` | 每次调用 1 单位 |
| `Finalize` | `kCertificate` + `kPredicateEval`，**从预留 B_s 扣** | 每条链每步的重放 + 每条 claim 的证书查找 |

**分量归因不能混。** `Check` 里边原子计入 `kGraphOp`、属性原子计入 `kPredicateEval`，因为混成一个分量会让 Gate C 的归因守恒检查失去意义。GARAgent 把 HDC encode 记进 `generation_wall` 而非 `score_wall` 导致一次误诊并回退一个方向，就是归因错位的后果。

`Assemble` 按**闭包节点数**而不是 `chain.steps.size()` 计费：一条链引用一个深依赖的证书与引用一个叶证书，steps 数相同而实际检查量差很多。

`Finalize` 从预留扣且**不做预算拦截**。论文要求预留 B_s 保证搜索预算耗尽后仍付得起定稿；若在这里拦截，一个正常跑完搜索的 Solver 就交不出答案，而它会看起来像「K2 失败」，实际是预算被搜索吃光了。

**预算拦截才是终止性的执行点，记账不是。** 只记账不拦截的话「运行时看门狗会中断 Solver」只是一句说法：Solver 可以继续调用 Kernel，Kernel 继续干活并把费用记在已为 0 的账上。因此 `Ground` / `Check` / `Certify` / `Assemble` 四个昂贵操作开头都检查 `search_budget_exhausted()`，耗尽即返回失败。配合 ε > 0 的扣费下界，有限轮内必然收敛。测试里有一条断言直接跑这个循环（上限 1000 轮，实际远小于此即失败）。

`CertificateStore` 增 `StoreCost` 与 `last_cost()`，由 store 报实际消耗而不是让调用方估。调用方看不到内部做了多少次求值与遍历，估算就会与实际不符，而 Gate C 要求的正是「账本上记的量 == 实际做的量」。每次公开操作开头清零，因此它总是「最近一次」而不是累计值，累计值在账本里。
