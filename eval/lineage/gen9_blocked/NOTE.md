# 第 9 代：诊断到位、但未生成 Solver（被 Kernel 能力缺口挡住）

这一代**没有 solver.cc / results.tsv / verdict.json**——诊断产出了正确根因，
但它提议的修法经核实机制无效，而真正有效的修法需要 Kernel 提供新能力，
故停在「已诊断、未 authoring」。详见 architecture.md §15.22。

## 诊断（diagnosis.json，attempts=1、0 驳回）

issue `bound-extension-ground-enumeration`，**正确**定位了 gen8 的根因：
延伸段 `api.Ground(next_motif)` 在 BindChainExtension 释放 head.var_dst 后，
对上一跳 dst 顶点做无上界出边枚举，单次原始 expansions 达 ~100001，一次超过
整案 graph_op 预算（1350）→ 延伸 Ground 耗尽预算 → 后续 Assemble 被
BudgetExhausted 挡住 → 连首跳已认证的链一起丢失（零链 + spent_certificate=0）。

这与人工逐行核对 + gen6/7/8 差分得到的根因完全一致。能一次命中，靠的是本轮
新补的成本归因支架（`max_single_ground_graph_op` 列 + `ground_op_sink_is_single_
enumeration` 探针）——此前诊断只能看到 graph_op 总量，把它误判成「16 个模板的
首跳 Ground 累积」。

## 为什么没有 authoring

诊断提议的改动是「延伸段候选收集循环最多检查前 64 个 application」。**这无效**：
graph_op 是在 `KernelRuntime::Ground` 内部按 `enumerated.expansions` 扣的，在
Solver 拿到 `applications` 之前就已扣费、预算已耗尽；封顶收集循环发生在 Ground
返回之后，太晚。authoring 它只会白烧一代（已知会 reject）。

真正能止住爆炸的修法必须在调用那次昂贵 Ground **之前**就知道它会多大（按出度
跳过/截断），或让 Ground 本身有界。而 `solver_api.h` 的 SchemaView 只暴露全局
`edge_count()`，**无逐顶点出度、无有界 Ground 变体**——Solver 无法界定单次枚举
规模。这是 **Kernel 能力缺口**，RSI 循环只演化 Solver、Kernel frozen，循环自己
生成不出这个能力。

## 待人决定（§11.1 Kernel 变更）

要不要给 frozen Kernel 加「有界 Ground（枚举至多 N / 到 graph_op 上限即停）」或
「逐顶点出度暴露」，让 Solver 能界定延伸枚举、从而真正攻 recall 天花板（0.838）。
不加，则 recall 天花板在当前架构下不可破，多跳方向到此为止；Solver 侧最多把
gen8 修回 gen5 水平（先保住首跳链），不能让多跳产出。

现役仍是 **gen5**（f1 0.4706、旋钮空间最优）。
