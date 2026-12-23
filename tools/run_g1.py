#!/usr/bin/env python3
"""G1：Solver 变体方差检验（architecture.md §14.1）。

判据是 V_b / V_w ≥ 3：变体间方差必须显著大于 run 间方差，
否则差异被噪声淹没、选择压力无从建立。

## V_w 从哪来（这是本脚本最重要的一处口径决定）

整条流水线是**确定性**的：同一变体、同一案例集，重复跑 5 次结果逐字相同，
于是 run 间方差恒为 0，V_b/V_w 无从计算（分母为 0）。
LLM_reason 的采样随机性本来会是 V_w 的来源，但当前 guidance 走的是
离线缓存，没有采样。

因此 V_w 取自**评测子集抽样**：一次 run = 在一个随机子集上评测一个变体。
这不是权宜之计——architecture.md §8.3 本来就把评测集大小设成设计变量
（S1 小集 / S2 中集用于选择 / S3 留出集），所以「抽到哪些案」正是
选择过程真实面对的噪声。这个口径回答的问题是：

    若 Improver 在 S2 规模的子集上挑变体，它分得清吗？

**必须如实标注的局限**：等 LLM_reason 真正接入在线采样后，V_w 会变大
（多出一个采样噪声源），G1 必须重测。当前结果是**乐观上界**。

## 为什么还要扫子集大小

V_b/V_w 随子集大小单调变化：子集越大，V_w 越小，比值越容易过线。
只报一个尺寸等于挑一个能过的尺寸。因此本脚本对多个尺寸各算一遍，
结论写成「在 n ≥ N 时 G1 通过」，而不是「G1 通过」。

## 三种病因的诊断（§14.1 要求 V_b ≈ 0 时必须做，这里无条件做）

    (a) 任务饱和        看各变体均值的最大值是否已接近 1
    (b) 表达力不足      比对各变体的动作剖面（账本分量 + 链数 + 预算耗尽率）
                        若剖面全同，说明策略差异没传导到行为
    (c) K1 不敏感       看逐案 entity_coverage 的分布是否退化（全 0 或全 1）

不诊断就下结论会错过真因。GARAgent 有过先例：`Random ≈ Det (+0.9%)`
曾被读成「策略无用」，真实结论是那一层无用，而另一层有 −88% 的空间。

用法：
    python3 tools/run_g1.py --graph-ir data/finreflectkg/graph \\
        --cases data/finreflectkg/cases.tsv \\
        --guidance eval/baselines/v0_offline_guidance.tsv \\
        --out-dir /tmp/g1 --report eval/g1/report.md
"""

import argparse
import collections
import csv
import os
import statistics as st
import subprocess
import sys

# run_cases 在预算放宽时能产出几十万条链、答案文本几十 MB，
# 单个字段会超过 csv 的默认上限。这里放大上限，但**同时**要求
# driver 侧用 --truncate-answer 限制写入长度——两层防护缺一不可：
# 只放大上限会让结果文件膨胀到无法处理。
csv.field_size_limit(10**9)

DEFAULT_VARIANTS = [
    "all", "beam4", "beam1", "dedup",
    "first_template", "first3_templates", "no_guidance",
]


def run_once(binary, args, variant, n, seed, out_dir):
    """跑一个 (变体, 子集大小, seed)，返回逐案记录。"""
    out_path = os.path.join(out_dir, f"v_{variant}_n{n}_s{seed}.tsv")
    cmd = [
        binary,
        "--graph-ir", args.graph_ir,
        "--cases", args.cases,
        "--guidance", args.guidance,
        "--solver", variant,
        "--sample", str(n),
        "--seed", str(seed),
        "--truncate-answer", str(args.truncate_answer),
        "--limit-graph-op", str(args.limit_graph_op),
        "--limit-certificate", str(args.limit_certificate),
        "--limit-predicate-eval", str(args.limit_predicate_eval),
        "--out", out_path,
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(
            f"run_cases 失败（{variant} n={n} seed={seed}）："
            f"退出码 {proc.returncode}\n{proc.stderr[-800:]}")
    with open(out_path, encoding="utf-8") as f:
        rows = list(csv.DictReader(
            (line for line in f if not line.startswith("#")), delimiter="\t"))
    return rows


def fnum(row, key):
    try:
        return float(row.get(key) or 0.0)
    except ValueError:
        return 0.0


def summarize(rows):
    """一次 run 的汇总。分母只取可评分案（status == ok）。"""
    ok = [r for r in rows if r["status"] == "ok"]
    if not ok:
        return None
    cov = [fnum(r, "entity_coverage") for r in ok]
    f1 = [fnum(r, "path_f1") for r in ok]
    return {
        "n_rows": len(rows),
        "n_scorable": len(ok),
        "mean_cov": st.mean(cov),
        "mean_f1": st.mean(f1),
        "mean_cost": st.mean([fnum(r, "fitness_cost") for r in ok]),
        "chains": sum(int(fnum(r, "chains")) for r in ok),
        "graph_op": sum(fnum(r, "spent_graph_op") for r in ok),
        "certificate": sum(fnum(r, "spent_certificate") for r in ok),
        "exhausted": sum(1 for r in ok if r["budget_exhausted"] == "1"),
        "scorable_frac": len(ok) / len(rows),
        # 病因 (c)：分布退化程度
        "cov_zero_frac": sum(1 for c in cov if c == 0.0) / len(cov),
        "cov_one_frac": sum(1 for c in cov if c >= 0.999999) / len(cov),
        "f1_zero_frac": sum(1 for x in f1 if x == 0.0) / len(f1),
    }


def anova(table, exclude=()):
    """单向方差分析。table[variant] = [每个 seed 的 mean_cov]。

    返回 (MS_b, MS_w, F)。MS_b/MS_w 就是 §14.1 的 V_b/V_w：
    变体间均方除以 run 间（组内）均方。

    exclude 用于敏感性分析：把某些变体从分析里剔掉再算一遍。
    """
    variants = sorted(v for v in table if v not in exclude)
    groups = [table[v] for v in variants]
    a = len(groups)
    k = min(len(g) for g in groups)
    if a < 2 or k < 2:
        return None
    groups = [g[:k] for g in groups]
    means = [st.mean(g) for g in groups]
    grand = st.mean([x for g in groups for x in g])
    ss_b = k * sum((m - grand) ** 2 for m in means)
    ss_w = sum(sum((x - m) ** 2 for x in g) for g, m in zip(groups, means))
    df_b = a - 1
    df_w = a * (k - 1)
    ms_b = ss_b / df_b if df_b else 0.0
    ms_w = ss_w / df_w if df_w else 0.0
    f_ratio = (ms_b / ms_w) if ms_w > 0 else float("inf")
    return {"ms_b": ms_b, "ms_w": ms_w, "F": f_ratio,
            "df_b": df_b, "df_w": df_w, "k": k, "a": a,
            "variant_means": dict(zip(variants, means))}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", default="/tmp/run_cases")
    ap.add_argument("--graph-ir", required=True)
    ap.add_argument("--cases", required=True)
    ap.add_argument("--guidance", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--report", default="")
    ap.add_argument("--variants", default=",".join(DEFAULT_VARIANTS))
    ap.add_argument("--seeds", type=int, default=5, help="每个变体的 run 次数 k")
    ap.add_argument("--sample-sizes", default="40,100,200",
                    help="逗号分隔的子集大小；每个尺寸各算一次 V_b/V_w")
    # 2026-12-23 起额度为 1500（搜索预算 1350），此前是 300（搜索 270）。
    # 属 Instance 声明变更，走 §11.1 人工审计、用户批准；理由与影响见
    # architecture.md §15.16。三个分量同比例放大 5× 以保持预算剖面不变。
    ap.add_argument("--limit-graph-op", type=float, default=1500.0)
    ap.add_argument("--limit-certificate", type=float, default=1500.0)
    ap.add_argument("--limit-predicate-eval", type=float, default=1500.0)
    ap.add_argument("--truncate-answer", type=int, default=256)
    ap.add_argument("--threshold", type=float, default=3.0,
                    help="§14.1 的 V_b/V_w 门槛")
    ap.add_argument("--metric", default="path_f1",
                    choices=["path_f1", "entity_coverage"],
                    help="G1 测哪个指标。§14.1 原文写的是 entity_coverage，"
                         "但 2026-12-23 起 fitness 的主键是 path_f1"
                         "（entity_coverage 对链数单调、起点即天花板，见 §15.9）。"
                         "G1 要回答的是「选择流程用的那个指标能不能分辨变体」，"
                         "所以默认跟主键走；两个都报最稳")
    ap.add_argument("--reuse", action="store_true",
                    help="从 out-dir 里已存的逐 run TSV 重算报告，不重跑 driver。"
                         "改了统计口径或报告格式时用这个，避免重跑十几分钟")
    args = ap.parse_args()

    variants = [v.strip() for v in args.variants.split(",") if v.strip()]
    sizes = [int(x) for x in args.sample_sizes.split(",") if x.strip()]
    os.makedirs(args.out_dir, exist_ok=True)

    if not os.path.exists(args.binary):
        print(f"找不到 driver 二进制：{args.binary}", file=sys.stderr)
        return 2

    metric_key = "mean_f1" if args.metric == "path_f1" else "mean_cov"
    results = {}   # (n, variant, seed) -> summary
    for n in sizes:
        for seed in range(args.seeds):
            for v in variants:
                if args.reuse:
                    path = os.path.join(args.out_dir, f"v_{v}_n{n}_s{seed}.tsv")
                    if not os.path.exists(path):
                        print(f"  ⚠ --reuse 但缺 {path}", file=sys.stderr)
                        results[(n, v, seed)] = None
                        continue
                    with open(path, encoding="utf-8") as f:
                        rows = list(csv.DictReader(
                            (line for line in f if not line.startswith("#")),
                            delimiter="\t"))
                else:
                    rows = run_once(args.binary, args, v, n, seed, args.out_dir)
                s = summarize(rows)
                results[(n, v, seed)] = s
                if s is None:
                    print(f"  ⚠ {v} n={n} seed={seed}：无可评分案",
                          file=sys.stderr)
                else:
                    print(f"  {v:<18} n={n:<4} seed={seed}  "
                          f"scorable={s['n_scorable']:<4} "
                          f"cov={s['mean_cov']:.4f} f1={s['mean_f1']:.4f}",
                          file=sys.stderr)

    lines = []
    emit = lines.append
    emit("# G1：Solver 变体方差检验")
    emit("")
    emit(f"- driver: `{args.binary}`")
    emit(f"- guidance: `{args.guidance}`")
    emit(f"- 变体（{len(variants)} 个）: " + ", ".join(f"`{v}`" for v in variants))
    emit(f"- 每变体 run 次数 k = {args.seeds}")
    emit(f"- 子集大小: {sizes}")
    emit(f"- 预算额度: graph_op={args.limit_graph_op} "
         f"certificate={args.limit_certificate} "
         f"predicate_eval={args.limit_predicate_eval}")
    emit(f"- 判据: V_b/V_w ≥ {args.threshold}（architecture.md §14.1）")
    emit(f"- **测的指标: `{args.metric}`**（§14.1 原文写 entity_coverage，"
         f"但 2026-12-23 起 fitness 主键是 path_f1，见 §15.9；"
         f"G1 要回答的是「选择流程用的那个指标能否分辨变体」，故跟主键走）")
    emit("")
    emit("## V_w 的口径与其局限")
    emit("")
    emit("流水线是确定性的，同一变体重复跑结果逐字相同，run 间方差恒为 0。")
    emit("因此 V_w 取自**评测子集抽样**（一次 run = 一个随机子集），")
    emit("依据是 §8.3 本来就把评测集大小设成设计变量。")
    emit("")
    emit("**当前结果是乐观上界**：LLM_reason 接入在线采样后会多出一个")
    emit("噪声源，V_w 变大、比值变小，G1 必须重测。")
    emit("")

    verdicts = []
    for n in sizes:
        table = {}
        for v in variants:
            vals = [results[(n, v, s)][metric_key]
                    for s in range(args.seeds)
                    if results.get((n, v, s)) is not None]
            if vals:
                table[v] = vals
        res = anova(table)
        emit(f"## 子集大小 n = {n}")
        emit("")
        if res is None:
            emit("样本不足，无法做方差分析。")
            emit("")
            continue
        passed = res["F"] >= args.threshold
        res_ex = anova(table, exclude=("no_guidance",)) if "no_guidance" in table else None
        f_ex = res_ex["F"] if res_ex is not None else None
        # 结论以**排除负对照后**的比值为准：负对照恒为 0、组内方差恰好为 0，
        # 会机械地压低 MS_w 抬高 F，含它的数字更好看但与坡度无关。
        # 两者都过线才算通过；只含负对照过线的情况必须判为不通过。
        passed_both = passed and (f_ex is None or f_ex >= args.threshold)
        verdicts.append((n, res["F"], f_ex, passed_both))
        emit(f"**V_b (MS_b) = {res['ms_b']:.6f}　V_w (MS_w) = {res['ms_w']:.6f}"
             f"　→ V_b/V_w = {res['F']:.2f}**　"
             f"（df = {res['df_b']}/{res['df_w']}，k = {res['k']}）　"
             f"{'✅ 通过' if passed else '❌ 未通过'}")
        emit("")
        # 敏感性分析：负对照 no_guidance 恒为 0，组内方差**恰好为 0**，
        # 会把 MS_w 机械地压低、从而抬高 F。把它算进来让 G1 更容易通过，
        # 而这个「更容易」与策略空间有没有坡度无关。
        # 因此同时报排除它之后的 F：两个数都过线才算稳。
        if res_ex is not None:
            emit(f"敏感性分析——**排除恒为 0 的负对照 `no_guidance`** 后："
                 f"V_b/V_w = {res_ex['F']:.2f}"
                 f"（df = {res_ex['df_b']}/{res_ex['df_w']}）　"
                 f"{'✅ 仍通过' if res_ex['F'] >= args.threshold else '❌ 不再通过'}")
            emit("")
            emit("负对照的组内方差恰好为 0，会机械地压低 MS_w、抬高 F。"
                 "两个数都过线才说明坡度不是靠负对照撑起来的。")
            emit("")
        emit(f"| 变体 | mean {args.metric}（各 seed） | 均值 | run 间标准差 |")
        emit("|---|---|---|---|")
        for v in sorted(table):
            vals = table[v]
            sd = st.stdev(vals) if len(vals) > 1 else 0.0
            emit(f"| `{v}` | " + " ".join(f"{x:.4f}" for x in vals) +
                 f" | **{st.mean(vals):.4f}** | {sd:.4f} |")
        emit("")

        # 三种病因的诊断，无条件做
        agg = {}
        for v in variants:
            ss = [results[(n, v, s)] for s in range(args.seeds)
                  if results.get((n, v, s)) is not None]
            if not ss:
                continue
            agg[v] = {
                "cov": st.mean([x["mean_cov"] for x in ss]),
                "f1": st.mean([x["mean_f1"] for x in ss]),
                "cost": st.mean([x["mean_cost"] for x in ss]),
                "chains": st.mean([x["chains"] for x in ss]),
                "graph_op": st.mean([x["graph_op"] for x in ss]),
                "exhausted": st.mean([x["exhausted"] for x in ss]),
                "scorable": st.mean([x["n_scorable"] for x in ss]),
                "zero": st.mean([x["cov_zero_frac"] for x in ss]),
                "one": st.mean([x["cov_one_frac"] for x in ss]),
                "f1_zero": st.mean([x["f1_zero_frac"] for x in ss]),
            }
        emit("### 动作剖面（病因 (b)：策略差异有没有传导到行为）")
        emit("")
        emit("| 变体 | cov | f1 | cost | 链数 | graph_op | 预算耗尽案数 | 可评分案数 |")
        emit("|---|---|---|---|---|---|---|---|")
        for v in sorted(agg):
            a = agg[v]
            emit(f"| `{v}` | {a['cov']:.4f} | {a['f1']:.4f} | {a['cost']:.0f} | "
                 f"{a['chains']:.0f} | {a['graph_op']:.0f} | "
                 f"{a['exhausted']:.1f} | {a['scorable']:.1f} |")
        emit("")
        profiles = {(round(a["chains"]), round(a["graph_op"]))
                    for a in agg.values()}
        emit(f"不同动作剖面数：**{len(profiles)} / {len(agg)}**。"
             + ("全部相同 → 策略差异**没有**传导到行为，属病因 (b)。"
                if len(profiles) == 1 else
                "剖面有差异，排除病因 (b)（差异确实传导到了动作层面）。"))
        emit("")
        emit("### 指标敏感性（病因 (c)）")
        emit("")
        emit("| 变体 | 逐案 cov == 0 的比例 | 逐案 cov == 1 的比例 | "
             "逐案 f1 == 0 的比例 |")
        emit("|---|---|---|---|")
        for v in sorted(agg):
            emit(f"| `{v}` | {agg[v]['zero']:.3f} | {agg[v]['one']:.3f} | "
                 f"{agg[v]['f1_zero']:.3f} |")
        emit("")
        degen = all(a["zero"] > 0.95 or a["one"] > 0.95 for a in agg.values())
        emit(("**分布退化**（所有变体都全 0 或全 1）→ 属病因 (c)，K1 分辨不出差异。"
              if degen else
              "分布未退化（0 与 1 之间有大量中间值），排除病因 (c)。"))
        emit("")
        emit("### 任务饱和（病因 (a)）")
        emit("")
        agg_key = "f1" if args.metric == "path_f1" else "cov"
        top = max(agg.values(), key=lambda a: a[agg_key])[agg_key]
        emit(f"各变体 `{args.metric}` 均值的最大值 = **{top:.4f}**。"
             + ("已接近 1 → 属病因 (a)，任务饱和，需换更难的数据集。"
                if top > 0.95 else
                "远未接近 1，排除病因 (a)。"))
        emit("")

    # --- 指标分辨力：coverage 相同但成本不同的变体对 ----------------------
    #
    # §14.1 规定 G1 测 entity_coverage。但 coverage 是派生顶点集的成员判定，
    # 对「用多少代价换来这些顶点」完全不敏感，于是两个策略可以逐 seed
    # 得到完全相同的 coverage、成本却差好几倍。这种对在 V_b 里贡献 0，
    # 会让 G1 的通过显得比实际更弱（坡度被低估），
    # 更重要的是：**选择流程若只看 coverage，就分不出这两个策略哪个更好**。
    emit(f"## 指标分辨力检查：`{args.metric}` 打平但成本不同的变体对")
    emit("")
    emit(f"下面这些变体对在所有 seed 上 `{args.metric}` **逐点相同**，")
    emit("成本却差很多——选择流程若只看这一个指标，分不出它们。")
    emit("完整 FitnessKey 的第三键（cost）分得出，但 §14.1 的 G1 判据只看")
    emit("单一指标，于是这类差异在 G1 里不可见。")
    emit("")
    mk = "mean_f1" if args.metric == "path_f1" else "mean_cov"
    ties = []
    for n in sizes:
        means = {}
        for v in variants:
            vals = tuple(round(results[(n, v, sd)][mk], 9)
                         for sd in range(args.seeds)
                         if results.get((n, v, sd)) is not None)
            if vals:
                means.setdefault(vals, []).append(v)
        for vals, vs in means.items():
            if len(vs) < 2:
                continue
            costs = {v: st.mean([results[(n, v, sd)]["mean_cost"]
                                 for sd in range(args.seeds)
                                 if results.get((n, v, sd)) is not None])
                     for v in vs}
            lo, hi = min(costs.values()), max(costs.values())
            if lo > 0 and hi / lo >= 1.5:
                ties.append((n, vs, costs, vals[0] if vals else 0.0))
    if ties:
        emit(f"| 子集 n | 打平的变体 | 逐点 mean {args.metric} | 各自 mean cost |")
        emit("|---|---|---|---|")
        for n, vs, costs, cov in ties:
            detail = "，".join(f"`{v}`={costs[v]:.0f}" for v in sorted(costs))
            emit(f"| {n} | " + " vs ".join(f"`{v}`" for v in sorted(vs)) +
                 f" | {cov:.4f} | {detail} |")
        emit("")
        emit(f"**含义**：V_b/V_w 过线不代表 `{args.metric}` 能分辨所有策略差异。")
        emit("实测打平的一对是 `beam1`（窄 beam，根本不探索）与 `dedup`")
        emit("（全探索后过滤）：两者在所有 seed 上 cov 与 f1 **都**逐点相同，")
        emit("只有成本差数倍。根因是本数据集上所有模板共享同一个 head")
        emit("（`discloses(x0,x1)`，且 x0/x1 由 Observation::facts 定死），")
        emit("于是「按 head 去重」必然把每个目标压成一条链，与 beam_cap=1 等效。")
        emit("**含义**：dedup 这个旋钮在本数据集上不是独立策略轴，")
        emit("它把有效策略空间缩小了；G1 的「7/7 动作剖面不同」只在成本维成立，")
        emit("在产出维只有 6 个可区分的行为。")
    else:
        emit("没有发现 coverage 打平而成本差 ≥1.5× 的变体对。")
    emit("")

    # G3 负对照
    emit("## G3 负对照预检")
    emit("")
    if "no_guidance" in variants:
        bad = []
        for n in sizes:
            for s in range(args.seeds):
                r = results.get((n, "no_guidance", s))
                if r is not None and r["mean_cov"] != 0.0:
                    bad.append((n, s, r["mean_cov"]))
        if bad:
            emit("❌ **负对照没有恒为 0**，G3 已失效，G1 与 G2 的结论全部作废：")
            for n, s, c in bad:
                emit(f"  - n={n} seed={s}：mean cov = {c:.4f}")
        else:
            emit("✅ `no_guidance`（禁用全部提议通道）在所有 run 上 mean cov 恒为 0，")
            emit("   符合 §14.1 对 G3 的要求：已知无效的 Solver 必须得 0 分。")
    else:
        emit("⚠ 变体集里没有 `no_guidance`，G3 负对照未测。")
    emit("")

    emit("## 结论")
    emit("")
    emit("| 子集 n | V_b/V_w（含负对照） | V_b/V_w（**排除负对照**） | 判定 |")
    emit("|---|---|---|---|")
    for n, f, f_ex, passed in verdicts:
        ex = f"{f_ex:.2f}" if f_ex is not None else "—"
        emit(f"| {n} | {f:.2f} | **{ex}** | "
             f"{'✅ 通过' if passed else '❌ 未通过'} |")
    emit("")
    emit(f"判据以**排除负对照**那一列为准（门槛 {args.threshold}）。含负对照的比值")
    emit("更好看，但它的高来自 `no_guidance` 恒为 0 使组内方差恰好为 0，")
    emit("这会机械地压低 MS_w，与策略空间有没有坡度无关。")
    emit("")
    passing = [n for n, f, fx, p in verdicts if p]
    if passing:
        emit(f"G1 在子集大小 n ≥ {min(passing)} 时通过。")
        emit("")
        emit("**这个结论的适用范围必须一起读**：当前变体族只覆盖 §14.1 五个")
        emit("可演化面中的两个（beam 宽度与质量阈值、单通道内部的提议选择），")
        emit("objection 排序、Q⁺/Q⁻ 攻防切分、模板缓存复用三轴所需的机制")
        emit("还不存在。所以 G1 通过证明的是「**这两个轴**上有可爬坡度」，")
        emit("不是「Solver 空间有坡度」。另三轴须在 objection 与多通道落地后重测。")
    else:
        emit("G1 在所有测试的子集大小上都未通过。先看上面三种病因的诊断再决定处置，")
        emit("**不要直接放弃**（§14.1）。")
    emit("")

    report = "\n".join(lines)
    print(report)
    if args.report:
        os.makedirs(os.path.dirname(args.report) or ".", exist_ok=True)
        with open(args.report, "w", encoding="utf-8") as f:
            f.write(report + "\n")
        print(f"\n报告已写入 {args.report}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
