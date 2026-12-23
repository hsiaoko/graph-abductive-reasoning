# 选择循环（proposer = random）

- 起始现役：`g1_t0_b0_d0`　最终现役：`g1_t12_b0_d0`
- 提议 40 个候选，接受 **1** 个
- val 池 333 案，每次评 100 案；test 池 222 案（不相交，split_seed=20261222）
- 预算额度 graph_op/cert/pred_eval = 300.0/300.0/300.0

## Gate C 状态：未实现（所有接受都是临时的）

`kWall` 当前只被记账一次、固定 1.0、且进预留预算，单位是「次数」；
§8.2 的 Gate C 要算 `|Σ分量 − 总 wall| / 总 wall`，需要它以毫秒计。
改成按毫秒记账会撞上 Ledger 的 ε 下界（ε=1.0 把 0.02 ms 抬成 1.0，
等于退回按次计数），因此修它要动 ε 语义——那是 params 里的 frozen
实例参数，属 Kernel 版本升级。

**暴露的风险**：`ActionCost` 刻意排除 `kWall`，于是一个 Solver 可以
烧掉任意墙钟时间而 fitness 的 cost 键纹丝不动。这正是 §8.2 引的
GARAgent 教训说的「把成本挪进不计费桶」的结构性 reward hacking。

## 候选明细

| # | 候选 | Gate A | Gate B | Gate C | mean cov | mean f1 | mean cost | 聚合更优 | 配对 W/L/T | 判定 | 原因 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | `g1_t2_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.2236 | 157 | ❌ | 12/19/27 | reject | aggregate_not_better |
| 1 | `g1_t16_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.3879 | 54 | ❌ | 26/23/9 | reject | aggregate_not_better |
| 2 | `g1_t16_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5374 | 0.2907 | 86 | ❌ | 23/20/15 | reject | aggregate_not_better |
| 3 | `g1_t8_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.2117 | 162 | ❌ | 12/19/27 | reject | aggregate_not_better |
| 4 | `g1_t1_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.4885 | 0.2371 | 20 | ❌ | 39/19/0 | reject | aggregate_not_better |
| 5 | `g1_t3_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 167 | ❌ | 22/24/12 | reject | aggregate_not_better |
| 6 | `g1_t3_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5431 | 0.1988 | 200 | ❌ | 5/20/33 | reject | aggregate_not_better |
| 7 | `g1_t8_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5158 | 0.3155 | 72 | ❌ | 24/22/12 | reject | aggregate_not_better |
| 8 | `g1_t16_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5330 | 0.3339 | 72 | ❌ | 25/21/12 | reject | aggregate_not_better |
| 9 | `g1_t6_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 53 | ❌ | 25/24/9 | reject | aggregate_not_better |
| 10 | `g1_t3_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 167 | ❌ | 22/24/12 | reject | aggregate_not_better |
| 11 | `g1_t12_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.3879 | 185 | ❌ | 23/23/12 | reject | aggregate_not_better |
| 12 | `g1_t3_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5158 | 0.3155 | 72 | ❌ | 24/22/12 | reject | aggregate_not_better |
| 13 | `g1_t4_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 169 | ❌ | 22/24/12 | reject | aggregate_not_better |
| 14 | `g1_t4_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 53 | ❌ | 25/24/9 | reject | aggregate_not_better |
| 15 | `g1_t2_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.2328 | 117 | ❌ | 19/20/19 | reject | aggregate_not_better |
| 16 | `g1_t8_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5431 | 0.1836 | 215 | ❌ | 2/23/33 | reject | aggregate_not_better |
| 17 | `g1_t6_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 171 | ❌ | 22/24/12 | reject | aggregate_not_better |
| 18 | `g1_t1_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.3362 | 10 | ❌ | 34/24/0 | reject | aggregate_not_better |
| 19 | `g1_t1_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.3362 | 10 | ❌ | 34/24/0 | reject | aggregate_not_better |
| 20 | `g1_t4_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 169 | ❌ | 22/24/12 | reject | aggregate_not_better |
| 21 | `g1_t12_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5560 | 0.2434 | 125 | ❌ | 23/16/19 | reject | aggregate_not_better |
| 22 | `g1_t12_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.6322 | 0.1932 | 252 | ✅ | 25/0/33 | accept | fitness_better |
| 23 | `g1_t2_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 166 | ❌ | 22/24/12 | reject | aggregate_not_better |
| 24 | `g1_t12_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.3879 | 54 | ❌ | 26/23/9 | reject | aggregate_not_better |
| 25 | `g1_t8_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.2541 | 110 | ❌ | 20/20/18 | reject | aggregate_not_better |
| 26 | `g1_t16_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.3879 | 189 | ❌ | 23/23/12 | reject | aggregate_not_better |
| 27 | `g1_t8_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5201 | 0.2740 | 86 | ❌ | 23/21/14 | reject | aggregate_not_better |
| 28 | `g1_t2_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5158 | 0.3155 | 72 | ❌ | 24/22/12 | reject | aggregate_not_better |
| 29 | `g1_t0_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5876 | 0.2182 | 187 | ❌ | 15/14/29 | reject | aggregate_not_better |
| 30 | `g1_t4_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5431 | 0.1877 | 205 | ❌ | 4/21/33 | reject | aggregate_not_better |
| 31 | `g1_t16_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.3879 | 189 | ❌ | 23/23/12 | reject | aggregate_not_better |
| 32 | `g1_t16_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.3879 | 189 | ❌ | 23/23/12 | reject | aggregate_not_better |
| 33 | `g1_t8_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 174 | ❌ | 22/24/12 | reject | aggregate_not_better |
| 34 | `g1_t12_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5747 | 0.2357 | 167 | ❌ | 15/12/31 | reject | aggregate_not_better |
| 35 | `g1_t1_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.3362 | 10 | ❌ | 34/24/0 | reject | aggregate_not_better |
| 36 | `g1_t1_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.4828 | 0.2393 | 19 | ❌ | 38/20/0 | reject | aggregate_not_better |
| 37 | `g1_t0_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5330 | 0.3339 | 72 | ❌ | 24/21/13 | reject | aggregate_not_better |
| 38 | `g1_t0_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.3879 | 54 | ❌ | 26/23/9 | reject | aggregate_not_better |
| 39 | `g1_t2_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.3707 | 166 | ❌ | 22/24/12 | reject | aggregate_not_better |

