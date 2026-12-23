#!/usr/bin/env python3
"""G2 判定：随机变异对照（architecture.md §14.1）。

判据原文：「Improver 的最简版本用『随机变异 + 保留最优』，不调大模型。
若随机搜索在相同预算下能拿到 LLM 驱动 Improver 的大部分增益，
则『LLM 驱动的 Improver』没有存在理由，项目退化为超参搜索。」

这是 §14「平庸对照」第 (ii) 条的具体化，也是 RSI 论文最常见的拒稿理由，
必须早做而不是留到审稿阶段。

## 本脚本能判什么、不能判什么（必须一起读）

判据是一个**比较**：随机臂 vs LLM 臂。LLM 臂需要 LLM_author 产出真正的
Solver 代码，而它还不存在。因此本脚本只能给出比较的**一半**：

    随机臂拿到多少增益 / 策略空间的上限是多少

并据此判断 G2 当前**是否可判**。可判的前提是搜索空间大到随机搜索无法穷尽；
而当前空间只有 `space_size()` 个离散格点（Policy 的四个旋钮），
穷举臂能在可接受时间内跑完整个空间。这意味着：

  - 若随机臂接近上限 → 只能说「**这个空间**小到不需要 LLM」，
    不能说「LLM 驱动的 Improver 没有存在理由」。
    真实的 Solver 空间是「全部代码」，无界，与此不同。
  - 若随机臂远低于上限 → 说明连这么小的空间随机搜索都爬不动，
    那 LLM 臂大概率也爬不动，**这才是有意义的负面信号**。

把第一种情况当成「G2 通过、项目退化为超参搜索」是错的，
而它恰恰是最容易被误读的结论。

用法：
    python3 tools/analyze_g2.py --random /tmp/sel_rand/archive.json \
        --exhaustive /tmp/sel_exh/archive.json --start g1_t0_b0_d0 \
        --report eval/g2/report.md
"""

import argparse
import collections
import json
import os
import sys


# 当前主键。2026-12-23 从 mean_cov 换成 mean_f1（Kernel 版本升级，
# 理由与实测见 harness_api.h 的 FitnessKey 注释与 architecture.md §15.9）。
# 退化检查必须查**当前主键**，否则改了序还在查旧指标，
# 报告会说「有梯度」而实际选择用的是另一个键。
PRIMARY = "mean_f1"
PRIMARY_LABEL = "path_f1"


def agg_key(m):
    """从 archive 记录里的 metrics 取聚合 fitness 键。

    与 Kernel 的 FitnessKey 同序：**path_f1 降 → entity_coverage 降 → cost 升**。
    """
    return (m.get("mean_f1", 0.0), m.get("mean_cov", 0.0),
            m.get("mean_cost", 0.0))


def better(a, b):
    """a 是否严格优于 b（字典序）。返回 None 表示无法比较。"""
    if a is None or b is None:
        return None
    if a[0] != b[0]:
        return a[0] > b[0]
    if a[1] != b[1]:
        return a[1] > b[1]
    return a[2] < b[2]


def scored(archive):
    """只取真的评过的候选（有 metrics 的）。被闸门挡掉的没有分数。"""
    return [r for r in archive if r.get("metrics")]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--random", required=True, help="随机臂的 archive.json")
    ap.add_argument("--exhaustive", default="", help="穷举臂的 archive.json")
    ap.add_argument("--start", default="g1_t0_b0_d0", help="起始现役规范名")
    ap.add_argument("--report", default="")
    ap.add_argument("--space-size", type=int, default=0,
                    help="策略空间格点数；0 表示从穷举臂推")
    ap.add_argument("--llm-arm-results", default="",
                    help="LLM 臂（代码空间谱系）现役在**同一 val 池、同一 seed、"
                         "同一预算额度**下的评测结果 TSV。给了才能做 G2 判据"
                         "真正要求的那个比较")
    ap.add_argument("--llm-arm-label", default="LLM 臂现役",
                    help="上面那份结果对应的个体名，写进报告")
    ap.add_argument("--llm-arm-generations", type=int, default=0,
                    help="LLM 臂走到这一代花了几代")
    args = ap.parse_args()

    with open(args.random, encoding="utf-8") as f:
        rnd = json.load(f)
    exh = None
    if args.exhaustive and os.path.exists(args.exhaustive):
        with open(args.exhaustive, encoding="utf-8") as f:
            exh = json.load(f)

    rnd_scored = scored(rnd["archive"])
    if not rnd_scored:
        print("随机臂没有任何评过的候选", file=sys.stderr)
        return 1

    # 起始现役的分数：随机臂里第一条被评的候选是与它配对的，
    # 但 archive 不存现役分数，所以从「所有候选 + 起点」里取。
    # 起点本身在穷举臂里一定被评过（除非它就是起点而被跳过）。
    def read_inc(archive_path, name):
        """从 inc_<name>_*.tsv 读回现役自己的分数。

        archive.json 只记候选、不记现役，第一版因此算不出增益的分母基线。
        数据本来就在盘上（评测现役时写的那个文件），读回来比重跑十几分钟便宜。
        """
        import csv as _csv
        import glob as _glob
        d = os.path.dirname(archive_path)
        hits = _glob.glob(os.path.join(d, f"inc_{name}_*.tsv"))
        if not hits:
            return None
        _csv.field_size_limit(10 ** 9)
        with open(hits[0], encoding="utf-8") as fh:
            rows = [r for r in _csv.DictReader(
                (l for l in fh if not l.startswith("#")), delimiter="\t")
                if r.get("status") == "ok"]
        if not rows:
            return None
        f = lambda k: sum(float(r.get(k) or 0.0) for r in rows) / len(rows)
        # 分量序必须与 agg_key 一致：(path_f1, entity_coverage, cost)。
        # 这里曾按 (cov, f1, cost) 返回，于是「空间内主键最大值」报的是
        # coverage 的值（0.6322）而不是 f1 的（0.3879），
        # 退化检查因此得出完全相反的结论。
        return (f("path_f1"), f("entity_coverage"), f("fitness_cost"))

    start_key = None
    for path in (args.random, args.exhaustive):
        if not path or not os.path.exists(path):
            continue
        start_key = read_inc(path, args.start)
        if start_key is not None:
            break
    if exh is not None and start_key is None:
        for r in scored(exh["archive"]):
            if r["name"] == args.start:
                start_key = agg_key(r["metrics"])
                break
    if start_key is None:
        # 再退一步：用随机臂里名字等于 start 的候选记录；
        # 都没有就明确报不出来，不猜一个数。
        for r in rnd_scored:
            if r["name"] == args.start:
                start_key = agg_key(r["metrics"])
                break
    if start_key is None:
        print(f"⚠ 起始现役 {args.start} 在两个臂里都没被评过，"
              f"无法算增益的基线。请用 --start 指定一个被评过的名字。",
              file=sys.stderr)

    final_key = None
    for r in rnd_scored:
        if r["name"] == rnd["final"]:
            final_key = agg_key(r["metrics"])
    if final_key is None and rnd["final"] == args.start:
        final_key = start_key  # 一个都没接受，现役仍是起点

    # 上限：穷举臂里聚合 fitness 最好的那个候选
    ceiling_key, ceiling_name = None, None
    if exh is not None:
        for r in scored(exh["archive"]):
            k = agg_key(r["metrics"])
            if ceiling_key is None or better(k, ceiling_key):
                ceiling_key, ceiling_name = k, r["name"]

    space_n = args.space_size or (len(scored(exh["archive"])) + 1
                                  if exh is not None else 0)

    # --- LLM 臂（代码空间谱系）------------------------------------------
    #
    # G2 的判据是「随机臂 vs LLM 臂」的比较。2026-12-23 之前 LLM 臂不存在，
    # 所以报告只能写「不可判」。现在 improver/ 已落地、谱系跑到了第 4 代，
    # 比较的两半都齐了——但**必须同口径**：同一个 val 池、同一个 seed、
    # 同一个预算额度。谱系各代的 record.json 是在不同口径下评的
    # （gen0–gen3 在额度 300、gen4 在 1500 但用 seed=3 的全量抽样），
    # 直接拿它们的数字与随机臂比会得到假结论，因此要求显式传入
    # 在随机臂同一口径下重测过的结果文件。
    llm = None
    if args.llm_arm_results and os.path.exists(args.llm_arm_results):
        import csv as _csv
        _csv.field_size_limit(10 ** 9)
        with open(args.llm_arm_results, encoding="utf-8") as fh:
            rows = [r for r in _csv.DictReader(
                (l for l in fh if not l.startswith("#")), delimiter="\t")
                if r.get("status") == "ok"]
        if rows:
            f = lambda k: sum(float(r.get(k) or 0.0) for r in rows) / len(rows)
            llm = {"label": args.llm_arm_label,
                   "generations": args.llm_arm_generations,
                   "n": len(rows),
                   "key": (f("path_f1"), f("entity_coverage"),
                           f("fitness_cost"))}

    lines = []
    e = lines.append
    e("# G2：随机变异对照")
    e("")
    e("判据原文（§14.1）：「若随机搜索在相同预算下能拿到 LLM 驱动 Improver 的")
    e("大部分增益，则『LLM 驱动的 Improver』没有存在理由，项目退化为超参搜索。」")
    e("")
    e("## 随机臂")
    e("")
    e(f"- 起始现役：`{rnd['start']}`　最终现役：`{rnd['final']}`")
    e(f"- 提议 {len(rnd['archive'])} 个候选，接受 **{rnd['accepted']}** 个")
    e(f"- val 每次评 {rnd['val_n']} 案")
    if start_key and final_key:
        e(f"- 起始聚合键 (**f1**, cov, cost) = "
          f"({start_key[0]:.4f}, {start_key[1]:.4f}, {start_key[2]:.0f})")
        e(f"- 最终聚合键 = ({final_key[0]:.4f}, {final_key[1]:.4f}, "
          f"{final_key[2]:.0f})")
        # 增益按**当前主键**算，不是写死 coverage：主键换了还报 coverage 增益，
        # 会把「f1 大涨、cov 小跌」说成「退步」。
        d = final_key[0] - start_key[0]
        dc = final_key[1] - start_key[1]
        e(f"- **随机搜索的主键（path_f1）增益 = {d:+.4f}**"
          + (f"（{100 * d / start_key[0]:+.1f}%）" if start_key[0] else "")
          + f"；同时 entity_coverage 变化 = {dc:+.4f}"
          + (f"（{100 * dc / start_key[1]:+.1f}%）" if start_key[1] else ""))
    else:
        e("- ⚠ 起始或最终聚合键缺失，增益算不出来（见 stderr）")
    e("")
    if exh is not None:
        e("## 穷举臂（策略空间上限）")
        e("")
        e(f"- 评了 {len(scored(exh['archive']))} 个候选"
          f"（空间约 {space_n} 个格点）")
        e(f"-  hill-climbing 最终现役：`{exh['final']}`，"
          f"接受 {exh['accepted']} 个")
        if ceiling_key:
            e(f"- **空间内最优候选：`{ceiling_name}`**，聚合键 = "
              f"({ceiling_key[0]:.4f}, {ceiling_key[1]:.4f}, "
              f"{ceiling_key[2]:.0f})")
        e("")
        if start_key and final_key and ceiling_key:
            avail = ceiling_key[0] - start_key[0]
            got = final_key[0] - start_key[0]
            if avail > 1e-12:
                frac = got / avail
                e(f"- 可用增益 = {avail:+.4f}，随机臂拿到 = {got:+.4f}，"
                  f"**占比 {100 * frac:.1f}%**")
            else:
                frac = None
                e("- 起点已等于或优于空间内最优，**可用增益为 0**：")
                e("  这个空间里没有可爬的坡度，任何搜索都拿不到增益。")
        else:
            frac = None
    else:
        ceiling_key, frac = None, None

    e("")
    e("## G2 判定")
    e("")
    if llm is None:
        e("**当前不可判**，理由是判据本身是一个比较，而比较的另一半不存在：")
        e("")
        e("1. 未提供 `--llm-arm-results`（LLM 臂现役在同一 val 池 / 同一 seed /")
        e("   同一预算额度下的评测结果）。谱系各代的 record.json 口径不一，")
        e("   直接拿来比会得到假结论。")
        e(f"2. 且**搜索空间太小**：Policy 只有四个旋钮，离散格点约 {space_n} 个，")
        e("   穷举臂能在十几分钟内跑完整个空间。在一个可穷尽的空间里，")
        e("   随机搜索接近上限是必然的，这与「LLM 有没有用」无关。")
        e("")
    else:
        # 随机臂的最终现役键（从 archive 里按名字取，不用 final_key 变量，
        # 因为那个是主键增益用的、可能因起点缺失而为 None）
        rnd_final_key = None
        for r in rnd_scored:
            if r["name"] == rnd["final"]:
                rnd_final_key = agg_key(r["metrics"])
        if rnd_final_key is None:
            rnd_final_key = final_key

        lk = llm["key"]
        e(f"**比较的两半现在都齐了。** LLM 臂 = `{llm['label']}`"
          + (f"（走了 {llm['generations']} 代）" if llm["generations"] else "")
          + f"，在**同一 val 池、同一 seed、同一预算额度**下重测，"
            f"{llm['n']} 案可评分。")
        e("")
        e("| 个体 | path_f1 | entity_coverage | mean cost |")
        e("|---|---|---|---|")
        if rnd_final_key:
            e(f"| 随机臂最终现役 `{rnd['final']}` | {rnd_final_key[0]:.4f} | "
              f"{rnd_final_key[1]:.4f} | {rnd_final_key[2]:.0f} |")
        e(f"| **LLM 臂 `{llm['label']}`** | {lk[0]:.4f} | {lk[1]:.4f} | "
          f"{lk[2]:.0f} |")
        if start_key:
            e(f"| 共同起点 `{rnd['start']}` | {start_key[0]:.4f} | "
              f"{start_key[1]:.4f} | {start_key[2]:.0f} |")
        e("")
        if rnd_final_key:
            df1 = lk[0] - rnd_final_key[0]
            dcov = lk[1] - rnd_final_key[1]
            dcost = lk[2] - rnd_final_key[2]
            e(f"差值（LLM 臂 − 随机臂）：Δf1 = {df1:+.4f}，"
              f"Δcoverage = {dcov:+.4f}，Δcost = {dcost:+.0f}"
              + (f"（LLM 臂贵 {lk[2] / rnd_final_key[2]:.1f} 倍）"
                 if rnd_final_key[2] and dcost > 0 else
                 (f"（LLM 臂便宜 {rnd_final_key[2] / lk[2]:.1f} 倍）"
                  if lk[2] and dcost < 0 else "")))
            e("")
            # 按 Kernel 的字典序判定谁优。better() 收的是 (f1, cov, cost)
            # 元组，与 agg_key() 的返回同构——不要传字典，会 KeyError。
            llm_better = better(lk, rnd_final_key)
            rnd_better = better(rnd_final_key, lk)
            if rnd_better:
                e("**在当前 fitness 字典序下，随机臂严格优于 LLM 臂。**")
                e("")
                e("但下这个结论之前必须说清一件使比较不公平的事：")
                e(f"**这 {space_n} 个旋钮格点是人手设计的**，其中 `beam_cap`")
                e("这个旋钮字面编码了「拿到一条认证链就停止探索」这一策略，")
                e("而它正是本任务上的最优策略。也就是说，**答案被预先编进了")
                e("搜索空间**。这不是「随机 vs LLM」的公平对照，而是")
                e("「在一个被人设计成含正确答案的空间里随机搜」vs")
                e("「在代码空间里由 LLM 搜」。")
                e("")
                e("因此正确的读法是：LLM 臂走了 "
                  f"{llm['generations'] or '?'} 代**从未提出过**「拿到一条就停」")
                e("这个策略，而它就在旋钮空间里躺着。这说明当前的诊断链")
                e("没有覆盖到「已经拿到答案后还在继续花钱」这一类浪费——")
                e("没有任何探针指向它。这是诊断器的盲区，不是 LLM 的能力上限。")
            elif llm_better:
                e("**在当前 fitness 字典序下，LLM 臂严格优于随机臂。**")
            else:
                e("**两臂在 fitness 字典序下等价**（三个键都相同）。")
        e("")

    if frac is not None:
        if frac >= 0.8:
            e(f"实测随机臂拿到可用增益的 **{100 * frac:.0f}%**。")
            e("")
            if llm is not None:
                e("LLM 臂已存在（`improver/llm_author.py`，谱系见 "
                  "`eval/lineage/`），所以上面那张对照表就是 G2 判据要的")
                e("那个比较。它的结论受一个前提限制：**旋钮空间是人手设计的，")
                e("且 `beam_cap` 字面编码了本任务的最优策略**，因此随机臂")
                e("占优不能推广成「LLM 驱动的 Improver 没有存在理由」。")
                e("要得到可推广的结论，得让 LLM 臂搜一个**不是被设计成")
                e("含正确答案**的空间——即真正的代码空间（新增推理机制，")
                e("而不是调已有旋钮），并且两臂的评测预算要相等。")
            else:
                e("⚠ **这个数字不能被读成「G2 通过、项目退化为超参搜索」。**")
                e("它只说明「这个旋钮空间小到不需要 LLM」。")
                e("真实的 Solver 空间是全部代码，无界，不可穷尽。")
                e("要判 G2，必须先把 LLM_author 接上、让它搜代码空间，")
                e("再用同一套循环跑随机臂做对照。")
        else:
            e(f"实测随机臂只拿到可用增益的 **{100 * frac:.0f}%**。")
            e("")
            e("这是**有意义的负面信号**：连这么小、可穷尽的空间随机搜索都")
            e("爬不满，说明选择流程或 fitness 的分辨率有问题，")
            e("在接 LLM 之前应该先查清楚。")
    # --- fitness 主键的退化检查 ------------------------------------------
    #
    # 「随机搜索拿不到增益」有两种完全不同的成因，处置相反，必须分开：
    #   (i)  搜索方法不行     → 换更强的搜索（这正是 G2 要判的）
    #   (ii) fitness 主键在这个空间里没有梯度 → 换指标，与搜索方法无关
    # 判据：空间内主键的最大值是否等于起点的值。等于就说明起点已在天花板，
    # 任何搜索都拿不到增益，此时把「拿不到增益」读成 (i) 是错的。
    if exh is not None and start_key is not None:
        ex = scored(exh["archive"])
        if ex:
            # start_key 的分量序与 agg_key 一致：(f1, cov, cost)
            start_primary = start_key[0]
            max_primary = max(r["metrics"][PRIMARY] for r in ex)
            n_above = sum(1 for r in ex
                          if r["metrics"][PRIMARY] > start_primary + 1e-9)
            best_f1 = max(ex, key=lambda r: r["metrics"]["mean_f1"])
            e("")
            e("## fitness 主键的退化检查")
            e("")
            e(f"当前主键 = **{PRIMARY_LABEL}**（2026-12-23 起；此前是 "
              "entity_coverage，因其对链数单调递增、起点即天花板而被换掉，"
              "见 architecture.md §15.9）。")
            e("")
            e("「随机搜索拿不到增益」有两种成因，处置相反，必须分开：")
            e("(i) 搜索方法不行 → 换更强的搜索（这才是 G2 要判的）；")
            e("(ii) fitness 主键在这个空间里**没有梯度** → 换指标，与搜索方法无关。")
            e("判据是空间内主键最大值是否等于起点值。")
            e("")
            e(f"- 空间内 `{PRIMARY_LABEL}` 最大值 = **{max_primary:.4f}**，"
              f"起点 = {start_primary:.4f}")
            e(f"- 主键**严格超过起点的候选数 = {n_above} / {len(ex)}**")
            e("")
            if n_above == 0:
                e(f"**起点已在主键的天花板上**，因此这是成因 (ii) 而不是 (i)：")
                e(f"任何搜索——随机、穷举、还是 LLM——都拿不到 {PRIMARY_LABEL} 增益。")
                e("")
                e("若主键是 `entity_coverage`，这是**必然**的：它是派生顶点集的")
                e("**成员判定**，即只测 recall 的指标，永远由「全都吐出来」最大化，")
                e("于是 naive 的「不截断 beam + 用全部模板」构造性地就是最大化解。")
                e("实测（改序前，同一批 143 个格点）：coverage 严格超过起点的")
                e("候选数 = 0，corr(链数, entity_coverage) = +0.758 且逐箱单调递增。")
                e("")
                e("若主键已是 `path_f1` 而这里仍为 0，那说明起点恰好就是 f1 最优，")
                e("应换起点或扩大空间，而不是再改指标。")
                e("")
                bf = best_f1["metrics"]
                e(f"对照：空间内 `path_f1` 最高的候选是 `{best_f1['name']}`，")
                e(f"f1 = **{bf['mean_f1']:.4f}**（起点 {start_key[1]:.4f}，"
                  f"**{100 * (bf['mean_f1'] / max(start_key[1], 1e-9) - 1):+.0f}%**），"
                  f"cost = {bf['mean_cost']:.0f}（起点 {start_key[2]:.0f}），")
                e(f"coverage = {bf['mean_cov']:.4f}（起点 {start_key[0]:.4f}，"
                  f"{100 * (bf['mean_cov'] / start_key[0] - 1):+.0f}%）。")
                e("")
                e("**它被拒了**，因为字典序第一键是 coverage。这说明第二键")
                e("`path_f1` 在当前顺序下几乎是惰性的：它只在第一键精确打平时")
                e("才起作用，而两个候选的 coverage 精确相等很少发生。")
            else:
                e(f"有 **{n_above} / {len(ex)}** 个候选的主键超过起点，"
                  f"最大可达 {max_primary:.4f}（起点 {start_primary:.4f}，"
                  f"{100 * (max_primary / max(start_primary, 1e-9) - 1):+.0f}%）"
                  "→ **主键存在真实梯度**。")
                e("")
                e("此时「随机搜索拿不到增益」才应从搜索方法（成因 (i)）去找原因；")
                e("而若随机搜索确实拿到了大部分可用增益，G2 的判据才开始有意义。")
        e("")
        # 相关性：主键奖励链数、次键惩罚链数
        try:
            import statistics as _st
            ch, cv, f1s = [], [], []
            d = os.path.dirname(args.random)
            import csv as _csv, glob as _glob
            _csv.field_size_limit(10 ** 9)
            for fp in _glob.glob(os.path.join(d, "cand_*.tsv")):
                with open(fp, encoding="utf-8") as fh:
                    rr = [r for r in _csv.DictReader(
                        (l for l in fh if not l.startswith("#")),
                        delimiter="\t") if r.get("status") == "ok"]
                if not rr:
                    continue
                g = lambda k: sum(float(r.get(k) or 0.0) for r in rr) / len(rr)
                ch.append(g("chains")); cv.append(g("entity_coverage"))
                f1s.append(g("path_f1"))
            if len(ch) > 2:
                def _corr(xs, ys):
                    sx, sy = _st.pstdev(xs), _st.pstdev(ys)
                    if sx == 0 or sy == 0:
                        return float("nan")
                    mx, my = _st.mean(xs), _st.mean(ys)
                    return sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / (
                        len(xs) * sx * sy)
                e("### 相关系数（与 §15.2 ② 当初的文本侧发现同构）")
                e("")
                e("| 量对 | corr |")
                e("|---|---|")
                e(f"| 链数 ↔ entity_coverage | **{_corr(ch, cv):+.3f}** |")
                e(f"| 链数 ↔ path_f1 | **{_corr(ch, f1s):+.3f}** |")
                e("")
                e("当初把 K1 从自由文本改成「从 C 派生」，理由是构造性地消掉")
                e("**答案长度**依赖（§15.2 ②：corr(答案长度, 叙述 F1) = +0.818）。")
                e("但从 C 派生消掉的是*文本长度*依赖，没消掉*链数*依赖——")
                e("派生顶点来自所有认证链的 grounding。于是长度依赖没被消掉，")
                e("只是从「写更多字」改道成「认证更多链」，而两个键恰好反相关，")
                e("字典序让奖励链数的那个恒胜。")
                e("")
        except Exception as exc:            # noqa: BLE001
            e(f"（相关系数计算失败：{exc}）")
            e("")

    e("")
    e("## 现在就能下的结论")
    e("")
    e("- 选择循环本身是通的：候选能提议、能评测、能被接受或拒绝，")
    e("  archive 留档（keep_all），拒绝原因可区分。")
    e("- G3 已通过（`eval/g3/report.md`）：负对照走完整流程被判为不改进，")
    e("  且拒绝来自 fitness 而不是闸门。")
    # Gate C 的实际结果从 archive 里读，不写死状态：
    # 写死「未实现」的文案在它实装之后就变成了过时的假陈述，
    # 而报告是会被引用的产物，过时陈述比缺失更糟。
    gc_stats = {}
    for label, doc in (("随机臂", rnd), ("穷举臂", exh)):
        if doc is None:
            continue
        vs = [r["gates"].get("C", {}).get("verdict")
              for r in doc["archive"] if r.get("gates", {}).get("C")]
        if vs:
            gc_stats[label] = collections.Counter(v for v in vs if v)
    if gc_stats:
        e("- **Gate C（成本归因守恒，§8.2）已实装**，本轮结果：")
        for label, cnt in gc_stats.items():
            parts = "、".join(f"{k} {v}" for k, v in sorted(cnt.items()))
            e(f"  - {label}：{parts}")
        ratios = [r["gates"]["C"].get("ratio")
                  for doc in (rnd, exh) if doc is not None
                  for r in doc["archive"]
                  if r.get("gates", {}).get("C", {}).get("ratio") is not None]
        if ratios:
            e(f"  - 聚合被记账比例：min {min(ratios):.4f} / max {max(ratios):.4f}"
              f"（阈值 ≥ 0.95）")
        n_fail = sum(c.get("fail", 0) for c in gc_stats.values())
        if n_fail == 0:
            e("  - 没有候选因 Gate C 被淘汰，即所有候选的墙钟归因都完整。")
            e("    未记账的部分现在由 `KernelPhase::kSolverSide` 桶测出并计费")
            e("    （实装前它占总墙钟 4.5% 且完全免费，见 §15.10）。")
        else:
            e(f"  - **{n_fail} 个候选因 Gate C 被淘汰**：有可观成本在账本之外。")
    else:
        e("- Gate C：本轮没有候选跑到该闸门。")
    e("")
    e("- 仍未闭合的一项：`ActionCost`（fitness 的 cost 键）刻意排除 `kWall`，")
    e("  因为毫秒与动作计数混在一个和里不可解释。墙钟由 `budget.limit[kWall]`")
    e("  作为**硬上限**约束（现为 30 s/案，实测远低于此），因此「烧时间」会被")
    e("  预算截断而不是被 cost 键惩罚。两者的分工是：预算管上界，cost 键管排序。")
    e("")

    report = "\n".join(lines)
    print(report)
    if args.report:
        os.makedirs(os.path.dirname(args.report) or ".", exist_ok=True)
        with open(args.report, "w", encoding="utf-8") as f:
            f.write(report + "\n")
        print(f"\n报告写入 {args.report}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
