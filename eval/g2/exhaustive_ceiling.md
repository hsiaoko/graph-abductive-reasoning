# 选择循环（proposer = exhaustive）

- 起始现役：`g1_t0_b0_d0`　最终现役：`g1_t0_b1_d0`
- 提议 143 个候选，接受 **4** 个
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
| 0 | `g1_t1_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5000 | 0.5000 | 24 | ✅ | 52/6/0 | accept | fitness_better |
| 1 | `g1_t2_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5431 | 0.5431 | 198 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 2 | `g1_t3_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5431 | 0.5431 | 200 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 3 | `g1_t4_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5431 | 0.5431 | 205 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 4 | `g1_t6_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5431 | 0.5431 | 210 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 5 | `g1_t8_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5431 | 0.5431 | 215 | ❌ | 5/53/0 | reject | aggregate_not_better |
| 6 | `g1_t12_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.6322 | 0.6322 | 252 | ❌ | 6/52/0 | reject | aggregate_not_better |
| 7 | `g1_t16_b0_d0` | ✅ | ✅ | ⚠ 未实现 | 0.6322 | 0.6322 | 258 | ❌ | 6/52/0 | reject | aggregate_not_better |
| 8 | `g1_t0_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ✅ | 38/20/0 | accept | fitness_better |
| 9 | `g1_t1_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.4626 | 10 | ❌ | 52/6/0 | reject | aggregate_not_better |
| 10 | `g1_t2_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 166 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 11 | `g1_t3_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 167 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 12 | `g1_t4_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 169 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 13 | `g1_t6_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 171 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 14 | `g1_t8_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 174 | ❌ | 24/1/33 | reject | aggregate_not_better |
| 15 | `g1_t12_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 185 | ✅ | 25/0/33 | accept | fitness_better |
| 16 | `g1_t16_b0_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/25/33 | reject | aggregate_not_better |
| 17 | `g1_t0_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 54 | ✅ | 49/0/9 | accept | fitness_better |
| 18 | `g1_t1_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.4626 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 19 | `g1_t2_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 20 | `g1_t3_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 21 | `g1_t4_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 22 | `g1_t6_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 23 | `g1_t8_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 54 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 24 | `g1_t12_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 25 | `g1_t16_b1_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 26 | `g1_t0_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 27 | `g1_t1_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.4626 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 28 | `g1_t2_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 29 | `g1_t3_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 30 | `g1_t4_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 31 | `g1_t6_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 53 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 32 | `g1_t8_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 54 | ❌ | 0/1/57 | reject | aggregate_not_better |
| 33 | `g1_t12_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 34 | `g1_t16_b1_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 54 | ❌ | 0/0/58 | reject | aggregate_not_better |
| 35 | `g1_t0_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5330 | 0.5330 | 72 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 36 | `g1_t1_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.4727 | 0.4727 | 13 | ❌ | 10/37/11 | reject | aggregate_not_better |
| 37 | `g1_t2_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5158 | 0.5158 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 38 | `g1_t3_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5158 | 0.5158 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 39 | `g1_t4_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5158 | 0.5158 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 40 | `g1_t6_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5158 | 0.5158 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 41 | `g1_t8_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5158 | 0.5158 | 72 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 42 | `g1_t12_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5330 | 0.5330 | 72 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 43 | `g1_t16_b2_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5330 | 0.5330 | 72 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 44 | `g1_t0_b2_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 45 | `g1_t1_b2_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.4626 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 46 | `g1_t2_b2_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 47 | `g1_t3_b2_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 48 | `g1_t4_b2_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 49 | `g1_t6_b2_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 50 | `g1_t8_b2_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 51 | `g1_t12_b2_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 52 | `g1_t16_b2_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 53 | `g1_t0_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5374 | 0.5374 | 86 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 54 | `g1_t1_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.4770 | 0.4770 | 15 | ❌ | 10/37/11 | reject | aggregate_not_better |
| 55 | `g1_t2_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5201 | 0.5201 | 85 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 56 | `g1_t3_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5201 | 0.5201 | 85 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 57 | `g1_t4_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5201 | 0.5201 | 85 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 58 | `g1_t6_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5201 | 0.5201 | 86 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 59 | `g1_t8_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5201 | 0.5201 | 86 | ❌ | 1/48/9 | reject | aggregate_not_better |
| 60 | `g1_t12_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5374 | 0.5374 | 86 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 61 | `g1_t16_b3_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5374 | 0.5374 | 86 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 62 | `g1_t0_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 63 | `g1_t1_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.4626 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 64 | `g1_t2_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 65 | `g1_t3_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 66 | `g1_t4_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 67 | `g1_t6_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 68 | `g1_t8_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 69 | `g1_t12_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 70 | `g1_t16_b3_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 71 | `g1_t0_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5560 | 0.5560 | 112 | ❌ | 7/42/9 | reject | aggregate_not_better |
| 72 | `g1_t1_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.4828 | 0.4828 | 17 | ❌ | 11/36/11 | reject | aggregate_not_better |
| 73 | `g1_t2_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 108 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 74 | `g1_t3_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 109 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 75 | `g1_t4_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 110 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 76 | `g1_t6_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 110 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 77 | `g1_t8_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 110 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 78 | `g1_t12_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5560 | 0.5560 | 112 | ❌ | 7/42/9 | reject | aggregate_not_better |
| 79 | `g1_t16_b4_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5560 | 0.5560 | 112 | ❌ | 7/42/9 | reject | aggregate_not_better |
| 80 | `g1_t0_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 81 | `g1_t1_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.4626 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 82 | `g1_t2_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 83 | `g1_t3_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 84 | `g1_t4_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 85 | `g1_t6_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 86 | `g1_t8_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 87 | `g1_t12_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 88 | `g1_t16_b4_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 89 | `g1_t0_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5560 | 0.5560 | 125 | ❌ | 3/46/9 | reject | aggregate_not_better |
| 90 | `g1_t1_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.4828 | 0.4828 | 19 | ❌ | 9/38/11 | reject | aggregate_not_better |
| 91 | `g1_t2_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 117 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 92 | `g1_t3_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 118 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 93 | `g1_t4_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 120 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 94 | `g1_t6_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 120 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 95 | `g1_t8_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5259 | 0.5259 | 121 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 96 | `g1_t12_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5560 | 0.5560 | 125 | ❌ | 3/46/9 | reject | aggregate_not_better |
| 97 | `g1_t16_b6_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5560 | 0.5560 | 125 | ❌ | 3/46/9 | reject | aggregate_not_better |
| 98 | `g1_t0_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 99 | `g1_t1_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.4626 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 100 | `g1_t2_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 101 | `g1_t3_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 102 | `g1_t4_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 103 | `g1_t6_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 104 | `g1_t8_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 105 | `g1_t12_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 106 | `g1_t16_b6_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 107 | `g1_t0_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5747 | 0.5747 | 167 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 108 | `g1_t1_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.4885 | 0.4885 | 20 | ❌ | 9/38/11 | reject | aggregate_not_better |
| 109 | `g1_t2_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 157 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 110 | `g1_t3_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 158 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 111 | `g1_t4_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 160 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 112 | `g1_t6_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 161 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 113 | `g1_t8_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 162 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 114 | `g1_t12_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5747 | 0.5747 | 167 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 115 | `g1_t16_b8_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5747 | 0.5747 | 167 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 116 | `g1_t0_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 117 | `g1_t1_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.4626 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 118 | `g1_t2_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 119 | `g1_t3_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 120 | `g1_t4_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 121 | `g1_t6_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 122 | `g1_t8_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 123 | `g1_t12_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 124 | `g1_t16_b8_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 125 | `g1_t0_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5876 | 0.5876 | 187 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 126 | `g1_t1_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.4885 | 0.4885 | 22 | ❌ | 9/38/11 | reject | aggregate_not_better |
| 127 | `g1_t2_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 172 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 128 | `g1_t3_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 173 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 129 | `g1_t4_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 175 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 130 | `g1_t6_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 176 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 131 | `g1_t8_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5316 | 0.5316 | 177 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 132 | `g1_t12_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5876 | 0.5876 | 186 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 133 | `g1_t16_b12_d0` | ✅ | ✅ | ⚠ 未实现 | 0.5876 | 0.5876 | 187 | ❌ | 2/47/9 | reject | aggregate_not_better |
| 134 | `g1_t0_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 135 | `g1_t1_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.4626 | 0.4626 | 10 | ❌ | 9/6/43 | reject | aggregate_not_better |
| 136 | `g1_t2_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 166 | ❌ | 0/44/14 | reject | aggregate_not_better |
| 137 | `g1_t3_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 167 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 138 | `g1_t4_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 169 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 139 | `g1_t6_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 171 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 140 | `g1_t8_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5057 | 0.5057 | 174 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 141 | `g1_t12_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 185 | ❌ | 0/49/9 | reject | aggregate_not_better |
| 142 | `g1_t16_b12_d1` | ✅ | ✅ | ⚠ 未实现 | 0.5230 | 0.5230 | 189 | ❌ | 0/49/9 | reject | aggregate_not_better |

