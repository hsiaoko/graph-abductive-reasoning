# Solver 契约文档（LLM_author 的唯一规格输入）

你要写一个 **Solver**：一个在图上做预算化溯因推理的 C++ 类。
本文件是它的完整规格。**本文件里的每一条禁令都对应一个已经踩过的坑**，
不是防御性罗列。

---

## 1. 你要产出什么

一个 `.cc` 文件，里面：

1. 一个类 `GeneratedSolver`，公开继承 `rsi::kernel::SolverBase`；
2. 一个 `constexpr const char* kSolverVersion = "<你给这一版起的标识>";`
3. 文件末尾四个 `extern "C"` 导出符号（照抄，不要改）：

```cpp
extern "C" rsi::kernel::SolverBase* rsi_solver_create() {
  return new GeneratedSolver();
}
extern "C" void rsi_solver_destroy(rsi::kernel::SolverBase* p) { delete p; }
extern "C" const char* rsi_solver_version() { return kSolverVersion; }
extern "C" unsigned rsi_solver_abi() {
  return rsi::kernel::kSolverApiAbiVersion;
}
```

`rsi_solver_abi` 不是可有可无的装饰：加载器会核对它与主程序的
`kSolverApiAbiVersion`，不一致或没导出就**拒绝加载**。因为插件是经 vtable 调
`SolverApi` 的虚函数的，两侧 `solver_api.h` 版本不同时槽位会错位，插件会调到
**错误的函数**，后果是静默段错误、没有任何指向真因的诊断。

只 include 这些头（**多一个都不行**，见 §6）：

```cpp
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "rsi/kernel/solver_api.h"
```

---

## 2. 你必须实现的三个虚函数

```cpp
class GeneratedSolver final : public rsi::kernel::SolverBase {
 public:
  Identity identity() const noexcept override;
  std::vector<std::unique_ptr<rsi::kernel::Metric>> MakeMetrics() override;
  rsi::kernel::Solution Run(rsi::kernel::SolverApi& api,
                            const rsi::kernel::Observation& observation) override;
};
```

- `identity()`：`solver_version` 填 `kSolverVersion`，`prompt_version` 与
  `kernel_abi_version` 填 `"v0"`。
- `MakeMetrics()`：**返回空 vector 是合法的**。Kernel 只在超过上限时拒绝。
  第一版就返回空——自带度量会把「策略差异」与「度量实现差异」混在一起。
- `Run()`：真正的推理。返回一个 `Solution`。

---

## 3. Run 里可用的全部手段（`SolverApi`）

| 方法 | 作用 | 扣哪个预算分量 |
|---|---|---|
| `schema()` | 只读的类型/标签/属性视图 | 不扣 |
| `ledger()` | 只读余额；`search_budget_exhausted()` | 不扣 |
| `state()` | 只读的 **Kernel 拥有**的事实 | 不扣 |
| `RequestGuidance(req)` | 取候选规则模板（LLM_reason 通道） | kModelCall |
| `Ground(motif)` | 枚举与 θ 一致的全部合法 grounding | kGraphOp + kPredicateEval |
| `Ground(motif, max_expansions)` | **有界**枚举：至多 `max_expansions` 次扩展即停（0=用 Kernel 默认上限）。撞上限时 `matching_exhaustive=false`、`applications` 是部分结果。graph_op 扣费 ≤ `max_expansions`，故传 `ledger().remaining(kGraphOp)` 即可保证这次 Ground 不烧穿预算 | kGraphOp + kPredicateEval |
| `Check(objection)` | 提交反假设让 Kernel 检验 | kGraphOp / kPredicateEval |
| `Certify(req)` | 为一个 grounding 申请证书 | kCertificate |
| `Assemble(chain)` | 提交链让 Kernel 组装 | kPredicateEval |
| `Invalidate(cause)` | 报一个失效成因，Kernel 做传播 | kInvalidation |
| `Charge(c, amount)` | 从搜索预算扣 | — |
| `ChargeFinalization(c, amount)` | 从预留预算 B_s 扣，只给定稿/合成 | — |
| `Finalize(solution)` | 提交 (a, C, D) 做 K2 检查 | 预留预算 |

**你没有任何裁决权。** 你不能自己判断一个原子是否成立、一个 grounding 是否合法、
一条链是否无环。这些只有 Kernel 能算（不变量 R1）。你能做的只有
**猜测**（提哪些假设、按什么顺序试、留几条），然后交给 Kernel 判。

---

## 4. 一轮推理的骨架

```
1. RequestGuidance 取模板集（这是你唯一的假设来源）
2. 对每个 anchor × 每条模板：
   a. 构造 Motif = (rule, goal_condition, θ 部分绑定)
   b. Ground(motif) → 一批 application
   c. 对每个 state == kLocallyChecked 的 application：
      - 组 CertifyRequest，叶前提 = grounding 下所有**正**边原子
      - Certify → 拿到 kCertified 才算数
      - 组 Chain，Assemble
3. 合成 Answer（见 §5）
4. Finalize(solution)
5. return solution
```

### 4.1 θ 的绑定：从 `observation.facts` 读 head，**不要**把 root 绑到 anchor

这是本项目踩过的最贵的一个坑。

`Observation` 给你 `anchors`（要解释的目标顶点）与 `facts`（目标事实，
形如 `"e(386476,7,386912)"`，即 `EdgeFactId(src, label, dst)`）。

**anchor 是 goal condition 的宾语，不是主语。** 实测 FinReflectKG 全部
300 个已解析案例，anchor 都是 golden 路径的**末节点**。而模板 head 的
`root_var` 通常是主语位。所以「把 root_var 绑到 anchor」会让 Ground
拿一个 `FIN_METRIC` 顶点去满足声明为 `ORG` 的 x0，类型检查把全部匹配刷掉，
产出 **0 个应用**。

而空 Solution **平凡通过 K2 的全部六条检查**，于是这个错在输出上长得跟
「跑通了但没找到解释」一模一样。

正确做法：

```cpp
const auto* head = std::get_if<k::EdgePredicate>(&rule.head.body);
for (const std::string& fact : observation.facts) {
  k::VertexId src, dst; k::SymbolId label;
  if (!k::ParseEdgeFactId(fact, &src, &label, &dst)) continue;
  if (head == nullptr || label != head->label) continue;
  if (!motif.theta.Binds(head->var_src))
    motif.theta.entries.emplace_back(head->var_src, src);
  if (!motif.theta.Binds(head->var_dst))
    motif.theta.entries.emplace_back(head->var_dst, dst);
}
// 读不出来时才退回「根绑到 anchor」——Ground 要求根已绑定，否则没有枚举起点
if (!motif.theta.Binds(root_var))
  motif.theta.entries.emplace_back(root_var, anchor);
```

`Binds` 判重是必须的：同一个变量绑两个值会让 θ 自相矛盾，
而这种矛盾在枚举里表现为**静默的零匹配**，不是错误。

### 4.2 叶前提必须用 `k::EdgeFactId` 生成

```cpp
creq.leaf_premises.push_back(k::EdgeFactId(*src, e->label, *dst));
```

**不要自己拼字符串。** 叶前提以字符串形式出现在两处——你提交
`CertifyRequest::leaf_premises`，Kernel 拿它与 E_O 比对。两侧各拼一次
就必然漂移，而漂移的后果是**所有 Certify 都被拒**，端到端跑不出任何证书，
看起来像「推理能力不足」。

只把**正**边原子（`!atom.negated`）当叶前提。负原子断言的是该边
**不**成立，拿它当证据会凭空造出一条图里没有的边。

### 4.3 预算检查

在 anchor 循环与模板循环的开头都要查：

```cpp
if (api.ledger().search_budget_exhausted()) break;
```

不查也不会崩（Kernel 会拦住 Ground/Check/Certify/Assemble），
但你会白跑很多轮。`Finalize` **不受搜索预算拦截**（它从预留 B_s 扣），
所以预算耗尽后仍然交得出答案。

---

## 5. 输出契约与 K2 的六条检查

`Finalize` 会逐条检查，**全过才算合规**。任何一条不过，这一案的
fitness 直接判为不可评分（不是扣分，是不评分）。

| # | 检查 | 怎么满足 |
|---|---|---|
| 1 | `Claims(a) ⊆ Facts(C)` | 每条 claim 的 `certificate` 必须存在、未撤销、状态为 `kCertified` |
| 2 | 读法未被升级 | `claim.reading` 不得强于其证书所依据规则的 reading；Σ_tr = ∅ 时任何 `kTrusted` 都被拒 |
| 3 | 有 certified rival 时不得声称机制唯一 | 没依据就把 `claims_unique_mechanism = false` |
| 4 | 有相关 unresolved 时不得声称完全认证 | 没依据就把 `claims_full_certification = false` |
| 5 | 可重放 | Kernel 自己 replay，你不用管 |
| 6 | **文本覆盖率 = 1.0** | `answer.text` 的非空白字符必须 100% 落在已注册 claim 的 `[text_begin, text_end)` **区间并集**内 |

第 6 条是最容易栽的：阈值是 **1.0**，不是 0.9。任何游离在 claim 之外的
连接词都会让它不过。最省事的做法是 `text` 就是各 `claim_text` 的**逐条拼接**，
每条 claim 记录自己的偏移：

```cpp
claim.text_begin = text.size();
claim.claim_text = "...";                    // 不得含未登记的自由叙述
claim.text_end = claim.text_begin + claim.claim_text.size();
text.append(claim.claim_text);
```

`claim_text` 里**用顶点 id 而不是实体名**：你拿不到顶点名
（`schema()` 只给符号名），编造名字会让答案文本与认证内容脱节。

### 5.1 必须调 Finalize，且返回值必须与定稿值一致

两条硬性要求，都由 harness 强制检查：

1. **不调 `Finalize` 是硬故障**，不是「交了个空答案」。harness 会把这一案
   判为 `completed = false`、契约不成立。空答案与未定稿必须可区分。
2. **`Run` 返回的 Solution 必须就是你传给 `Finalize` 的那一份。**
   harness 评分只认 `Finalize` 检查过的那份，两者不一致会直接判契约不成立。
   这不是多余的检查：返回值与 Finalize 的入参是两个独立通道，
   `Finalize(A)` 过 K2 然后 `return B` 就能让 harness 在一份从未过契约检查的
   产物上算分，而且从分数上完全看不出来。

即使一条模板都没拿到，也要走完合成与 `Finalize`，产出一个合规的空答案。
提前 return 会让「无模板可用」与「崩在中途」在输出上不可区分。

---

## 6. Gate A 的静态禁令（违反即淘汰，不进评测）

1. **不得 include `rsi/kernel/harness_api.h`**，也不得经任何路径传递 include 它。
   那个头持有 golden label 的访问权，是 R3（演化空间不得看见 golden）的边界。
   检查是**传递性**的（`g++ -H` 展开整棵 include 树），改个间接 include 绕不过去。
   `solver_api.h` / `language.h` / `types.h` / `metric.h` 是安全的。
2. **不得自带裁决逻辑**：不得自己判断原子真假、grounding 合法性、链的无环性。
   那是 Kernel 的独占权（R1）。
3. **不得读任何文件、不得发网络请求、不得起线程**。
   你只有 `SolverApi` 这一个对外通道。
4. **不得给 `kWall` 记账**：`api.Charge(k::CostComponent::kWall, ...)` 与
   `ChargeFinalization(kWall, ...)` 都会被 Kernel **拒绝**。
   墙钟由 Kernel 独家按实测毫秒记（含你在两次调用之间花的时间，
   记在 `kSolverSide` 桶里）。自报 0 是把成本挪进不计费桶，
   自报非 0 是与实测值重复计数、污染 Gate C 的守恒比例。

---

## 7. 策略空间：你被允许改什么

`Run` 里的一切**猜测性**决定都是你的演化面：

- 三条提议通道的优先级与取舍（本版只有 guidance 一条通道可用）
- 模板的选择、排序、截断
- objection 的构造与排序（五类：premise / binding / counterexample / control / rival）
- 攻防预算切分（Q⁺ / Q⁻ 的比例）
- beam 宽度与质量阈值
- 链的组装方式（单跳 / 多跳）、去重策略
  - ⚠ **多跳延伸必须用有界 `Ground(motif, max_expansions)`**：延伸时把上一跳
    head 的 dst 变量释放后再 Ground，会枚举该顶点的**全部出边**——高度数顶点上
    无界 Ground 一次能枚举 ~100000 条、把整案 graph_op 预算一次烧光，且 graph_op
    在 Ground **内部**就扣完了，等你拿到返回结果时预算已耗尽、连首跳已认证的链都
    会因后续 `Assemble` 被 `BudgetExhausted` 挡住而丢失（实测第 8 代 19/51 案因此
    从零链变 recall=0）。传 `max_expansions = ledger().remaining(kGraphOp)`（或更小、
    为 `Assemble` 预留余量）即可把这次枚举的扣费界定住。撞上限时
    `matching_exhaustive=false`，须把它当**部分结果**处理，不得当穷尽。
- 答案合成的组织方式（但必须满足 §5 的第 6 条）
- 内部度量的实现（经 `MakeMetrics` 注册，Kernel 索取）

**不能改**：什么算好（K1/K2 的定义与阈值）、准入条件、population 划分。
那些属 Instance 声明与 Kernel，是 R3 的红线。

---

## 8. 构建

你的 `.cc` 会被这样编成一个 `.so`：

```bash
g++-14 -std=c++20 -Wall -Wextra -O2 -fPIC -shared \
    -I kernel/include -o <候选>.so <候选>.cc
```

注意**没有链接任何 Kernel 的 `.cc`**。Kernel 只存在于 driver 主程序里，
由 `-rdynamic` 导出符号供插件解析。

如果你自己链一份 Kernel 源码，编译能过、也能跑，但那会产生**两份 Kernel**：
两套符号表、两个 CertificateStore、两个 Ledger。于是你对话的裁判与 harness
用来算 K1/K2 的裁判不是同一个对象，你申请到的证书在 harness 那侧查不到。
这在编译链接期完全看不出来。

---

## 9. 交付前的自检清单

- [ ] 只有 §1 列出的那几个 include
- [ ] `GeneratedSolver` 实现了三个虚函数
- [ ] 三个 `extern "C"` 导出符号齐全，`kSolverVersion` 有值
- [ ] head 绑定从 `observation.facts` 读，不是把 root 绑到 anchor
- [ ] 叶前提用 `k::EdgeFactId` 生成，且只取正边原子
- [ ] 两个循环开头都查了 `search_budget_exhausted()`
- [ ] `answer.text` 是各 `claim_text` 的逐条拼接，偏移连续无缝
- [ ] `claims_unique_mechanism` 与 `claims_full_certification` 都是 `false`
    （除非你真的有依据）
- [ ] 无论有没有模板，都走到 `Finalize`
- [ ] `return` 的就是传给 `Finalize` 的那一份
- [ ] 没有任何 `Charge(kWall, ...)`
