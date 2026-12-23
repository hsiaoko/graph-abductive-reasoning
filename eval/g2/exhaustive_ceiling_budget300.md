# 选择循环（proposer = exhaustive）

- 起始现役：`g1_t0_b0_d0`　最终现役：`g1_t0_b1_d0`
- 提议 143 个候选，接受 **4** 个
- val 池 333 案，每次评 100 案；test 池 222 案（不相交，split_seed=20261222）
- 预算额度 graph_op/cert/pred_eval = 300.0/300.0/300.0

## Gate C：成本归因守恒

- 状态：**implemented**（§8.2 阈值：聚合被记账比例 ≥ 0.95，且未记账绝对量 ≥ 1.0 ms 才判失败）
- 可判定候选的聚合比例：min 0.9896 / median 0.9998 / max 1.0000
- 判定分布：通过 143、**失败淘汰 0**、无从判定 0

ratio = Σ(各阶段实测墙钟) / Σ(总墙钟)。账本只在 Solver 调用 Kernel
API 时扣费，所以 1 − ratio 就是**完全不计费**的部分。
2026-12-23 实装前这一段占 4–23%（逐案 Gate C 只有 6/15 通过），
实装后由 `KernelPhase::kSolverSide` 桶测出并计费，聚合比例 0.9999。

## 候选明细

| # | 候选 | Gate A | Gate B | Gate C | mean cov | mean f1 | mean cost | 聚合更优 | 配对 W/L/T | 判定 | 原因 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | `g1_t1_b0_d0` | ✅ | ✅ | ✅ 0.9966 | 0.5000 | 0.2309 | 24 | ✅ | 52/6/0 | accept | fitness_better |
| 1 | `g1_t2_b0_d0` | ✅ | ✅ | ✅ 1.0000 | 0.5431 | 0.2023 | 198 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 2 | `g1_t3_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5431 | 0.1988 | 200 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 3 | `g1_t4_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5431 | 0.1877 | 205 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 4 | `g1_t6_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5431 | 0.1859 | 210 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 5 | `g1_t8_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5431 | 0.1836 | 215 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 6 | `g1_t12_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6322 | 0.1932 | 252 | ❌ | 6/52/0 | reject | aggregate_not_better |
| 7 | `g1_t16_b0_d0` | ✅ | ✅ | ✅ 0.9998 | 0.6322 | 0.1922 | 258 | ❌ | 6/52/0 | reject | aggregate_not_better |
| 8 | `g1_t0_b0_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ✅ | 38/20/0 | accept | fitness_better |
| 9 | `g1_t1_b0_d1` | ✅ | ✅ | ✅ 0.9900 | 0.4626 | 0.3362 | 10 | ❌ | 52/6/0 | reject | aggregate_not_better |
| 10 | `g1_t2_b0_d1` | ✅ | ✅ | ✅ 1.0000 | 0.5057 | 0.3707 | 166 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 11 | `g1_t3_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 167 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 12 | `g1_t4_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 169 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 13 | `g1_t6_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 171 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 14 | `g1_t8_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 174 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 15 | `g1_t12_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5230 | 0.3879 | 185 | ✅ | 25/0/33 | accept | fitness_better |
| 16 | `g1_t16_b0_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/25/33 | reject | aggregate_not_better |
| 17 | `g1_t0_b1_d0` | ✅ | ✅ | ✅ 0.9991 | 0.5230 | 0.3879 | 54 | ✅ | 49/0/9 | accept | fitness_better |
| 18 | `g1_t1_b1_d0` | ✅ | ✅ | ✅ 0.9902 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 19 | `g1_t2_b1_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 20 | `g1_t3_b1_d0` | ✅ | ✅ | ✅ 0.9997 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 21 | `g1_t4_b1_d0` | ✅ | ✅ | ✅ 0.9997 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 22 | `g1_t6_b1_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 23 | `g1_t8_b1_d0` | ✅ | ✅ | ✅ 0.9995 | 0.5057 | 0.3707 | 54 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 24 | `g1_t12_b1_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5230 | 0.3879 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 25 | `g1_t16_b1_d0` | ✅ | ✅ | ✅ 0.9991 | 0.5230 | 0.3879 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 26 | `g1_t0_b1_d1` | ✅ | ✅ | ✅ 0.9990 | 0.5230 | 0.3879 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 27 | `g1_t1_b1_d1` | ✅ | ✅ | ✅ 0.9896 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 28 | `g1_t2_b1_d1` | ✅ | ✅ | ✅ 0.9997 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 29 | `g1_t3_b1_d1` | ✅ | ✅ | ✅ 0.9997 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 30 | `g1_t4_b1_d1` | ✅ | ✅ | ✅ 0.9996 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 31 | `g1_t6_b1_d1` | ✅ | ✅ | ✅ 0.9995 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 32 | `g1_t8_b1_d1` | ✅ | ✅ | ✅ 0.9994 | 0.5057 | 0.3707 | 54 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 33 | `g1_t12_b1_d1` | ✅ | ✅ | ✅ 0.9992 | 0.5230 | 0.3879 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 34 | `g1_t16_b1_d1` | ✅ | ✅ | ✅ 0.9990 | 0.5230 | 0.3879 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 35 | `g1_t0_b2_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5330 | 0.3339 | 72 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 36 | `g1_t1_b2_d0` | ✅ | ✅ | ✅ 0.9935 | 0.4727 | 0.2948 | 13 | ❌ | 10/37/11 | reject | aggregate_not_better |
| 37 | `g1_t2_b2_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5158 | 0.3155 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 38 | `g1_t3_b2_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5158 | 0.3155 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 39 | `g1_t4_b2_d0` | ✅ | ✅ | ✅ 0.9997 | 0.5158 | 0.3155 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 40 | `g1_t6_b2_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5158 | 0.3155 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 41 | `g1_t8_b2_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5158 | 0.3155 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 42 | `g1_t12_b2_d0` | ✅ | ✅ | ✅ 0.9994 | 0.5330 | 0.3339 | 72 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 43 | `g1_t16_b2_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5330 | 0.3339 | 72 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 44 | `g1_t0_b2_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 45 | `g1_t1_b2_d1` | ✅ | ✅ | ✅ 0.9897 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 46 | `g1_t2_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 47 | `g1_t3_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 48 | `g1_t4_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 49 | `g1_t6_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 50 | `g1_t8_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 51 | `g1_t12_b2_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5230 | 0.3879 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 52 | `g1_t16_b2_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 53 | `g1_t0_b3_d0` | ✅ | ✅ | ✅ 0.9994 | 0.5374 | 0.2907 | 86 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 54 | `g1_t1_b3_d0` | ✅ | ✅ | ✅ 0.9944 | 0.4770 | 0.2648 | 15 | ❌ | 10/37/11 | reject | aggregate_not_better |
| 55 | `g1_t2_b3_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5201 | 0.2773 | 85 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 56 | `g1_t3_b3_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5201 | 0.2773 | 85 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 57 | `g1_t4_b3_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5201 | 0.2740 | 85 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 58 | `g1_t6_b3_d0` | ✅ | ✅ | ✅ 0.9997 | 0.5201 | 0.2740 | 86 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 59 | `g1_t8_b3_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5201 | 0.2740 | 86 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 60 | `g1_t12_b3_d0` | ✅ | ✅ | ✅ 0.9995 | 0.5374 | 0.2907 | 86 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 61 | `g1_t16_b3_d0` | ✅ | ✅ | ✅ 0.9994 | 0.5374 | 0.2907 | 86 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 62 | `g1_t0_b3_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 63 | `g1_t1_b3_d1` | ✅ | ✅ | ✅ 0.9899 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 64 | `g1_t2_b3_d1` | ✅ | ✅ | ✅ 1.0000 | 0.5057 | 0.3707 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 65 | `g1_t3_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 66 | `g1_t4_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 67 | `g1_t6_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 68 | `g1_t8_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 69 | `g1_t12_b3_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5230 | 0.3879 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 70 | `g1_t16_b3_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 71 | `g1_t0_b4_d0` | ✅ | ✅ | ✅ 0.9997 | 0.5560 | 0.2844 | 112 | ❌ | 7/42/9 | reject | aggregate_not_better |
| 72 | `g1_t1_b4_d0` | ✅ | ✅ | ✅ 0.9952 | 0.4828 | 0.2564 | 17 | ❌ | 11/36/11 | reject | aggregate_not_better |
| 73 | `g1_t2_b4_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5259 | 0.2604 | 108 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 74 | `g1_t3_b4_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5259 | 0.2592 | 109 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 75 | `g1_t4_b4_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5259 | 0.2541 | 110 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 76 | `g1_t6_b4_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5259 | 0.2541 | 110 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 77 | `g1_t8_b4_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5259 | 0.2541 | 110 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 78 | `g1_t12_b4_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5560 | 0.2844 | 112 | ❌ | 7/42/9 | reject | aggregate_not_better |
| 79 | `g1_t16_b4_d0` | ✅ | ✅ | ✅ 0.9997 | 0.5560 | 0.2844 | 112 | ❌ | 7/42/9 | reject | aggregate_not_better |
| 80 | `g1_t0_b4_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 81 | `g1_t1_b4_d1` | ✅ | ✅ | ✅ 0.9896 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 82 | `g1_t2_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 83 | `g1_t3_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 84 | `g1_t4_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 85 | `g1_t6_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 86 | `g1_t8_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 87 | `g1_t12_b4_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5230 | 0.3879 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 88 | `g1_t16_b4_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 89 | `g1_t0_b6_d0` | ✅ | ✅ | ✅ 0.9997 | 0.5560 | 0.2434 | 125 | ❌ | 3/46/9 | reject | aggregate_not_better |
| 90 | `g1_t1_b6_d0` | ✅ | ✅ | ✅ 0.9958 | 0.4828 | 0.2393 | 19 | ❌ | 9/38/11 | reject | aggregate_not_better |
| 91 | `g1_t2_b6_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5259 | 0.2328 | 117 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 92 | `g1_t3_b6_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5259 | 0.2305 | 118 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 93 | `g1_t4_b6_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5259 | 0.2231 | 120 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 94 | `g1_t6_b6_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5259 | 0.2231 | 120 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 95 | `g1_t8_b6_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5259 | 0.2228 | 121 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 96 | `g1_t12_b6_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5560 | 0.2434 | 125 | ❌ | 3/46/9 | reject | aggregate_not_better |
| 97 | `g1_t16_b6_d0` | ✅ | ✅ | ✅ 0.9997 | 0.5560 | 0.2434 | 125 | ❌ | 3/46/9 | reject | aggregate_not_better |
| 98 | `g1_t0_b6_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 99 | `g1_t1_b6_d1` | ✅ | ✅ | ✅ 0.9896 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 100 | `g1_t2_b6_d1` | ✅ | ✅ | ✅ 1.0000 | 0.5057 | 0.3707 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 101 | `g1_t3_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 102 | `g1_t4_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 103 | `g1_t6_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 104 | `g1_t8_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 105 | `g1_t12_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5230 | 0.3879 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 106 | `g1_t16_b6_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 107 | `g1_t0_b8_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5747 | 0.2357 | 167 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 108 | `g1_t1_b8_d0` | ✅ | ✅ | ✅ 0.9963 | 0.4885 | 0.2371 | 20 | ❌ | 9/38/11 | reject | aggregate_not_better |
| 109 | `g1_t2_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.2236 | 157 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 110 | `g1_t3_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.2213 | 158 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 111 | `g1_t4_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.2132 | 160 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 112 | `g1_t6_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.2126 | 161 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 113 | `g1_t8_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.2117 | 162 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 114 | `g1_t12_b8_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5747 | 0.2357 | 167 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 115 | `g1_t16_b8_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5747 | 0.2357 | 167 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 116 | `g1_t0_b8_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 117 | `g1_t1_b8_d1` | ✅ | ✅ | ✅ 0.9897 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 118 | `g1_t2_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 119 | `g1_t3_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 120 | `g1_t4_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 121 | `g1_t6_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 122 | `g1_t8_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 123 | `g1_t12_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5230 | 0.3879 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 124 | `g1_t16_b8_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 125 | `g1_t0_b12_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5876 | 0.2182 | 187 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 126 | `g1_t1_b12_d0` | ✅ | ✅ | ✅ 0.9964 | 0.4885 | 0.2318 | 22 | ❌ | 9/38/11 | reject | aggregate_not_better |
| 127 | `g1_t2_b12_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.2100 | 172 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 128 | `g1_t3_b12_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.2072 | 173 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 129 | `g1_t4_b12_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.1989 | 175 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 130 | `g1_t6_b12_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.1983 | 176 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 131 | `g1_t8_b12_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.1969 | 177 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 132 | `g1_t12_b12_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5876 | 0.2182 | 186 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 133 | `g1_t16_b12_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5876 | 0.2182 | 187 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 134 | `g1_t0_b12_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 135 | `g1_t1_b12_d1` | ✅ | ✅ | ✅ 0.9897 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 136 | `g1_t2_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 137 | `g1_t3_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 138 | `g1_t4_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 139 | `g1_t6_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 140 | `g1_t8_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 141 | `g1_t12_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5230 | 0.3879 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 142 | `g1_t16_b12_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |

