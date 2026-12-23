# 选择循环（proposer = random）

- 起始现役：`g1_t0_b0_d0`　最终现役：`g1_t16_b1_d1`
- 提议 40 个候选，接受 **2** 个
- val 池 333 案，每次评 100 案；test 池 222 案（不相交，split_seed=20261222）
- 预算额度 graph_op/cert/pred_eval = 1500.0/1500.0/1500.0

## Gate C：成本归因守恒

- 状态：**implemented**（§8.2 阈值：聚合被记账比例 ≥ 0.95，且未记账绝对量 ≥ 1.0 ms 才判失败）
- 可判定候选的聚合比例：min 0.9661 / median 0.9997 / max 0.9999
- 判定分布：通过 40、**失败淘汰 0**、无从判定 0

ratio = Σ(各阶段实测墙钟) / Σ(总墙钟)。账本只在 Solver 调用 Kernel
API 时扣费，所以 1 − ratio 就是**完全不计费**的部分。
2026-12-23 实装前这一段占 4–23%（逐案 Gate C 只有 6/15 通过），
实装后由 `KernelPhase::kSolverSide` 桶测出并计费，聚合比例 0.9999。

## 候选明细

| # | 候选 | Gate A | Gate B | Gate C | mean cov | mean f1 | mean cost | 聚合更优 | 配对 W/L/T | 判定 | 原因 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | `g1_t2_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6121 | 0.2160 | 480 | ✅ | 45/4/9 | accept | fitness_better |
| 1 | `g1_t16_b1_d1` | ✅ | ✅ | ✅ 0.9986 | 0.6034 | 0.4483 | 132 | ✅ | 56/0/2 | accept | fitness_better |
| 2 | `g1_t16_b3_d0` | ✅ | ✅ | ✅ 0.9990 | 0.6178 | 0.3200 | 221 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 3 | `g1_t8_b8_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6121 | 0.2041 | 485 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 4 | `g1_t1_b8_d0` | ✅ | ✅ | ✅ 0.9949 | 0.4885 | 0.2371 | 20 | ❌ | 2/45/11 | reject | aggregate_not_better |
| 5 | `g1_t3_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 581 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 6 | `g1_t3_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6293 | 0.1245 | 1245 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 7 | `g1_t8_b2_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5963 | 0.3586 | 177 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 8 | `g1_t16_b2_d0` | ✅ | ✅ | ✅ 0.9989 | 0.6135 | 0.3770 | 177 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 9 | `g1_t6_b1_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 10 | `g1_t3_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 581 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 11 | `g1_t12_b12_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 801 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 12 | `g1_t3_b2_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5963 | 0.3586 | 176 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 13 | `g1_t4_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 737 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 14 | `g1_t4_b1_d0` | ✅ | ✅ | ✅ 0.9994 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 15 | `g1_t2_b6_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6063 | 0.2380 | 343 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 16 | `g1_t8_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6293 | 0.1091 | 1614 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 17 | `g1_t6_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 778 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 18 | `g1_t1_b1_d1` | ✅ | ✅ | ✅ 0.9663 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 19 | `g1_t1_b0_d1` | ✅ | ✅ | ✅ 0.9669 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 20 | `g1_t4_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 737 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 21 | `g1_t12_b6_d0` | ✅ | ✅ | ✅ 0.9996 | 0.6365 | 0.2486 | 351 | ❌ | 3/53/2 | reject | aggregate_not_better |
| 22 | `g1_t12_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.7184 | 0.1187 | 1669 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 23 | `g1_t2_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 576 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 24 | `g1_t12_b1_d0` | ✅ | ✅ | ✅ 0.9989 | 0.6034 | 0.4483 | 132 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 25 | `g1_t8_b4_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6063 | 0.2735 | 320 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 26 | `g1_t16_b4_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 27 | `g1_t8_b3_d0` | ✅ | ✅ | ✅ 0.9994 | 0.6006 | 0.3033 | 220 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 28 | `g1_t2_b2_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5963 | 0.3586 | 176 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 29 | `g1_t0_b12_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6681 | 0.1934 | 536 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 30 | `g1_t4_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6293 | 0.1132 | 1513 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 31 | `g1_t16_b6_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 32 | `g1_t16_b0_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 33 | `g1_t8_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 790 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 34 | `g1_t12_b8_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6552 | 0.2282 | 490 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 35 | `g1_t1_b3_d1` | ✅ | ✅ | ✅ 0.9661 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 36 | `g1_t1_b6_d0` | ✅ | ✅ | ✅ 0.9913 | 0.4828 | 0.2393 | 19 | ❌ | 2/45/11 | reject | aggregate_not_better |
| 37 | `g1_t0_b2_d0` | ✅ | ✅ | ✅ 0.9988 | 0.6135 | 0.3770 | 177 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 38 | `g1_t0_b1_d0` | ✅ | ✅ | ✅ 0.9987 | 0.6034 | 0.4483 | 132 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 39 | `g1_t2_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 576 | ❌ | 0/44/14 | reject | aggregate_not_better |

