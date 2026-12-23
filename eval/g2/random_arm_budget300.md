# 选择循环（proposer = random）

- 起始现役：`g1_t0_b0_d0`　最终现役：`g1_t16_b1_d1`
- 提议 40 个候选，接受 **2** 个
- val 池 333 案，每次评 100 案；test 池 222 案（不相交，split_seed=20261222）
- 预算额度 graph_op/cert/pred_eval = 300.0/300.0/300.0

## Gate C：成本归因守恒

- 状态：**implemented**（§8.2 阈值：聚合被记账比例 ≥ 0.95，且未记账绝对量 ≥ 1.0 ms 才判失败）
- 可判定候选的聚合比例：min 0.9893 / median 0.9998 / max 1.0000
- 判定分布：通过 40、**失败淘汰 0**、无从判定 0

ratio = Σ(各阶段实测墙钟) / Σ(总墙钟)。账本只在 Solver 调用 Kernel
API 时扣费，所以 1 − ratio 就是**完全不计费**的部分。
2026-12-23 实装前这一段占 4–23%（逐案 Gate C 只有 6/15 通过），
实装后由 `KernelPhase::kSolverSide` 桶测出并计费，聚合比例 0.9999。

## 候选明细

| # | 候选 | Gate A | Gate B | Gate C | mean cov | mean f1 | mean cost | 聚合更优 | 配对 W/L/T | 判定 | 原因 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | `g1_t2_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.2236 | 157 | ✅ | 27/4/27 | accept | fitness_better |
| 1 | `g1_t16_b1_d1` | ✅ | ✅ | ✅ 0.9990 | 0.5230 | 0.3879 | 54 | ✅ | 49/0/9 | accept | fitness_better |
| 2 | `g1_t16_b3_d0` | ✅ | ✅ | ✅ 0.9994 | 0.5374 | 0.2907 | 86 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 3 | `g1_t8_b8_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5316 | 0.2117 | 162 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 4 | `g1_t1_b8_d0` | ✅ | ✅ | ✅ 0.9962 | 0.4885 | 0.2371 | 20 | ❌ | 9/38/11 | reject | aggregate_not_better |
| 5 | `g1_t3_b0_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 6 | `g1_t3_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5431 | 0.1988 | 200 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 7 | `g1_t8_b2_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5158 | 0.3155 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 8 | `g1_t16_b2_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5330 | 0.3339 | 72 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 9 | `g1_t6_b1_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 10 | `g1_t3_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 11 | `g1_t12_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5230 | 0.3879 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 12 | `g1_t3_b2_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5158 | 0.3155 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 13 | `g1_t4_b12_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 14 | `g1_t4_b1_d0` | ✅ | ✅ | ✅ 0.9997 | 0.5057 | 0.3707 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 15 | `g1_t2_b6_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5259 | 0.2328 | 117 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 16 | `g1_t8_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5431 | 0.1836 | 215 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 17 | `g1_t6_b6_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 18 | `g1_t1_b1_d1` | ✅ | ✅ | ✅ 0.9896 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 19 | `g1_t1_b0_d1` | ✅ | ✅ | ✅ 0.9896 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 20 | `g1_t4_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 21 | `g1_t12_b6_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5560 | 0.2434 | 125 | ❌ | 3/46/9 | reject | aggregate_not_better |
| 22 | `g1_t12_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.6322 | 0.1932 | 252 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 23 | `g1_t2_b3_d1` | ✅ | ✅ | ✅ 1.0000 | 0.5057 | 0.3707 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 24 | `g1_t12_b1_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5230 | 0.3879 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 25 | `g1_t8_b4_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5259 | 0.2541 | 110 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 26 | `g1_t16_b4_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 27 | `g1_t8_b3_d0` | ✅ | ✅ | ✅ 0.9996 | 0.5201 | 0.2740 | 86 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 28 | `g1_t2_b2_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5158 | 0.3155 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 29 | `g1_t0_b12_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5876 | 0.2182 | 187 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 30 | `g1_t4_b0_d0` | ✅ | ✅ | ✅ 0.9999 | 0.5431 | 0.1877 | 205 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 31 | `g1_t16_b6_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 32 | `g1_t16_b0_d1` | ✅ | ✅ | ✅ 0.9998 | 0.5230 | 0.3879 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 33 | `g1_t8_b8_d1` | ✅ | ✅ | ✅ 0.9999 | 0.5057 | 0.3707 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 34 | `g1_t12_b8_d0` | ✅ | ✅ | ✅ 0.9998 | 0.5747 | 0.2357 | 167 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 35 | `g1_t1_b3_d1` | ✅ | ✅ | ✅ 0.9893 | 0.4626 | 0.3362 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 36 | `g1_t1_b6_d0` | ✅ | ✅ | ✅ 0.9957 | 0.4828 | 0.2393 | 19 | ❌ | 9/38/11 | reject | aggregate_not_better |
| 37 | `g1_t0_b2_d0` | ✅ | ✅ | ✅ 0.9993 | 0.5330 | 0.3339 | 72 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 38 | `g1_t0_b1_d0` | ✅ | ✅ | ✅ 0.9991 | 0.5230 | 0.3879 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 39 | `g1_t2_b4_d1` | ✅ | ✅ | ✅ 1.0000 | 0.5057 | 0.3707 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |

