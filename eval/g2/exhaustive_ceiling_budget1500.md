# 选择循环（proposer = exhaustive）

- 起始现役：`g1_t0_b0_d0`　最终现役：`g1_t0_b1_d0`
- 提议 143 个候选，接受 **4** 个
- val 池 333 案，每次评 100 案；test 池 222 案（不相交，split_seed=20261222）
- 预算额度 graph_op/cert/pred_eval = 1500.0/1500.0/1500.0

## Gate C：成本归因守恒

- 状态：**implemented**（§8.2 阈值：聚合被记账比例 ≥ 0.95，且未记账绝对量 ≥ 1.0 ms 才判失败）
- 可判定候选的聚合比例：min 0.9633 / median 0.9998 / max 1.0000
- 判定分布：通过 143、**失败淘汰 0**、无从判定 0

ratio = Σ(各阶段实测墙钟) / Σ(总墙钟)。账本只在 Solver 调用 Kernel
API 时扣费，所以 1 − ratio 就是**完全不计费**的部分。
2026-12-23 实装前这一段占 4–23%（逐案 Gate C 只有 6/15 通过），
实装后由 `KernelPhase::kSolverSide` 桶测出并计费，聚合比例 0.9999。

## 候选明细

| # | 候选 | Gate A | Gate B | Gate C | mean cov | mean f1 | mean cost | 聚合更优 | 配对 W/L/T | 判定 | 原因 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | `g1_t1_b0_d0` | ✅ | ✅ | ✅ 0.9951 | 0.5000 | 0.2309 | 25 | ✅ | 45/13/0 | accept | fitness_better |
| 1 | `g1_t2_b0_d0` | ✅ | ✅ | ✅ 1.0000 | 0.6293 | 0.1281 | 1229 | ❌ | 12/46/0 | reject | aggregate_not_better |
| 2 | `g1_t3_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6293 | 0.1245 | 1245 | ❌ | 12/46/0 | reject | aggregate_not_better |
| 3 | `g1_t4_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6293 | 0.1132 | 1513 | ❌ | 12/46/0 | reject | aggregate_not_better |
| 4 | `g1_t6_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6293 | 0.1114 | 1600 | ❌ | 12/46/0 | reject | aggregate_not_better |
| 5 | `g1_t8_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6293 | 0.1091 | 1614 | ❌ | 12/46/0 | reject | aggregate_not_better |
| 6 | `g1_t12_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.7184 | 0.1187 | 1669 | ❌ | 13/45/0 | reject | aggregate_not_better |
| 7 | `g1_t16_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.7184 | 0.1177 | 1676 | ❌ | 13/45/0 | reject | aggregate_not_better |
| 8 | `g1_t0_b0_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ✅ | 45/13/0 | accept | fitness_better |
| 9 | `g1_t1_b0_d1` | ✅ | ✅ | ✅ 0.9659 | 0.4626 | 0.3362 | 10 | ❌ | 45/13/0 | reject | aggregate_not_better |
| 10 | `g1_t2_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 576 | ❌ | 44/1/13 | reject | aggregate_not_better |
| 11 | `g1_t3_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 581 | ❌ | 44/1/13 | reject | aggregate_not_better |
| 12 | `g1_t4_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 737 | ❌ | 31/1/26 | reject | aggregate_not_better |
| 13 | `g1_t6_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 778 | ❌ | 27/1/30 | reject | aggregate_not_better |
| 14 | `g1_t8_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 790 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 15 | `g1_t12_b0_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 801 | ✅ | 25/0/33 | accept | fitness_better |
| 16 | `g1_t16_b0_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/25/33 | reject | aggregate_not_better |
| 17 | `g1_t0_b1_d0` | ✅ | ✅ | ✅ 0.9987 | 0.6034 | 0.4483 | 132 | ✅ | 56/0/2 | accept | fitness_better |
| 18 | `g1_t1_b1_d0` | ✅ | ✅ | ✅ 0.9633 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 19 | `g1_t2_b1_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 20 | `g1_t3_b1_d0` | ✅ | ✅ | ✅ 0.9995 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 21 | `g1_t4_b1_d0` | ✅ | ✅ | ✅ 0.9994 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 22 | `g1_t6_b1_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 23 | `g1_t8_b1_d0` | ✅ | ✅ | ✅ 0.9992 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 24 | `g1_t12_b1_d0` | ✅ | ✅ | ✅ 0.9990 | 0.6034 | 0.4483 | 132 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 25 | `g1_t16_b1_d0` | ✅ | ✅ | ✅ 0.9987 | 0.6034 | 0.4483 | 132 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 26 | `g1_t0_b1_d1` | ✅ | ✅ | ✅ 0.9987 | 0.6034 | 0.4483 | 132 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 27 | `g1_t1_b1_d1` | ✅ | ✅ | ✅ 0.9666 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 28 | `g1_t2_b1_d1` | ✅ | ✅ | ✅ 0.9996 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 29 | `g1_t3_b1_d1` | ✅ | ✅ | ✅ 0.9995 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 30 | `g1_t4_b1_d1` | ✅ | ✅ | ✅ 0.9994 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 31 | `g1_t6_b1_d1` | ✅ | ✅ | ✅ 0.9993 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 32 | `g1_t8_b1_d1` | ✅ | ✅ | ✅ 0.9991 | 0.5862 | 0.4310 | 132 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 33 | `g1_t12_b1_d1` | ✅ | ✅ | ✅ 0.9989 | 0.6034 | 0.4483 | 132 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 34 | `g1_t16_b1_d1` | ✅ | ✅ | ✅ 0.9987 | 0.6034 | 0.4483 | 132 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 35 | `g1_t0_b2_d0` | ✅ | ✅ | ✅ 0.9989 | 0.6135 | 0.3770 | 177 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 36 | `g1_t1_b2_d0` | ✅ | ✅ | ✅ 0.9859 | 0.4727 | 0.2948 | 13 | ❌ | 3/44/11 | reject | aggregate_not_better |
| 37 | `g1_t2_b2_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5963 | 0.3586 | 176 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 38 | `g1_t3_b2_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5963 | 0.3586 | 176 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 39 | `g1_t4_b2_d0` | ✅ | ✅ | ✅ 0.9995 | 0.5963 | 0.3586 | 176 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 40 | `g1_t6_b2_d0` | ✅ | ✅ | ✅ 0.9994 | 0.5963 | 0.3586 | 177 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 41 | `g1_t8_b2_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5963 | 0.3586 | 177 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 42 | `g1_t12_b2_d0` | ✅ | ✅ | ✅ 0.9991 | 0.6135 | 0.3770 | 177 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 43 | `g1_t16_b2_d0` | ✅ | ✅ | ✅ 0.9989 | 0.6135 | 0.3770 | 177 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 44 | `g1_t0_b2_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 45 | `g1_t1_b2_d1` | ✅ | ✅ | ✅ 0.9668 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 46 | `g1_t2_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 576 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 47 | `g1_t3_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 581 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 48 | `g1_t4_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 737 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 49 | `g1_t6_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 778 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 50 | `g1_t8_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 790 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 51 | `g1_t12_b2_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 801 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 52 | `g1_t16_b2_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 53 | `g1_t0_b3_d0` | ✅ | ✅ | ✅ 0.9990 | 0.6178 | 0.3200 | 221 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 54 | `g1_t1_b3_d0` | ✅ | ✅ | ✅ 0.9823 | 0.4770 | 0.2648 | 15 | ❌ | 3/44/11 | reject | aggregate_not_better |
| 55 | `g1_t2_b3_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6006 | 0.3066 | 219 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 56 | `g1_t3_b3_d0` | ✅ | ✅ | ✅ 0.9996 | 0.6006 | 0.3066 | 219 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 57 | `g1_t4_b3_d0` | ✅ | ✅ | ✅ 0.9996 | 0.6006 | 0.3033 | 220 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 58 | `g1_t6_b3_d0` | ✅ | ✅ | ✅ 0.9995 | 0.6006 | 0.3033 | 220 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 59 | `g1_t8_b3_d0` | ✅ | ✅ | ✅ 0.9994 | 0.6006 | 0.3033 | 220 | ❌ | 1/55/2 | reject | aggregate_not_better |
| 60 | `g1_t12_b3_d0` | ✅ | ✅ | ✅ 0.9992 | 0.6178 | 0.3200 | 221 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 61 | `g1_t16_b3_d0` | ✅ | ✅ | ✅ 0.9991 | 0.6178 | 0.3200 | 221 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 62 | `g1_t0_b3_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 63 | `g1_t1_b3_d1` | ✅ | ✅ | ✅ 0.9655 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 64 | `g1_t2_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 576 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 65 | `g1_t3_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 581 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 66 | `g1_t4_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 737 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 67 | `g1_t6_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 778 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 68 | `g1_t8_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 790 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 69 | `g1_t12_b3_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 801 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 70 | `g1_t16_b3_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 71 | `g1_t0_b4_d0` | ✅ | ✅ | ✅ 0.9995 | 0.6365 | 0.3038 | 322 | ❌ | 7/49/2 | reject | aggregate_not_better |
| 72 | `g1_t1_b4_d0` | ✅ | ✅ | ✅ 0.9897 | 0.4828 | 0.2564 | 17 | ❌ | 4/43/11 | reject | aggregate_not_better |
| 73 | `g1_t2_b4_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6063 | 0.2799 | 318 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 74 | `g1_t3_b4_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6063 | 0.2787 | 319 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 75 | `g1_t4_b4_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6063 | 0.2735 | 320 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 76 | `g1_t6_b4_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6063 | 0.2735 | 320 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 77 | `g1_t8_b4_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6063 | 0.2735 | 320 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 78 | `g1_t12_b4_d0` | ✅ | ✅ | ✅ 0.9996 | 0.6365 | 0.3038 | 322 | ❌ | 7/49/2 | reject | aggregate_not_better |
| 79 | `g1_t16_b4_d0` | ✅ | ✅ | ✅ 0.9995 | 0.6365 | 0.3038 | 322 | ❌ | 7/49/2 | reject | aggregate_not_better |
| 80 | `g1_t0_b4_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 81 | `g1_t1_b4_d1` | ✅ | ✅ | ✅ 0.9666 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 82 | `g1_t2_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 576 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 83 | `g1_t3_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 581 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 84 | `g1_t4_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 737 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 85 | `g1_t6_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 778 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 86 | `g1_t8_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 790 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 87 | `g1_t12_b4_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 801 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 88 | `g1_t16_b4_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 89 | `g1_t0_b6_d0` | ✅ | ✅ | ✅ 0.9996 | 0.6365 | 0.2486 | 351 | ❌ | 3/53/2 | reject | aggregate_not_better |
| 90 | `g1_t1_b6_d0` | ✅ | ✅ | ✅ 0.9914 | 0.4828 | 0.2393 | 19 | ❌ | 2/45/11 | reject | aggregate_not_better |
| 91 | `g1_t2_b6_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6063 | 0.2380 | 343 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 92 | `g1_t3_b6_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6063 | 0.2357 | 344 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 93 | `g1_t4_b6_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6063 | 0.2284 | 346 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 94 | `g1_t6_b6_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6063 | 0.2284 | 346 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 95 | `g1_t8_b6_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6063 | 0.2280 | 347 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 96 | `g1_t12_b6_d0` | ✅ | ✅ | ✅ 0.9996 | 0.6365 | 0.2486 | 351 | ❌ | 3/53/2 | reject | aggregate_not_better |
| 97 | `g1_t16_b6_d0` | ✅ | ✅ | ✅ 0.9995 | 0.6365 | 0.2486 | 351 | ❌ | 3/53/2 | reject | aggregate_not_better |
| 98 | `g1_t0_b6_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 99 | `g1_t1_b6_d1` | ✅ | ✅ | ✅ 0.9659 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 100 | `g1_t2_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 576 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 101 | `g1_t3_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 581 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 102 | `g1_t4_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 737 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 103 | `g1_t6_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 778 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 104 | `g1_t8_b6_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5862 | 0.4310 | 790 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 105 | `g1_t12_b6_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 801 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 106 | `g1_t16_b6_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 107 | `g1_t0_b8_d0` | ✅ | ✅ | ✅ 0.9996 | 0.6552 | 0.2282 | 491 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 108 | `g1_t1_b8_d0` | ✅ | ✅ | ✅ 0.9948 | 0.4885 | 0.2371 | 20 | ❌ | 2/45/11 | reject | aggregate_not_better |
| 109 | `g1_t2_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6121 | 0.2160 | 480 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 110 | `g1_t3_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6121 | 0.2137 | 481 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 111 | `g1_t4_b8_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6121 | 0.2057 | 483 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 112 | `g1_t6_b8_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6121 | 0.2050 | 484 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 113 | `g1_t8_b8_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6121 | 0.2041 | 485 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 114 | `g1_t12_b8_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6552 | 0.2282 | 490 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 115 | `g1_t16_b8_d0` | ✅ | ✅ | ✅ 0.9996 | 0.6552 | 0.2282 | 491 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 116 | `g1_t0_b8_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 117 | `g1_t1_b8_d1` | ✅ | ✅ | ✅ 0.9661 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 118 | `g1_t2_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 576 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 119 | `g1_t3_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 581 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 120 | `g1_t4_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 737 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 121 | `g1_t6_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 778 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 122 | `g1_t8_b8_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5862 | 0.4310 | 790 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 123 | `g1_t12_b8_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 801 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 124 | `g1_t16_b8_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 125 | `g1_t0_b12_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6681 | 0.1934 | 536 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 126 | `g1_t1_b12_d0` | ✅ | ✅ | ✅ 0.9948 | 0.4885 | 0.2318 | 22 | ❌ | 2/45/11 | reject | aggregate_not_better |
| 127 | `g1_t2_b12_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6121 | 0.1852 | 522 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 128 | `g1_t3_b12_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6121 | 0.1824 | 523 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 129 | `g1_t4_b12_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6121 | 0.1741 | 525 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 130 | `g1_t6_b12_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6121 | 0.1735 | 526 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 131 | `g1_t8_b12_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6121 | 0.1721 | 527 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 132 | `g1_t12_b12_d0` | ✅ | ✅ | ✅ 0.9997 | 0.6681 | 0.1934 | 536 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 133 | `g1_t16_b12_d0` | ✅ | ✅ | ✅ 0.9996 | 0.6681 | 0.1934 | 536 | ❌ | 2/54/2 | reject | aggregate_not_better |
| 134 | `g1_t0_b12_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 135 | `g1_t1_b12_d1` | ✅ | ✅ | ✅ 0.9668 | 0.4626 | 0.3362 | 10 | ❌ | 2/13/43 | reject | aggregate_not_better |
| 136 | `g1_t2_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 576 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 137 | `g1_t3_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 581 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 138 | `g1_t4_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 737 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 139 | `g1_t6_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 778 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 140 | `g1_t8_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5862 | 0.4310 | 790 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 141 | `g1_t12_b12_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 801 | ❌ | 0/56/2 | reject | aggregate_not_better |
| 142 | `g1_t16_b12_d1` | ✅ | ✅ | ✅ 0.9998 | 0.6034 | 0.4483 | 805 | ❌ | 0/56/2 | reject | aggregate_not_better |

