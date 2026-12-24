# 自适应过拟合测量（2026-12-24）

## 为什么做这个

谱系 9 代的每一个 accept/reject 判定都在**同一份 val 样本**上做出
（`--sample 100 --seed 3`，51 案可评分）。同一份数据被反复用于选择时，
val 分数会被系统性高估——这就是 adaptive overfitting。
`architecture.md` §8.1 第 6 条与 §8.3 的 S3 本来就设计了
「test 池全程只评一次、对 proposer 不可见」，但**从未执行过**。

多跳方向在 §15.23 被判定为信息结构墙（再演化也突破不了 recall 天花板）之后，
这一步成了当前最该补的证据：**前面各代报告的增益到底是不是真的**。

## 方法

把谱系起点 `gen0` 与现役冠军 `gen5` 都在**全部 555 案**上各跑一次
（额度 graph_op/predicate_eval/certificate 各 1500、搜索 1350、`--truncate-answer 64`、
两侧 vtable 匹配的新鲜 -O2 构建），再按 `case_id` 切成两个**不相交**的池：

| 池 | 案数 | 可评分 | 是否参与过选择 |
|---|---|---|---|
| **val** | 100（seed 3 抽中） | 51 | 是——9 代全部判定都基于它 |
| **test** | 455（其余） | 249 | **否**——从未参与任何选择决策 |

seed 11 只在 gen4/gen5 的记录里用于「报稳定性」，两代记录都明确写了不参与选择，
故不属于选择集；本测量也不使用它，test 池是干净的。

test 池比 val 大近 5 倍（估计更精），且**更难**：6 个零链案、6 个预算耗尽案，
而 val 是 0 和 0。

## 结果

### 一、gen5 的绝对分数在留出集上几乎不变

| 指标 | val（选择用） | test（留出） | 差（test − val） |
|---|---|---|---|
| path_f1 | 0.4706 | 0.4675 | **−0.0031（−0.7%）** |
| path_recall | 0.4510 | 0.4391 | −0.0119 |
| path_precision | 0.5000 | 0.5100 | +0.0100 |
| entity_coverage | 0.6422 | 0.6262 | −0.0160 |
| mean fitness_cost | 202.08 | **167.57** | **−34.51（留出集更便宜）** |
| 零链案 / 预算耗尽案 | 0 / 0 | 6 / 6 | test 更难 |

### 二、gen0 → gen5 的增益：val 只比 test 高 0.035 f1

| 指标 | val 上 gen0 | val 上 gen5 | **val 增益** | test 上 gen0 | test 上 gen5 | **test 增益** | 高估幅度 |
|---|---|---|---|---|---|---|---|
| path_f1 | 0.0902 | 0.4706 | **+0.3804** | 0.1219 | 0.4675 | **+0.3456** | **0.0348** |
| path_recall | 0.5752 | 0.4510 | −0.1242 | 0.6017 | 0.4391 | −0.1627 | 0.0385 |
| entity_coverage | 0.7255 | 0.6422 | −0.0833 | 0.7269 | 0.6262 | −0.1007 | 0.0174 |
| fitness_cost | 2262.45 | 202.08 | −2060.37 | 1957.61 | 167.57 | −1790.04 | — |

配对检验（fitness 字典序 path_f1 → entity_coverage → cost）：

| 池 | 案数 | gen5 胜 | gen5 负 | 平 | 胜率 |
|---|---|---|---|---|---|
| val（选择用） | 51 | 49 | 2 | 0 | 96.1% |
| **test（留出）** | 249 | **233** | **10** | 6 | **93.6%** |

## 结论

1. **过拟合幅度 = 0.0348 f1**（val 增益相对 test 高估约 **10%**）。
   留出集上的绝对增益仍有 **+0.3456 f1**、249 案里 **233 胜 / 10 负**。
   → **9 代同池选择没有把改进做成对 val 的拟合**，前面各代报告的增益是真实的。
2. gen5 的绝对分数在留出集上几乎不变（f1 −0.7%），cost 反而更低（−17%），
   而 test 池本身更难（有零链案与耗尽案、val 没有）。
3. **§15.9 的 fitness 改序在留出集上独立复验通过**：gen0 不去重、狂吐链，
   recall 0.6017 / coverage 0.7269 都**高于** gen5，但 precision 崩到使 f1 只有
   0.1219；gen5 反之。这个「coverage/recall 高但 f1 低」的退化解在 test 与 val
   两个池上形态完全一致——若主键仍是 entity_coverage，它在两个池上都会排第一。
   改序的依据不依赖于那 51 案。

## 纪律：test 池只评了这一次

把它用于任何后续选择（挑 gen10、调旋钮、比方案）就会把它变成第二个 val，
本报告的结论随之失效。要再做一次这样的核对，必须换一个**全新的**留出集
（另一个 seed 的抽样，或换数据集）。

## 复现

```bash
# 历史代的 solver.cc 没有 rsi_solver_abi 导出，而加载器现在会核对它（vtable 错位
# 会静默段错误，见 architecture.md §15.23 五）。scripts/build_lineage_solver.sh
# 把该导出追加到 /tmp 下的**源码副本**再编，入库的 solver.cc 不动——改它会让
# cache_key 里的 content_hash 与 manifest 对不上、破坏溯源。
for g in gen0 gen5; do
  scripts/build_lineage_solver.sh $g /tmp/${g}_lineage.so >/dev/null
  ./build/tools/run_cases --graph-ir data/finreflectkg/graph \
    --cases data/finreflectkg/cases.tsv \
    --guidance eval/baselines/g1_offline_guidance.tsv \
    --solver-so /tmp/${g}_lineage.so \
    --limit-graph-op 1500 --limit-predicate-eval 1500 --limit-certificate 1500 \
    --truncate-answer 64 --out /tmp/m_${g}.tsv
done
```

val 池的 100 个 case_id 取自 `eval/lineage/gen5/results.tsv` 的 `case_id` 列
（该文件就是 `--sample 100 --seed 3` 的产物）；test 池 = 全量 555 案减去这 100 案。
两池的聚合数字与配对胜负都在 `summary.json` 里，由上面的两份 TSV 直接算出。

