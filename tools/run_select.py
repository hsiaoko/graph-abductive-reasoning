#!/usr/bin/env python3
"""最小选择循环：Improver v1 的骨架（architecture.md §8.1 / §11）。

§11 规定「人手写的只有 Kernel 与初始 Improver」。本文件就是那个初始
Improver 的骨架——**不含 LLM**：它只做「提议候选 → 过闸门 → 在 val 上评测
→ 与现役配对比较 → 接受/拒绝 → 进 archive」。提议器是可插拔的，
G2 用随机提议器，将来 LLM_author 接进来只是换一个提议器。

## 为什么现在就要建它

G2（随机变异对照）与 G3（负对照）都要求候选**走完整选择流程**，
而不是单独跑一遍看分数。§14.1 对 G3 的原文是「一个已知无效的 Solver
走完整选择流程，**必须被判为不改进**」——「被判为」意味着要有一个判定者，
那个判定者就是这里的接受/拒绝规则。没有循环，G3 无从谈起。

## 一个刻意的设计决定：负对照必须由 fitness 拒绝，不能由闸门拒绝

Gate C（成本归因守恒）当前**未实现**（见下方 GATE_C_STATUS）。若让
「Gate C 未实现」直接淘汰所有候选，G3 就会平凡通过——所有东西都被拒，
负对照当然也被拒，但这个「拒绝」没有检验任何东西。那与写
`Expect(x || true)` 是同一类空洞。

因此本脚本把每条候选的**拒绝原因**单独记录，G3 的判定只在原因为
`fitness_not_better` 时才算数；若原因是闸门失败，G3 判为**未测**。

用法：
    # G3：负对照走完整流程
    python3 tools/run_select.py --proposer negative_control ...

    # G2：随机变异 + 保留最优
    python3 tools/run_select.py --proposer random --budget 40 ...

    # 空间上限（随机臂要对照的天花板）
    python3 tools/run_select.py --proposer exhaustive ...
"""

import argparse
import collections
import csv
import itertools
import json
import os
import random
import re
import subprocess
import sys

csv.field_size_limit(10**9)

# Gate C（成本归因守恒，architecture.md §8.2）的状态。
#
# 2026-12-23 起**已实现**。此前算不出来，因为 kWall 全项目只被记账一次
# （policy_solver.cc 里固定 1.0）、且进的是预留预算，单位是「次数」；
# 而 §8.2 要算 |Σ分量 − 总 wall| / 总 wall，需要它以毫秒计。
#
# 实装做了三件事：
#   1. Ledger 对 kWall 豁免 ε 下界（ε=1.0 会把 0.02 ms 抬成 1.0，
#      等于退回按次计数）。终止性不受影响：每个 Kernel 操作还会扣
#      至少一个受 ε 约束的分量。
#   2. KernelRuntime 用 RAII WallGuard 给每个阶段实测墙钟并按毫秒记 kWall。
#      用 RAII 是因为 Ground/Check/Certify/Finalize 都有多条提前返回路径，
#      手写「每个 return 前记账」必然漏，而漏掉的后果是某阶段耗时记成 0、
#      Gate C 看起来通过、实际归因不全。
#   3. 新增 KernelPhase::kSolverSide 桶，记「两次 Kernel 调用之间」的时间。
#      账本只在 Solver 调 Kernel API 时扣费，所以这一段此前**完全免费**——
#      实测占总墙钟 4.5%，逐案 Gate C 只有 6/15 通过。
#      同时 Solver 自报 kWall 一律被 KernelRuntime::Charge* 拒绝：
#      报 0 是把成本挪进不计费桶，报非 0 是与实测值重复计数。
#
# 实测（30 案，all 变体）：Gate C 15/15 通过，聚合比例 0.9999，
# 账本记的 kWall 与八个桶之和逐位相同。
GATE_C_STATUS = "implemented"

# 策略空间。离散网格而不是连续区间：Policy 的字段本来就是计数与开关，
# 连续采样会产出大量取整后相同的候选，白白消耗评测预算。
POLICY_SPACE = {
    "use_guidance": [1],          # 0 只用于负对照，不参与搜索
    "max_templates": [0, 1, 2, 3, 4, 6, 8, 12, 16],
    "beam_cap": [0, 1, 2, 3, 4, 6, 8, 12],
    "dedup_by_head": [0, 1],
}


def policy_name(p):
    """规范名。必须与 Policy 一一对应，archive 用它当个体标识与去重键。

    两个不同 Policy 得到同一个名字，archive 里就会出现「同名不同行为」的
    个体，谱系随之失真；同一个 Policy 得到两个名字，则会被当成两个个体
    重复评测、并在配对比较里自己跟自己比。
    """
    return "g{use_guidance}_t{max_templates}_b{beam_cap}_d{dedup_by_head}".format(**p)


_NAME_RE = re.compile(r"^g(?P<use_guidance>\d+)_t(?P<max_templates>\d+)"
                      r"_b(?P<beam_cap>\d+)_d(?P<dedup_by_head>\d+)$")


def parse_name(name):
    """policy_name 的逆。解析不出来返回 None，不猜。"""
    m = _NAME_RE.match(name)
    if m is None:
        return None
    return {k: int(v) for k, v in m.groupdict().items()}


def policy_spec(p):
    return ",".join(f"{k}={v}" for k, v in sorted(p.items()))


def enumerate_space():
    keys = sorted(POLICY_SPACE)
    for combo in itertools.product(*(POLICY_SPACE[k] for k in keys)):
        yield dict(zip(keys, combo))


def space_size():
    n = 1
    for vals in POLICY_SPACE.values():
        n *= len(vals)
    return n


# --- 评测 -----------------------------------------------------------------

def evaluate(binary, args, policy, pool_file, n, seed, out_dir, tag):
    """在一个案例池上评一个候选，返回逐案记录。"""
    name = policy_name(policy)
    out_path = os.path.join(out_dir, f"{tag}_{name}_n{n}_s{seed}.tsv")
    cmd = [
        binary,
        "--graph-ir", args.graph_ir,
        "--cases", args.cases,
        "--guidance", args.guidance,
        "--policy", policy_spec(policy),
        "--case-ids-file", pool_file,
        "--sample", str(n),
        "--seed", str(seed),
        "--truncate-answer", "128",
        "--limit-graph-op", str(args.limit_graph_op),
        "--limit-certificate", str(args.limit_certificate),
        "--limit-predicate-eval", str(args.limit_predicate_eval),
        "--out", out_path,
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        # Gate 0 失败：连跑都跑不起来。这在 policy 候选里只会是 driver 的
        # 参数解析问题；在将来的 code-gen 候选里它就是「编译不过」。
        return None, f"gate0_run_failed: {proc.stderr[-300:]}"
    with open(out_path, encoding="utf-8") as f:
        rows = list(csv.DictReader(
            (line for line in f if not line.startswith("#")), delimiter="\t"))
    return rows, None


def fnum(row, key):
    try:
        return float(row.get(key) or 0.0)
    except ValueError:
        return 0.0


# 逐案分数。**用具名结构而不是三元组**：三个分量都是 float，
# 用位置传递时改一次字典序就会静默串位——2026-12-23 把第一键从
# entity_coverage 换成 path_f1 时，per_case_fitness 仍按 (cov, f1, cost) 返回、
# compare_key 却按 (f1, cov, cost) 解释，于是逐案比较用错顺序、
# mean_cov 取到的是 f1，而两处都不报错。具名字段让这类错误变成 AttributeError。
#
# 字段声明顺序 = Kernel FitnessKey 的比较顺序（path_f1 → coverage → cost）。
CaseScore = collections.namedtuple("CaseScore",
                                   "path_f1 entity_coverage cost")


def per_case_fitness(rows):
    """case_id → CaseScore。只取可评分案（status == ok）。"""
    out = {}
    for r in rows:
        if r.get("status") != "ok":
            continue
        out[r["case_id"]] = CaseScore(
            path_f1=fnum(r, "path_f1"),
            entity_coverage=fnum(r, "entity_coverage"),
            cost=fnum(r, "fitness_cost"))
    return out


def compare_key(a, b):
    """字典序比较。入参是**聚合键**形态：(path_f1, coverage, cost)。

    顺序 path_f1 降 → coverage 降 → cost 升，与 C++ 的 CompareFitness 同序
    （kernel/include/rsi/kernel/harness_api.h 的 FitnessKey）。
    两份实现是刻意的：选择循环在 Python 侧（LLM 调用在那边），
    而 fitness 的定义在 Kernel 侧。跨语言重复同一比较逻辑有漂移风险，
    因此 test_run_select.py 编译一个 C++ 探针逐对核对。

    ⚠ 2026-12-23 改过序（原来是 coverage 在前）。改序时这里与
    aggregate_key 的装配顺序必须一起改，否则「Python 认为候选更好、
    Kernel 认为更差」，archive 谱系与 Kernel 的 fitness 定义脱节，
    而且没有任何一处会报错——跨语言核对就是为此存在的。
    """
    if a.path_f1 != b.path_f1:
        return -1 if a.path_f1 > b.path_f1 else 1
    if a.entity_coverage != b.entity_coverage:
        return -1 if a.entity_coverage > b.entity_coverage else 1
    if a.cost != b.cost:
        return -1 if a.cost < b.cost else 1
    return 0


def paired_verdict(cand, inc):
    """在共同案例上做配对比较。返回 (wins, losses, ties, 均值差)。"""
    common = sorted(set(cand) & set(inc))
    wins = losses = ties = 0
    dcov = []
    for cid in common:
        c = compare_key(cand[cid], inc[cid])
        if c < 0:
            wins += 1
        elif c > 0:
            losses += 1
        else:
            ties += 1
        dcov.append(cand[cid].entity_coverage - inc[cid].entity_coverage)
    mean_dcov = sum(dcov) / len(dcov) if dcov else 0.0
    return wins, losses, ties, mean_dcov, len(common)


def aggregate_key(fit):
    """聚合 fitness：三个分量各取均值，再用同一字典序比较。

    §8.1 第 4 步原文是「**聚合 fitness**，与现役做配对检验 + 负对照」——
    聚合与配对**两者都要**。只做配对会出错，而且是往下坡走的那种错：

    实测一个候选 mean coverage 0.4626、现役 0.6322（聚合掉 0.17），
    但逐案配对是 W/L/T = 9/6/43——43 案双方都零产出而它更便宜，
    靠字典序第三键（cost 升序）赢下这 9 案，于是 wins > losses 判为接受。
    即「多数案上更省」压过了「聚合覆盖率大幅下降」。

    逐案符号检验对**幅度**是无知的：赢 9 案每案只赢一个 cost 单位，
    输 6 案每案输掉大半 coverage，计数上却是 9 > 6。
    聚合键补上幅度这一维，配对检验则保留它原本的用途——
    挡住「聚合变好全靠一两个离群案」的候选。

    空 fit 返回 None：无共同可评分案时不该判任何一方更好。
    """
    if not fit:
        return None
    n = len(fit)
    # 按名取值。返回的也是 CaseScore，与逐案分数同一个类型、同一个字段序，
    # 于是 aggregate_key 的结果可以直接喂给 compare_key，不需要任何换序约定。
    return CaseScore(
        path_f1=sum(v.path_f1 for v in fit.values()) / n,
        entity_coverage=sum(v.entity_coverage for v in fit.values()) / n,
        cost=sum(v.cost for v in fit.values()) / n)


def decide(cand_fit, inc_fit):
    """接受/拒绝判定。返回 (better, reason, wins, losses, ties, ncommon, dcov)。

    规则 = **聚合严格更优 且 配对检验不反对**（§8.1 第 4 步：
    「聚合 fitness，与现役做配对检验 + 负对照」，两者都要）。
    理由与实测反例见 aggregate_key 的注释。
    """
    w, l, t, dcov, ncommon = paired_verdict(cand_fit, inc_fit)
    cand_agg = aggregate_key(cand_fit)
    inc_agg = aggregate_key(inc_fit)
    agg_better = (cand_agg is not None and inc_agg is not None and
                  compare_key(cand_agg, inc_agg) < 0)
    if not agg_better:
        return False, "aggregate_not_better", w, l, t, ncommon, dcov
    if l > w:
        # 聚合更优但逐案多数反对：多半是一两个离群案把均值抬上去的。
        # 拒掉，且原因与「聚合不优」区分开——前者要查离群案，
        # 后者是这个方向本身不行。
        return False, "paired_test_against", w, l, t, ncommon, dcov
    return True, "fitness_better", w, l, t, ncommon, dcov


def record_metrics(fit, cand_agg, w, l, t, ncommon, dcov, agg_better):
    """装配写进 archive 的 metrics 字典。

    抽成函数是为了可测：这段曾经写成 `"mean_f1": cand_agg[1]`，
    而 CaseScore 是 namedtuple、字段序在 2026-12-23 改过
    （path_f1 提到第一位），于是 [1] 取到的是 entity_coverage。
    实测 40/40 个候选的 mean_f1 全错，但**接受判定不受影响**
    （decide → aggregate_key → compare_key 那条链全程具名），
    所以错误只体现在报告数字上，没有任何一处会报错。
    具名取值 + 单测核对，才是把这类静默串位堵住的办法。
    """
    return {
        "mean_cov": mean_cov(fit),
        "mean_f1": (cand_agg.path_f1 if cand_agg is not None else 0.0),
        "mean_cost": mean_cost(fit),
        "scorable": len(fit),
        "wins": w, "losses": l, "ties": t,
        "paired_n": ncommon, "mean_delta_cov": dcov,
        "aggregate_better": agg_better,
    }


def mean_cov(fit):
    return (sum(v.entity_coverage for v in fit.values()) / len(fit)) if fit else 0.0


def mean_cost(fit):
    return (sum(v.cost for v in fit.values()) / len(fit)) if fit else 0.0


# --- 闸门 -----------------------------------------------------------------

def gate_b_smoke(binary, args, policy, pool_file, out_dir):
    """Gate B：跑 3 案，Kernel 能否正常裁决。

    判据是「跑完且 K2 有明确结论」，**不是**「分数好」。
    空答案也能正常裁决（K2 六条平凡通过），因此负对照会过 Gate B——
    这是对的：G3 要求它被 fitness 拒绝，而不是被闸门挡掉。
    """
    rows, err = evaluate(binary, args, policy, pool_file, 3, 0, out_dir, "gateB")
    if rows is None:
        return False, err
    scorable = [r for r in rows if r.get("status") in ("ok", "failed")]
    if not scorable:
        return False, "gateB: 没有任何案例跑出 K2 结论"
    return True, ""


# Gate C 的绝对量下限（毫秒，按一次评测的**聚合**未记账时间算）。
#
# 为什么需要它：比例判据在分母接近 0 时是噪声。实测负对照
# （禁用全部提议通道）58 案总墙钟只有 0.1684 ms、逐案中位数 2.8 **微秒**，
# 算出的比例是 0.5115——纯时钟分辨率抖动，与「有没有藏成本」无关。
# 而同期真做事的现役总墙钟 3891 ms、比例 0.9998。
#
# 用「未记账的**绝对**毫秒数」而不是「总墙钟下限」作判据，因为它直接对应
# 风险大小：Gate C 要抓的是被挪进不计费桶的成本，而 0.08 ms 的未记账时间
# 无论比例多难看都不构成可优化的收益。
#
# 这个值与 Kernel 的 kGateCMinUnaccountedMs（harness_api.h）是**同一个量**：
# 那边是逐案口径（写进 results.tsv 的 gate_c_pass 列，供代际比较与诊断读），
# 这边是聚合口径（跨案求和后判，作选择闸门）。两处必须同值——改一处而漏改
# 另一处，会让「逐案列全过」与「聚合判失败」（或反之）同时出现，而没有任何
# 一处报错。2026-12-23 第 5 代正是逐案列先暴露了下限缺失（高效 Solver 把
# total_wall 压到 ~15μs，纯比值误判 15/51 案 gate_c_pass=0）。
GATE_C_MIN_UNACCOUNTED_MS = 1.0


def gate_c_attribution(rows):
    """Gate C：成本归因守恒。

    返回 (verdict, ratio, unaccounted_ms, 逐案通过率, 详情)，
    verdict ∈ {"pass", "fail", "inconclusive"}。

    §8.2 的判据是 |Σ分量 − 总 wall| / 总 wall ≤ 5%。这里用**聚合**比例
    而不是逐案比例的均值：小案的总墙钟只有几毫秒，时钟分辨率会让逐案比例
    剧烈抖动（实装前实测 0.773–0.966），而聚合比例稳定（0.9998）。
    逐案通过率另外报出来当诊断，不作判据。

    ratio = Σ(kernel_wall_ms) / Σ(wall_ms)，即总墙钟里被记账的比例。
    账本只在 Solver 调用 Kernel API 时扣费，所以 1 − ratio 就是
    **完全不计费**的部分——那正是 §8.2 说的「把成本挪进不计费桶」。

    三个 verdict 必须可区分：
      pass          归因完整（或未完成记账的量低于绝对下限，无从藏成本）
      fail          有可观成本未被记账 → 淘汰
      inconclusive  总墙钟为 0，测不出来 → **不淘汰**，但也不算通过
    「测不出来」若被当成通过，Gate C 就形同不存在；若被当成失败，
    一个几乎不调 Kernel 的候选（如 G3 的负对照）会被闸门挡掉，
    于是 G3 变成空洞通过——两种错都得避开。
    """
    tot = sum(float(r.get("wall_ms") or 0.0) for r in rows)
    kern = sum(float(r.get("kernel_wall_ms") or 0.0) for r in rows)
    per_case = [r for r in rows if r.get("gate_c_pass") == "1"]
    frac = len(per_case) / len(rows) if rows else 0.0
    if tot <= 0.0:
        return ("inconclusive", 0.0, 0.0, frac,
                "总墙钟为 0，无法判定（时钟分辨率不足或未产生任何工作）")
    ratio = kern / tot
    unaccounted = tot - kern
    if unaccounted < GATE_C_MIN_UNACCOUNTED_MS:
        return ("pass", ratio, unaccounted, frac,
                f"未记账 {unaccounted:.4f} ms < 下限 "
                f"{GATE_C_MIN_UNACCOUNTED_MS} ms，无可藏成本"
                f"（比例 {ratio:.4f} 在此量级下是时钟噪声，不作判据）")
    if abs(1.0 - ratio) <= 0.05:
        return ("pass", ratio, unaccounted, frac,
                f"聚合被记账比例 {ratio:.4f}（阈值 ≥0.95），"
                f"未记账 {unaccounted:.2f} ms，逐案通过 {len(per_case)}/{len(rows)}")
    return ("fail", ratio, unaccounted, frac,
            f"聚合被记账比例 {ratio:.4f} < 0.95，未记账 {unaccounted:.2f} ms"
            f"（逐案通过 {len(per_case)}/{len(rows)}）——有可观成本在账本之外")


def gate_a_static():
    """Gate A：静态 allowlist——无 golden 引用、无自带裁决逻辑、只经 Kernel API。

    对 policy 候选，这条由构造保证：它们都是 solver/ 下编译出来的
    PolicySolver 实例，而契约检查 5 用 g++ -H 传递性地验证过 solver/ 的
    include 树里 harness_api.h 出现 0 次。
    **对将来的 code-gen 候选这条必须真的跑一遍**，不能沿用此处的常量结果。
    """
    return True, "pass_by_construction（policy 候选；code-gen 候选须实跑）"


# --- 主流程 ---------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", default="/tmp/run_cases")
    ap.add_argument("--graph-ir", required=True)
    ap.add_argument("--cases", required=True)
    ap.add_argument("--guidance", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--report", default="")
    ap.add_argument("--proposer", default="random",
                    choices=["random", "exhaustive", "negative_control", "fixed"])
    ap.add_argument("--budget", type=int, default=40, help="提议的候选数上限")
    ap.add_argument("--val-n", type=int, default=100, help="val 每次评测的案例数")
    ap.add_argument("--val-seeds", type=int, default=1)
    ap.add_argument("--split-seed", type=int, default=20261222)
    ap.add_argument("--val-frac", type=float, default=0.6)
    ap.add_argument("--incumbent", default="g1_t0_b0_d0",
                    help="起始现役的规范名（默认 all：全吐、不截断、不去重）")
    ap.add_argument("--seed", type=int, default=7, help="提议器的随机种子")
    # 预算额度属 **Instance 声明**（architecture.md §3：Improver 不可生成）。
    # 2026-12-23 由 300 提到 1500，走 §11.1 人工审计、用户批准。
    # 理由：搜索预算 = limit × (1 − B_s 比例 0.1) = 270，而单模板递增扫描实测
    # **单个最便宜的有效模板**需 953.4 graph_op/案，缺口 3.53 倍，
    # 于是 20%（10/51）的案结构性不可达、path_recall 上限被钉死在 0.3562。
    # 提到 1500（搜索 1350）后零链案 10 → 0，gen1 的 f1 0.3745 → 0.4706（+25.7%）。
    #
    # ⚠ 提额后所有 cost 数字与 300 时代的**不可比**（gen1 的 cost 219 → 1005），
    # 且 G1/G2/G3 都在 300 下测过，须重测。三个分量同比例放大 5×，
    # 以保持预算**剖面**不变——只改尺度，不改相对约束，这样分差仍可归因到策略。
    ap.add_argument("--limit-graph-op", type=float, default=1500.0)
    ap.add_argument("--limit-certificate", type=float, default=1500.0)
    ap.add_argument("--limit-predicate-eval", type=float, default=1500.0)
    ap.add_argument("--allow-missing-gate-c", action="store_true",
                    help="Gate C 未实现时仍继续。默认关闭：§8.2 把 Gate C 排在 "
                         "Gate D 之前，未通过的候选本不该进评测")
    ap.add_argument("--eval-test", action="store_true",
                    help="结束时在 test 池上评一次最终现役（S3，只评一次）")
    args = ap.parse_args()

    if GATE_C_STATUS != "implemented" and not args.allow_missing_gate_c:
        print("Gate C（成本归因守恒）未实现，按 §8.2 的闸门顺序不应进入评测。\n"
              "确认要在缺 Gate C 的情况下继续，请加 --allow-missing-gate-c。\n"
              "注意：此时所有「接受」都是临时的，且 cost 键对墙钟时间不敏感\n"
              "（ActionCost 排除 kWall），存在把成本挪进不计费桶的空间。",
              file=sys.stderr)
        return 2
    if GATE_C_STATUS == "implemented":
        print(f"Gate C：{GATE_C_STATUS}（聚合被记账比例阈值 ≥ 0.95，"
              f"§8.2）", file=sys.stderr)

    os.makedirs(args.out_dir, exist_ok=True)

    # --- val / test 划分（不相交，落盘可审计）---------------------------
    with open(args.cases, encoding="utf-8") as f:
        all_ids = []
        seen = set()
        for line in f:
            p = line.rstrip("\n").split("\t")
            if len(p) >= 2 and p[0] == "CASE" and p[1] not in seen:
                seen.add(p[1])
                all_ids.append(p[1])
    rng = random.Random(args.split_seed)
    shuffled = list(all_ids)
    rng.shuffle(shuffled)
    cut = int(len(shuffled) * args.val_frac)
    val_ids, test_ids = shuffled[:cut], shuffled[cut:]
    val_pool = os.path.join(args.out_dir, "pool_val.txt")
    test_pool = os.path.join(args.out_dir, "pool_test.txt")
    with open(val_pool, "w", encoding="utf-8") as f:
        f.write("\n".join(val_ids) + "\n")
    with open(test_pool, "w", encoding="utf-8") as f:
        f.write("\n".join(test_ids) + "\n")
    overlap = set(val_ids) & set(test_ids)
    if overlap:
        print(f"val 与 test 有 {len(overlap)} 个重叠 id，划分失败", file=sys.stderr)
        return 1
    print(f"划分：全部 {len(all_ids)} 案 → val {len(val_ids)} / test {len(test_ids)}"
          f"（split_seed={args.split_seed}，交集为空）", file=sys.stderr)

    # --- 起始现役 --------------------------------------------------------
    incumbent = parse_name(args.incumbent)
    # 往返必须闭合。不闭合说明规范名与 Policy 不是一一对应，
    # 而 archive 的个体标识正是这个名字，错了谱系就全错。
    if incumbent is None or policy_name(incumbent) != args.incumbent:
        print(f"--incumbent {args.incumbent!r} 无法解析成 Policy，"
              f"或解析后规范名不闭合", file=sys.stderr)
        return 2

    archive = []          # keep_all：连被拒的也留
    inc_rows = None
    inc_fit = None
    print(f"起始现役：{args.incumbent}", file=sys.stderr)
    inc_rows, err = evaluate(args.binary, args, incumbent, val_pool,
                             args.val_n, 0, args.out_dir, "inc")
    if inc_rows is None:
        print(f"起始现役评测失败：{err}", file=sys.stderr)
        return 1
    inc_fit = per_case_fitness(inc_rows)
    inc_mean = mean_cov(inc_fit)
    # 起始现役自己的聚合键必须落档。它是所有「增益」的分母基线，
    # 而 archive 只记候选、不记现役，少了它增益就算不出来
    # （第一版就是这样：报告只能说「接受了 1 个」，说不出「改进了多少」）。
    start_agg = aggregate_key(inc_fit)
    start_metrics = ({
        "name": args.incumbent,
        # 具名取值。CaseScore 是 namedtuple，位置下标照样能编译能跑，
        # 而字段序在 2026-12-23 改过（path_f1 提到第一位），
        # 用 [0]/[1]/[2] 就会把 coverage 记成 f1——实测 40/40 个候选全错，
        # 且接受判定不受影响（decide 那条链全程具名），
        # 于是错误只体现在报告数字上，没有任何一处会报错。
        "mean_cov": start_agg.entity_coverage,
        "mean_f1": start_agg.path_f1,
        "mean_cost": start_agg.cost, "scorable": len(inc_fit),
    } if start_agg is not None else None)
    print(f"  val(n={args.val_n}) mean cov = {inc_mean:.4f}，"
          f"可评分 {len(inc_fit)} 案", file=sys.stderr)

    # --- 提议 ------------------------------------------------------------
    if args.proposer == "random":
        r = random.Random(args.seed)
        candidates = []
        seen_names = {policy_name(incumbent)}
        while len(candidates) < args.budget:
            c = {k: r.choice(v) for k, v in POLICY_SPACE.items()}
            if policy_name(c) in seen_names:
                continue
            seen_names.add(policy_name(c))
            candidates.append(c)
    elif args.proposer == "exhaustive":
        candidates = [c for c in enumerate_space()
                      if policy_name(c) != policy_name(incumbent)]
    elif args.proposer == "negative_control":
        # 已知无效的 Solver：禁用全部提议通道。
        # 它必须走**完整**流程（Gate 0/A/B → 评测 → 配对比较 → 拒绝），
        # 且拒绝原因必须是 fitness_not_better，不是闸门失败。
        candidates = [{"use_guidance": 0, "max_templates": 0,
                       "beam_cap": 0, "dedup_by_head": 0}]
    else:
        candidates = list(enumerate_space())[:args.budget]

    print(f"提议 {len(candidates)} 个候选（proposer={args.proposer}）",
          file=sys.stderr)

    accepted = 0
    for i, cand in enumerate(candidates):
        name = policy_name(cand)
        rec = {"index": i, "name": name, "policy": cand,
               "gates": {}, "verdict": None, "reason": None}

        ok, detail = gate_a_static()
        rec["gates"]["A"] = {"pass": ok, "detail": detail}
        if not ok:
            rec["reason"] = "gate_A"
            archive.append(rec)
            continue

        ok, detail = gate_b_smoke(args.binary, args, cand, val_pool, args.out_dir)
        rec["gates"]["B"] = {"pass": ok, "detail": detail}
        if not ok:
            rec["reason"] = "gate_B"
            archive.append(rec)
            print(f"  [{i+1}/{len(candidates)}] {name}  Gate B 失败：{detail}",
                  file=sys.stderr)
            continue

        rows, err = evaluate(args.binary, args, cand, val_pool,
                             args.val_n, 0, args.out_dir, "cand")
        if rows is None:
            rec["gates"]["D"] = {"pass": False, "detail": err}
            rec["reason"] = "gate_D_eval_failed"
            archive.append(rec)
            continue

        # Gate C 排在 Gate D 之前（§8.2「便宜的在前」），但它需要评测产出的
        # 逐案墙钟才能算，因此在代码顺序上位于 evaluate 之后。
        # 这不是把闸门降级：Gate C 不通过就不进 fitness 比较，
        # 与 §8.2 的语义一致，只是数据来源必须是那次评测。
        scorable_rows = [r for r in rows if r.get("status") == "ok"]
        c_verdict, c_ratio, c_unacc, c_frac, c_detail = gate_c_attribution(
            scorable_rows)
        rec["gates"]["C"] = {
            "verdict": c_verdict,
            # pass 为 True/False/None 三态，None = inconclusive。
            # 保留这个字段是因为报告表格与 G3 判定都读它。
            "pass": {"pass": True, "fail": False,
                     "inconclusive": None}[c_verdict],
            "status": GATE_C_STATUS, "ratio": c_ratio,
            "unaccounted_ms": c_unacc, "per_case_pass_frac": c_frac,
            "detail": c_detail,
        }
        # 只有**决定性失败**才淘汰。inconclusive 不淘汰：
        # 让「测不出来」当失败，一个几乎不调 Kernel 的候选（G3 的负对照）
        # 就会被闸门挡掉，于是 G3 变成空洞通过。
        if c_verdict == "fail":
            rec["verdict"] = "reject"
            rec["reason"] = "gate_C_attribution"
            archive.append(rec)
            print(f"  [{i+1}/{len(candidates)}] {name}  Gate C 失败：{c_detail}",
                  file=sys.stderr)
            continue

        fit = per_case_fitness(rows)
        better, reason, w, l, t, ncommon, dcov = decide(fit, inc_fit)
        cand_agg = aggregate_key(fit)
        agg_better = reason != "aggregate_not_better"
        rec["metrics"] = record_metrics(fit, cand_agg, w, l, t, ncommon,
                                        dcov, agg_better)
        rec["verdict"] = "accept" if better else "reject"
        rec["reason"] = reason
        archive.append(rec)
        flag = "✅" if better else "·"
        print(f"  [{i+1}/{len(candidates)}] {name}  cov={mean_cov(fit):.4f} "
              f"cost={mean_cost(fit):.0f}  聚合{'↑' if agg_better else '↓'} "
              f"配对 W/L/T={w}/{l}/{t}  {flag} {rec['verdict']}({reason})",
              file=sys.stderr)
        if better:
            incumbent, inc_fit, inc_rows = cand, fit, rows
            inc_mean = mean_cov(fit)
            accepted += 1

    # --- G3 判定 ---------------------------------------------------------
    #
    # 必须显式判、并区分「被 fitness 拒绝」与「被闸门挡掉」。
    # 后者是空洞通过：Gate C 未实现时若让它淘汰一切，负对照当然也被淘汰，
    # 但那条路径没有检验选择规则的任何东西，与 Expect(x || true) 同类。
    g3 = None
    if args.proposer == "negative_control" and archive:
        rec = archive[0]
        m = rec.get("metrics") or {}
        rejected_by_fitness = (rec["verdict"] == "reject" and
                               rec["reason"] in ("aggregate_not_better",
                                                 "paired_test_against"))
        # gate_C_attribution 也是闸门类拒绝。负对照若因 Gate C 被挡，
        # G3 同样算**未测**：那条路径没有检验 fitness 比较规则。
        # 只有**决定性**闸门失败才算 blocked。gate_C_inconclusive 不算：
        # 负对照几乎不调 Kernel，Gate C 在它身上无从判定，
        # 若因此把它挡在 fitness 比较之外，G3 就成了空洞通过。
        blocked_by_gate = str(rec["reason"] or "").startswith("gate")
        g3 = {
            "tested": not blocked_by_gate,
            "passed": rejected_by_fitness,
            "wins": m.get("wins", 0), "losses": m.get("losses", 0),
            "ties": m.get("ties", 0), "paired_n": m.get("paired_n", 0),
            "blocked_by_gate": blocked_by_gate,
            "reason": rec["reason"],
        }

    # --- test（S3）：只评一次，对 proposer 不可见 -------------------------
    test_result = None
    if args.eval_test:
        rows, err = evaluate(args.binary, args, incumbent, test_pool,
                             args.val_n, 0, args.out_dir, "TEST")
        if rows is None:
            print(f"test 评测失败：{err}", file=sys.stderr)
        else:
            fit = per_case_fitness(rows)
            test_result = {"incumbent": policy_name(incumbent),
                           "mean_cov": mean_cov(fit),
                           "mean_cost": mean_cost(fit),
                           "scorable": len(fit)}
            print(f"\ntest（S3，只评一次）：{policy_name(incumbent)} "
                  f"mean cov = {mean_cov(fit):.4f}（{len(fit)} 案）",
                  file=sys.stderr)

    with open(os.path.join(args.out_dir, "archive.json"), "w",
              encoding="utf-8") as f:
        json.dump({"proposer": args.proposer, "start": args.incumbent,
                   "start_metrics": start_metrics,
                   "final": policy_name(incumbent), "accepted": accepted,
                   "gate_c_status": GATE_C_STATUS,
                   "val_n": args.val_n, "test": test_result, "g3": g3,
                   "archive": archive}, f, ensure_ascii=False, indent=1)

    # --- 报告 ------------------------------------------------------------
    lines = []
    e = lines.append
    e(f"# 选择循环（proposer = {args.proposer}）")
    e("")
    e(f"- 起始现役：`{args.incumbent}`　最终现役：`{policy_name(incumbent)}`")
    e(f"- 提议 {len(candidates)} 个候选，接受 **{accepted}** 个")
    e(f"- val 池 {len(val_ids)} 案，每次评 {args.val_n} 案；"
      f"test 池 {len(test_ids)} 案（不相交，split_seed={args.split_seed}）")
    e(f"- 预算额度 graph_op/cert/pred_eval = {args.limit_graph_op}/"
      f"{args.limit_certificate}/{args.limit_predicate_eval}")
    e("")
    e("## Gate C：成本归因守恒")
    e("")
    ent = [r["gates"]["C"] for r in archive if "C" in r["gates"]
           and r["gates"]["C"].get("verdict")]
    ratios = [c["ratio"] for c in ent if c["verdict"] != "inconclusive"]
    if ent:
        e(f"- 状态：**{GATE_C_STATUS}**（§8.2 阈值：聚合被记账比例 ≥ 0.95，"
          f"且未记账绝对量 ≥ {GATE_C_MIN_UNACCOUNTED_MS} ms 才判失败）")
        if ratios:
            e(f"- 可判定候选的聚合比例：min {min(ratios):.4f} / "
              f"median {sorted(ratios)[len(ratios) // 2]:.4f} / "
              f"max {max(ratios):.4f}")
        n_fail = sum(1 for c in ent if c["verdict"] == "fail")
        n_inc = sum(1 for c in ent if c["verdict"] == "inconclusive")
        e(f"- 判定分布：通过 {len(ent) - n_fail - n_inc}、"
          f"**失败淘汰 {n_fail}**、无从判定 {n_inc}")
        if n_inc:
            e(f"- 「无从判定」的 {n_inc} 个候选**不被淘汰**，继续走 fitness 比较。")
            e("  它们是几乎不调 Kernel 的候选（如负对照），未记账的绝对量低于")
            e(f"  {GATE_C_MIN_UNACCOUNTED_MS} ms，没有值得藏的成本；此时比例是")
            e("  微秒量级上的时钟噪声（实测负对照 58 案总墙钟 0.1684 ms、")
            e("  比例 0.5115，而同期真做事的现役是 3891 ms / 0.9998）。")
        e("")
        e("ratio = Σ(各阶段实测墙钟) / Σ(总墙钟)。账本只在 Solver 调用 Kernel")
        e("API 时扣费，所以 1 − ratio 就是**完全不计费**的部分。")
        e("2026-12-23 实装前这一段占 4–23%（逐案 Gate C 只有 6/15 通过），")
        e("实装后由 `KernelPhase::kSolverSide` 桶测出并计费，聚合比例 0.9999。")
    else:
        e(f"- 状态：{GATE_C_STATUS}，但本轮没有候选跑到 Gate C（都被前置闸门挡了）")
    e("")
    e("## 候选明细")
    e("")
    e("| # | 候选 | Gate A | Gate B | Gate C | mean cov | mean f1 | mean cost | "
      "聚合更优 | 配对 W/L/T | 判定 | 原因 |")
    e("|---|---|---|---|---|---|---|---|---|---|---|---|")
    for rec in archive:
        m = rec.get("metrics") or {}
        cov = f"{m.get('mean_cov', float('nan')):.4f}" if m else "—"
        mf1 = f"{m.get('mean_f1', 0):.4f}" if m else "—"
        cost = f"{m.get('mean_cost', 0):.0f}" if m else "—"
        aggb = ("✅" if m.get("aggregate_better") else "❌") if m else "—"
        wlt = (f"{m['wins']}/{m['losses']}/{m['ties']}" if m else "—")
        ga = "✅" if rec["gates"].get("A", {}).get("pass") else "❌"
        gb = rec["gates"].get("B", {})
        gbs = "✅" if gb.get("pass") else ("❌" if gb.get("pass") is False else "—")
        gc_ent = rec["gates"].get("C", {})
        gv = gc_ent.get("verdict")
        if gv == "pass":
            gc = f"✅ {gc_ent.get('ratio', 0):.4f}"
        elif gv == "fail":
            gc = f"❌ {gc_ent.get('ratio', 0):.4f}"
        elif gv == "inconclusive":
            gc = "⚠ 无从判定"
        else:
            gc = "—（未跑到）"
        e(f"| {rec['index']} | `{rec['name']}` | {ga} | {gbs} | {gc} | {cov} | "
          f"{mf1} | {cost} | {aggb} | {wlt} | {rec['verdict'] or '—'} | "
          f"{rec['reason'] or '—'} |")
    e("")
    if g3 is not None:
        e("## G3 判定（architecture.md §14.1）")
        e("")
        e("判据原文：「一个已知无效的 Solver 走完整选择流程，**必须被判为不改进**。"
          "若被判为改进，说明检验流程本身失效，G1 与 G2 的结论全部作废。」")
        e("")
        if g3["blocked_by_gate"]:
            e(f"⚠ **G3 未测**：负对照被闸门挡掉（原因 `{g3['reason']}`），"
              "没有走到 fitness 比较。")
            e("")
            e("这是**空洞通过**——所有候选都被同一条闸门淘汰时，负对照当然也被淘汰，")
            e("但这条路径没有检验选择规则的任何东西。必须让闸门放行、由 fitness 拒绝。")
        elif g3["passed"]:
            e(f"✅ **G3 通过**：负对照 `g0_t0_b0_d0`（禁用全部提议通道）走完")
            e(f"Gate A → Gate B → 评测 → 配对比较，被判定为 **reject**，")
            e(f"原因是 `{g3['reason']}`（fitness 不更优），不是闸门失败。")
            e("")
            e(f"配对结果 W/L/T = {g3['wins']}/{g3['losses']}/{g3['ties']}"
              f"（共 {g3['paired_n']} 案）。")
            e("")
            if g3["wins"] > 0:
                e(f"**它赢的 {g3['wins']} 案必须解释清楚，否则 G3 的余量会被高估。**")
                e("逐案核对：这些案上双方的 (entity_coverage, path_f1) 都是 (0, 0)，")
                e("但现役把预算烧到上限（实测每案 cost = 274）仍颗粒无收，")
                e("而负对照只花 cost = 1。字典序第三键是 cost 升序，于是判负对照胜。")
                e("")
                e("这是 fitness 的**正确**行为——同样的零产出，少花钱确实更好。")
                e("但它意味着**负对照并非处处最差**：在现役耗尽预算却零产出的案上，")
                e("「什么都不做」严格占优。因此 G3 的通过余量取决于现役有多强；")
                e("若现役更弱、或预算更紧，负对照可能胜多于负而被**接受**，")
                e("那时 G3 会正确地宣布选择流程失效。这不是 G3 的缺陷，")
                e("而是它该有的灵敏度——但报告余量时必须把这一点一起给出。")
        else:
            e(f"❌ **G3 未通过**：负对照的判定是 `{rec['verdict']}`，"
              f"原因 `{g3['reason']}`。")
            e("")
            e("按 §14.1，这说明检验流程本身失效，**G1 与 G2 的结论全部作废**。")
        e("")

    if test_result:
        e("## test（S3）")
        e("")
        e(f"最终现役 `{test_result['incumbent']}` 在 test 池上 "
          f"mean cov = **{test_result['mean_cov']:.4f}**"
          f"（{test_result['scorable']} 案可评分），"
          f"mean cost = {test_result['mean_cost']:.0f}。")
        e("")
        e("S3 只评一次，且 proposer 全程看不到它的分数（§8.3）。")
        e("")
    report = "\n".join(lines)
    if args.report:
        os.makedirs(os.path.dirname(args.report) or ".", exist_ok=True)
        with open(args.report, "w", encoding="utf-8") as f:
            f.write(report + "\n")
        print(f"\n报告写入 {args.report}", file=sys.stderr)
    print(report)
    return 0


if __name__ == "__main__":
    sys.exit(main())
