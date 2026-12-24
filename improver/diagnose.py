#!/usr/bin/env python3
"""诊断器：读上一代的表现统计 + 失败轨迹 + 账本 → 产出**一条** issue。

architecture.md §11 把诊断器列为 Improver 的四项支架之一：
「读失败轨迹 + 账本 → 产出一条 issue。对应 DGM 的 `diagnose_problem`
（更强模型、结构化 JSON 输出、解析失败重试）。」

它是 RSI 循环闭合的那一环：第 n+1 代必须由第 n 代的**测量结果**产生，
否则代际链是断的，「演化」就退化成「又写了一个 Solver」。

## 为什么只产一条 issue

同时改多处会让归因失效：分数变了也说不清是哪一处带来的。
这条约束写进输出的 `proposed_change`，也写进 llm_author 的 prompt
（§11 的 patch 语义本来就是「以 patch 形式落在父代之上」）。

## 为什么要有 --offline（规则诊断）

它是**诊断器自己的对照臂**。G2 问「随机搜索能不能替代 LLM 搜索」，
同一个问题也适用于诊断：如果一套手写规则就能从这些数字里读出正确的 issue，
那 LLM 诊断器的价值就没被证明。规则版是确定性的、可测的、不花额度的，
因此也是打通链路与写测试的那一版。

规则版的判据全部来自**可测量的量**，不含任何人工挑选的结论；
它按「对 fitness 主键的预期影响」排序，取第一条。

用法：
    # 规则诊断（离线、确定性）
    python3 improver/diagnose.py --results eval/lineage/gen0/results.tsv \\
        --src eval/lineage/gen0/solver.cc --offline \\
        --out eval/lineage/gen0/diagnosis.json

    # LLM 诊断
    python3 improver/diagnose.py --results ... --src ... --out ...
"""

import argparse
import collections
import csv
import json
import os
import statistics as st
import sys
import urllib.error
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import premises as premise_lib  # noqa: E402  同目录模块
from llm_client import resolve_api_key  # noqa: E402  同目录模块

csv.field_size_limit(10**9)

DEFAULT_MODEL = os.environ.get("DIAG_MODEL", "deepseek-chat")
DEFAULT_BASE_URL = os.environ.get("DIAG_BASE_URL", "https://api.deepseek.com")

# 喂给诊断器的失败样本数。给太多会稀释注意力，
# 给太少则看不出模式（例如「第 0 槽系统性不命中」需要跨案才成立）。
MAX_FAILURE_SAMPLES = 12


def fnum(row, key):
    try:
        return float(row.get(key) or 0.0)
    except ValueError:
        return 0.0


def load_results(path):
    with open(path, encoding="utf-8") as f:
        rows = list(csv.DictReader(
            (line for line in f if not line.startswith("#")), delimiter="\t"))
    return rows


def build_stats(rows):
    """从逐案结果算出统计包。这是诊断器的**全部**输入。

    刻意只放 Kernel 算出来的量（K1 分量、账本分量、Gate 结果、K2 违规）。
    不放任何 golden 内容本身：R2 要求 Improver 的 fitness 只能来自 Kernel 的
    客观测量，而 §8.3 要求 S3 的分数对 proposer 不可见——
    因此这里只接受 val 口径的结果文件，且不逐案回传 golden 实体名。
    """
    ok = [r for r in rows if r.get("status") == "ok"]
    if not ok:
        return None
    m = lambda k: st.mean([fnum(r, k) for r in ok])
    total = lambda k: sum(fnum(r, k) for r in ok)

    chains = [int(fnum(r, "chains")) for r in ok]
    slots = collections.Counter(r.get("slot_matched", "") for r in ok)
    # 逐槽命中率：slot_matched 是形如 "011" 的串，第 i 位表示第 i 槽是否命中。
    # 按位置聚合需要先看长度分布，因为槽数是变长的（2-hop 3 槽、3-hop 4 槽）。
    per_slot = collections.defaultdict(lambda: [0, 0])  # pos -> [命中数, 总数]
    for r in ok:
        for i, ch in enumerate(r.get("slot_matched", "")):
            per_slot[i][1] += 1
            if ch == "1":
                per_slot[i][0] += 1

    return {
        "cases_total": len(rows),
        "cases_scorable": len(ok),
        "cases_failed": sum(1 for r in rows if r.get("status") == "failed"),
        "cases_excluded": sum(1 for r in rows if r.get("status") == "excluded"),
        "k2_pass": sum(1 for r in ok if r.get("k2_ok") == "1"),
        "k2_violations": sorted({v for r in rows for v in
                                 (r.get("k2_violations") or "").split("|") if v}),
        "gate_c_pass": sum(1 for r in ok if r.get("gate_c_pass") == "1"),
        "budget_exhausted": sum(1 for r in ok
                                if r.get("budget_exhausted") == "1"),
        "mean_entity_coverage": round(m("entity_coverage"), 6),
        "mean_path_f1": round(m("path_f1"), 6),
        "mean_path_precision": round(m("path_precision"), 6),
        "mean_path_recall": round(m("path_recall"), 6),
        "mean_certified_target_coverage": round(
            m("certified_target_coverage"), 6),
        "mean_fitness_cost": round(m("fitness_cost"), 3),
        "matches_reference_path": sum(1 for r in ok
                                      if r.get("matches_reference_path") == "1"),
        "chains_total": sum(chains),
        "chains_mean": round(st.mean(chains), 2),
        "chains_max": max(chains),
        "cases_with_zero_chains": sum(1 for c in chains if c == 0),
        "chain_count_histogram": dict(sorted(
            collections.Counter(chains).items())),
        "slot_pattern_histogram": dict(sorted(slots.items())),
        "per_slot_hit_rate": {str(i): {"hit": v[0], "total": v[1],
                                       "rate": round(v[0] / v[1], 4)}
                              for i, v in sorted(per_slot.items())},
        "spent": {
            "graph_op": round(total("spent_graph_op"), 1),
            "model_call": round(total("spent_model_call"), 1),
            "predicate_eval": round(total("spent_predicate_eval"), 1),
            "certificate": round(total("spent_certificate"), 1),
            "invalidation": round(total("spent_invalidation"), 1),
        },
        "reserve_spent": {
            "predicate_eval": round(total("reserve_predicate_eval"), 1),
            "certificate": round(total("reserve_certificate"), 1),
            "wall_ms": round(total("reserve_wall"), 3),
        },
        "wall_ms_total": round(total("wall_ms"), 2),
        "phase_wall_ms": {
            "ground": round(total("phase_ground_ms"), 2),
            "certify": round(total("phase_certify_ms"), 2),
            "assemble": round(total("phase_assemble_ms"), 2),
            "finalize": round(total("phase_finalize_ms"), 2),
            "solver_side": round(total("phase_solver_side_ms"), 2),
        },
        "answer_text_chars": int(total("answer_text_len")),
        "answer_text_truncated_cases": sum(
            1 for r in ok if r.get("answer_text_truncated") == "1"),
    }


def failure_samples(rows, limit=MAX_FAILURE_SAMPLES):
    """挑失败样本。

    优先级：K2 违规 > 零链 > 预算耗尽且低分 > 低分。
    不随机抽：随机抽会漏掉 rare 但信息量大的失败形态
    （例如 K2 违规只有 1 案时，随机抽 12 案很可能抽不到它）。
    """
    def rank(r):
        if r.get("k2_violations"):
            return 0
        if r.get("status") == "failed":
            return 1
        if int(fnum(r, "chains")) == 0:
            return 2
        if r.get("budget_exhausted") == "1":
            return 3
        return 4

    scored = [r for r in rows if r.get("status") in ("ok", "failed")]
    scored.sort(key=lambda r: (rank(r), fnum(r, "path_f1")))
    keep = ("case_id", "status", "reason", "k2_ok", "k2_violations",
            "entity_coverage", "path_f1", "path_precision", "path_recall",
            "slots_matched", "slots_total", "slot_matched", "chains", "claims",
            "budget_exhausted", "spent_graph_op", "spent_certificate",
            "fitness_cost", "failure_reason")
    return [{k: r.get(k) for k in keep} for r in scored[:limit]]


# ---------------------------------------------------------------------------
# 规则诊断（--offline）
# ---------------------------------------------------------------------------
#
# 每条规则是 (判据, issue)。按「对 fitness 主键的预期影响」排序，取第一条命中。
# 主键是 path_f1（2026-12-23 起，见 architecture.md §15.9），
# 它是 precision 与 recall 的调和平均，因此**两端都有杠杆**；
# 但实测第 0 代 precision 0.1418 / recall 0.4804，precision 是短板，
# 抬它的边际收益更大（调和平均对短板敏感）。
# 规则版各 issue 依赖的前提。规则也要声明依赖并接受同一条核对，
# 否则「前提校验」只约束 LLM 臂，两个臂的严格程度就不一致，
# 而对照实验的结论会被这个不对称污染。
RULE_PREMISE_DEPS = {
    "over-generation": ["multiple_chains_per_target", "all_templates_share_head",
                        "precision_is_the_short_side"],
    "budget-misallocation": ["budget_binds", "zero_chain_cases_exhaust_budget"],
    "zero-yield-cases": ["template_var_types_unconstrained",
                         "zero_chain_cases_exhaust_budget"],
    "slot-imbalance": [],
    "k2-violation": ["k2_all_pass"],
    "no-issue-found": [],
}


# 规则版各 issue 的**后置条件**：改动生效后哪条前提应当翻转。
# 与 RULE_PREMISE_DEPS 一样，规则臂也要声明并接受同一条核对，
# 否则两个臂的严格程度不一致，对照实验的结论会被这个不对称污染。
RULE_EXPECTED_CHANGES = {
    # 去重生效后每案最多一条链 → multiple_chains_per_target 应翻转为 False，
    # 且 precision 短板应消失 → precision_is_the_short_side 翻转为 False。
    "over-generation": [
        {"id": "multiple_chains_per_target", "expected_holds": False,
         "why": "按 head 去重后每个目标只留一条链，chains_max 应为 1"},
        {"id": "precision_is_the_short_side", "expected_holds": False,
         "why": "precision 抬上来后不再是 recall 的一半以下"},
    ],
    "budget-misallocation": [
        {"id": "has_zero_chain_cases", "expected_holds": False,
         "why": "预算重新分配后不应再有跑完却零产出的案"},
    ],
    "zero-yield-cases": [
        {"id": "has_zero_chain_cases", "expected_holds": False,
         "why": "零链案是本 issue 的直接目标"},
    ],
    "slot-imbalance": [],
    "k2-violation": [
        {"id": "k2_all_pass", "expected_holds": True,
         "why": "合规性修好后 K2 应全过"},
    ],
    "no-issue-found": [],
}


def rule_diagnosis(stats, samples):
    issues = []

    prec = stats["mean_path_precision"]
    rec = stats["mean_path_recall"]
    chains_per_case = (stats["chains_total"] / max(stats["cases_scorable"], 1))
    exhausted_frac = (stats["budget_exhausted"] /
                      max(stats["cases_scorable"], 1))
    zero_frac = (stats["cases_with_zero_chains"] /
                 max(stats["cases_scorable"], 1))

    # 1. 过生成：precision 是短板，且链数远超案数
    if prec < 0.5 * rec and chains_per_case > 3.0:
        issues.append({
            "id": "over-generation",
            "priority": 1,
            "symptom": (
                f"path_precision 只有 {prec:.4f}，而 path_recall 是 {rec:.4f}"
                f"（precision 不足 recall 的一半）；平均每案产出 "
                f"{chains_per_case:.1f} 条链，最多 {stats['chains_max']} 条。"
                f"派生三元组里 {100 * (1 - prec):.0f}% 不在参考路径里。"),
            "evidence": {
                "mean_path_precision": prec,
                "mean_path_recall": rec,
                "mean_path_f1": stats["mean_path_f1"],
                "chains_total": stats["chains_total"],
                "cases_scorable": stats["cases_scorable"],
                "chains_mean": stats["chains_mean"],
                "chains_max": stats["chains_max"],
                "chain_count_histogram": stats["chain_count_histogram"],
                "budget_exhausted": stats["budget_exhausted"],
                "spent_graph_op": stats["spent"]["graph_op"],
            },
            "hypothesized_cause": (
                "Solver 把每个通过 Certify 的 grounding 都单独成一条链，"
                "既不按结论去重也不设 beam 上限。由于本案所有模板共享同一个 "
                "head（goal condition 的两个变元由 Observation::facts 定死），"
                "这些链的 head 三元组完全相同，于是派生三元组集里只有前件在变，"
                "而参考路径只含一条前件——多出来的全是 precision 的分母。"),
            "proposed_change": (
                "在把链加入 solution 之前做**一种**收敛：要么按 head 三元组去重"
                "（同一个结论只保留第一条链），要么给每个 anchor 设一个 beam 上限。"
                "两者选一个，不要同时上——同时改两处会让归因失效。"),
            "must_not_change": [
                "不得改 K1/K2 的任何定义或阈值（属 Kernel，R3 红线）",
                "不得减少 RequestGuidance 的调用来省钱（那是在削弱提议通道）",
                "不得跳过 Finalize，也不得返回与定稿值不同的 Solution",
                "不得给 kWall 记账（Kernel 独家记墙钟）",
            ],
            "expected_effect": (
                f"precision 从 {prec:.4f} 抬向 recall 的量级（{rec:.4f}），"
                f"由于主键 path_f1 是两者的调和平均、对短板敏感，"
                f"f1 预期显著上升；同时链数与 graph_op 下降，cost 键也改善。"),
            "non_no_op_argument": (
                f"区分键是「链是否已有一条同 head 三元组的代表」，"
                f"它在同一 anchor 的多条链之间**必然**取值不同"
                f"（实测每案平均 {chains_per_case:.1f} 条链、最多 "
                f"{stats['chains_max']} 条，而 head 三元组由 "
                f"observation.facts 唯一确定、全案相同）。"
                f"因此保留第一条、跳过其余，会把 chains 从 "
                f"{stats['chains_total']} 降到约等于可评分案数，"
                f"这个可观测量必然改变。"),
        })

    # 2. 预算错配：大量案耗尽预算但 recall 仍低
    if exhausted_frac > 0.5 and rec < 0.6:
        issues.append({
            "id": "budget-misallocation",
            "priority": 2,
            "symptom": (
                f"{stats['budget_exhausted']}/{stats['cases_scorable']} 案"
                f"（{100 * exhausted_frac:.0f}%）耗尽搜索预算，"
                f"但 path_recall 只有 {rec:.4f}。钱花完了，该找到的没找到。"),
            "evidence": {
                "budget_exhausted": stats["budget_exhausted"],
                "cases_scorable": stats["cases_scorable"],
                "mean_path_recall": rec,
                "spent": stats["spent"],
                "phase_wall_ms": stats["phase_wall_ms"],
            },
            "hypothesized_cause": (
                "预算被平摊到所有模板与所有 grounding 上，没有优先级；"
                "先跑的模板吃光额度，后面的模板根本没机会 Ground。"),
            "proposed_change": (
                "**不要**提议「按关系频次排序模板」：SchemaView 只暴露 "
                "edge_types() 与全局 edge_count()，没有按关系的计数，"
                "该键在运行期无从计算（见前提 schema_exposes_per_relation_counts）。"
                "也不要提议任何依赖「模板彼此可区分」的排序——本数据集上 "
                "16 个模板的 head 全同、前件关系与 observation.facts 的标签"
                "交集为空，多数静态键都会恒定（第 2 代就是这么变成 no-op 的）。"
                "改走**不依赖区分键**的机制：给单次 Ground 设扩展上限、"
                "按模板分阶段配额（例如每个模板最多用剩余额度的 1/k，"
                "k 为尚未尝试的模板数）、或在预算接近耗尽时为尚未尝试的模板"
                "保留余量。三者都只依赖计数与余额，不依赖模板之间的差异。"),
            "must_not_change": [
                "不得改预算额度（那是 Instance 声明，Improver 与 Solver 都不可写）",
                "不得用 golden 信息排序（Gate A 会拒，且那是作弊）",
            ],
            "expected_effect": "同样的预算下 recall 上升。",
            "non_no_op_argument": (
                "分阶段配额只依赖「剩余额度」与「尚未尝试的模板数」这两个"
                "运行期可得的量，不依赖模板之间是否可区分，因此键**不会恒定**。"
                f"可观测量：零链案数（当前 {stats['cases_with_zero_chains']} 案）"
                "应下降、单次 Ground 的 spent_graph_op 上界应变小、"
                "每案实际被 Ground 的模板数应上升。"),
        })

    # 3. 零链案：跑了但什么都没产出
    if zero_frac > 0.1:
        issues.append({
            "id": "zero-yield-cases",
            "priority": 3,
            "symptom": (
                f"{stats['cases_with_zero_chains']}/{stats['cases_scorable']} 案"
                f"（{100 * zero_frac:.0f}%）产出 0 条链。"),
            "evidence": {
                "cases_with_zero_chains": stats["cases_with_zero_chains"],
                "slot_pattern_histogram": stats["slot_pattern_histogram"],
                "samples": samples[:5],
            },
            "hypothesized_cause": (
                "这些案上 Ground 没有产出 kLocallyChecked 的应用，"
                "可能是模板的类型约束与实际顶点类型不符，"
                "或 head 绑定没能从 Observation::facts 读出来。"),
            "proposed_change": (
                "先区分两种成因再改：若 head 绑定失败，检查是否漏了 "
                "ParseEdgeFactId 的标签比对；若是类型约束过紧，"
                "考虑放宽模板的 var_types（这属提议侧，需在 Solver 里过滤）。"),
            "must_not_change": ["不得伪造 grounding 或绕过 Ground 直接申请证书"],
            "expected_effect": "零链案数下降，entity_coverage 上升。",
            "non_no_op_argument": (
                f"可观测量是零链案数（当前 {stats['cases_with_zero_chains']}）"
                "与 spent_certificate；只要成因被正确识别，两者必然改变。"),
        })

    # 4. 逐槽命中不均：某一槽系统性不中
    per_slot = stats["per_slot_hit_rate"]
    if per_slot:
        rates = {k: v["rate"] for k, v in per_slot.items() if v["total"] >= 5}
        if rates:
            lo = min(rates, key=rates.get)
            hi = max(rates, key=rates.get)
            if rates[hi] - rates[lo] > 0.3:
                issues.append({
                    "id": "slot-imbalance",
                    "priority": 4,
                    "symptom": (
                        f"golden 实体槽的命中率极不均：第 {hi} 槽 "
                        f"{rates[hi]:.2f}，第 {lo} 槽只有 {rates[lo]:.2f}。"),
                    "evidence": {"per_slot_hit_rate": per_slot,
                                 "slot_pattern_histogram":
                                     stats["slot_pattern_histogram"]},
                    "hypothesized_cause": (
                        f"第 {lo} 槽对应的实体类型没有被任何模板的前件覆盖到，"
                        "或该槽在路径中的位置需要多跳组装而当前只做单跳。"),
                    "proposed_change": (
                        f"针对第 {lo} 槽补一条能到达它的推理路径"
                        "（多跳组装或换前件关系），而不是继续加宽单跳探索。"),
                    "must_not_change": ["不得读 golden 来决定绑哪个顶点"],
                    "expected_effect": "弱槽命中率上升，entity_coverage 上升。",
                    "non_no_op_argument": (
                        "可观测量是 per_slot_hit_rate 里弱槽的命中率；"
                        "补上能到达该槽的路径必然改变它。"),
                })

    # 5. K2 违规
    if stats["k2_violations"]:
        issues.insert(0, {
            "id": "k2-violation",
            "priority": 0,
            "symptom": f"K2 出现违规：{stats['k2_violations']}",
            "evidence": {"k2_violations": stats["k2_violations"],
                         "k2_pass": stats["k2_pass"],
                         "cases_scorable": stats["cases_scorable"]},
            "hypothesized_cause": "输出契约未满足，见 contract.md §5。",
            "proposed_change": "先修合规性，再谈分数：K2 不过的案直接不可评分。",
            "must_not_change": ["不得靠少注册 claim 来绕过检查"],
            "expected_effect": "K2 通过率回到 100%。",
            "non_no_op_argument": "可观测量是 k2_violations 与 k2_pass。",
        })

    if not issues:
        return {
            "id": "no-issue-found",
            "priority": 99,
            "symptom": "规则诊断没有找到明显问题。",
            "evidence": {"mean_path_f1": stats["mean_path_f1"],
                         "mean_entity_coverage": stats["mean_entity_coverage"]},
            "hypothesized_cause": "当前策略在本空间里可能已接近局部最优。",
            "proposed_change": "原样保留，或换一个正交的方向（如多跳组装）。",
            "must_not_change": [],
            "expected_effect": "无。",
            "non_no_op_argument": "不适用（本 issue 声称无可改进）。",
        }
    issues.sort(key=lambda x: x["priority"])
    return issues[0]


# ---------------------------------------------------------------------------
# LLM 诊断
# ---------------------------------------------------------------------------

DIAG_PROMPT = """你在诊断一个图溯因推理 Solver 的**上一代**表现，产出一条改进 issue。

## 它能改什么（演化面）
提议通道的选择与排序、objection 的构造与排序、攻防预算切分、
beam 宽度与质量阈值、链的组装方式（单跳/多跳）、去重策略、答案合成的组织方式、
内部度量的实现。

## 它不能改什么（红线，违反即淘汰）
K1/K2 的定义与阈值、预算额度、Instance 声明、golden 的任何内容。
它只能经 `SolverApi` 与 Kernel 交互，不得 include `harness_api.h`，
不得自带裁决逻辑，不得给 kWall 记账。

## 当前 fitness
字典序 **path_f1 → entity_coverage → cost**（f1 是 precision 与 recall 的
调和平均；cost 越小越好）。K2 是 pass/fail 门槛，不过则该案不可评分。

## 已由程序核对过的前提（**这是本 prompt 里最硬的一段**）
下面每条都是从数据集与上一代评测结果**直接算出来**的命题，不是推测。
每条都写明「若成立意味着什么」，其中很多条的作用正是**排除某些解释**。

<premises>
{premises}
</premises>

**硬性要求**：你的 `hypothesized_cause` 不得与上面任何一条「✅ 成立」的含义相冲突。
若你想假设某个代码分支会触发，先在上面找它是否被标为不可达；
标了不可达就是不可达——那是从 300 个案例的数据里数出来的，不是猜的。

上一代曾经出过一次这样的错误，代价是一整代：诊断假设
「head 绑定失败 → 退回兜底绑定 → Ground 空转烧预算」，
而 `obs_fact_label_equals_goal` 与 `single_anchor_per_case` 两条前提
已经证明绑定从不失败、且每案只有 1 个 anchor（循环换序因此是 no-op）。
那一代编译过、闸门全过、K2 全过，而 38 个实质字段与父代逐位相同。

## 上一代的统计（全部由 Kernel 算出，不含 golden 内容）
<stats>
{stats}
</stats>

## 失败样本（按信息量排序，不是随机抽的）
<samples>
{samples}
</samples>

## 上一代源码
<source>
{src}
</source>

请产出**恰好一条** issue。只输出 JSON，不要任何解释文字，格式：

{{
  "id": "短横线连接的英文标识",
  "symptom": "用上面的数字说明现象，必须引用具体数值",
  "evidence": {{"键": "从 stats/samples 里取的值"}},
  "hypothesized_cause": "机制层面的原因，指向源码里的具体位置",
  "depends_on_premises": ["从 <premises> 的 id 里选，列出你的因果假设所依赖的前提"],
  "expected_premise_changes": [
    // 两种形式，二选一：
    // (a) 布尔翻转：{{"id": "...", "expected_holds": true 或 false, "why": "..."}}
    // (b) 定量阈值：{{"id": "...",
    //                "expected": {{"field": "该探针 value 里的字段名",
    //                              "op": "<=" | ">=" | "<" | ">" | "==",
    //                              "value": 数字}},
    //                "why": "..."}}
  ],
  "non_no_op_argument": "为什么这个改动**一定会改变行为**，以及哪个可观测的量会随之不同",
  "proposed_change": "一处、且只有一处改动。同时改多处会让归因失效",
  "must_not_change": ["这一条改动不得触碰的东西"],
  "expected_effect": "预期哪个指标往哪个方向变，量级多少"
}}

`depends_on_premises` 是**从给定清单里选**，不是自己发明。
它会被程序逐条核对：任何一条被选中却实测「❌ 不成立」的前提，
都会让这条 issue 被驳回并重试。留空表示你认为因果假设不依赖任何可核对的前提
——那会被记为 unverifiable，同样不采纳。

`non_no_op_argument` 是必填项，它针对的是一类具体的失败：**改法依赖某个
区分键，而那个键在待区分的对象上恒定**。第 2 代就栽在这里——它提议
「按 head 标签与前件标签对 observation.facts 的匹配度排序模板」，
但 16 个模板的 head 全是同一个谓词（`all_templates_share_head` 成立），
而它们的前件关系与 observation.facts 里唯一出现的关系交集为空，
于是排序键的两个分量都是常数，稳定排序保持原序，整代是 no-op。
所以：如果你的改动涉及**排序、过滤、去重、择一**，必须说明
(a) 区分键是什么，(b) 它在哪两个对象上取不同的值、依据是哪条前提或哪个观测量。
说不出来就是 no-op。
另外注意 `<premises>` 里的 `schema_exposes_per_relation_counts`：
它若为 ❌，说明 Solver 拿不到按关系的边频次，任何「按频次排序」的改法
都无从计算，不要提。

`expected_premise_changes` 是**后置条件**：你的改动若真的生效，
哪些可观测量应当变成什么。它与 depends_on_premises 的分工是——
后者是「我假设什么为真」，前者是「我声称会让什么变成真」。
评测之后会重算探针并核对；没达到就说明**声称的机制没有发生作用**，
即使分数因为别的原因变了也不算这一代的功劳。

⚠ **优先用定量形式 (b)，布尔形式 (a) 的粒度常常是错的。**
真实案例：第 4 代的诊断在文字里预测「budget_exhausted 从 37/51 降到约
15~20」，却把后置条件声明成 `budget_binds → False`（即降到 0）。
实际降到 10/51——机制**完全按文字描述发生了**，质量逐位不变而 cost 降 23.4%，
是一次真正的 Pareto 改进；但布尔条件没翻转，于是它被误判为「机制未确认」
而拒绝。**「下降但不翻转」这类预测用布尔表达不了**，
所以只要你的预测是「某个量变大/变小到某个程度」，就用 (b) 写出那个程度。
只有当你确实预测某条命题的真假会翻转时，才用 (a)。

⚠ 声明 depends_on_premises 里某条为「✅ 成立」**不等于**它支持你的改法。
第 2 代就栽在这里：它声明依赖 `all_templates_share_head`（成立），
并提议「按 head 标签与前件标签对 observation.facts 的匹配度排序模板」——
而这条前提成立恰恰意味着 16 个模板的 head 标签**全同**，
排序键的第一个分量是常数；observation.facts 里只有 goal condition 那一条边，
与任何模板的前件关系交集为空，第二个分量也是常数。
排序键恒定 → 稳定排序保持原序 → **整代是 no-op**。
所以：如果你的改动依赖「某些东西彼此不同」，必须先确认它们真的不同；
一条成立的前提可能正是**否证**你改法的那一条。

要求：
- symptom 必须引用具体数值，不得写「表现不佳」这类无法核对的话。
- proposed_change 只能是**一处**改动。若你认为有多处问题，挑对
  path_f1 影响最大的那一处。
- 不得提议放宽任何红线来「提高分数」。
- 若你判断上一代已无可改进，就如实说，并把 proposed_change 写成
  「原样保留」加理由。
"""


def call_llm(prompt, model, base_url, api_key, temperature):
    url = base_url.rstrip("/") + "/chat/completions"
    body = json.dumps({
        "model": model,
        "messages": [{"role": "user", "content": prompt}],
        "temperature": temperature,
        # 结构化输出。解析失败重试（§11 明确要求），
        # 而不是退回规则诊断——静默退回会让「LLM 诊断」这一臂
        # 实际上跑的是规则版，而报告里看不出来。
        "response_format": {"type": "json_object"},
    }).encode("utf-8")
    req = urllib.request.Request(
        url, data=body,
        headers={"Content-Type": "application/json",
                 "Authorization": f"Bearer {api_key}"},
        method="POST")
    with urllib.request.urlopen(req, timeout=600) as resp:
        payload = json.load(resp)
    return payload["choices"][0]["message"]["content"]


def extract_json(text):
    text = text.strip()
    if text.startswith("```"):
        text = text.split("```")[1]
        if text.startswith("json"):
            text = text[4:]
    begin, end = text.find("{"), text.rfind("}")
    if begin < 0 or end <= begin:
        raise ValueError(f"输出里找不到 JSON 对象：{text[:200]!r}")
    return json.loads(text[begin:end + 1])


REQUIRED_ISSUE_KEYS = ("id", "symptom", "hypothesized_cause",
                       "proposed_change", "expected_effect",
                       # non_no_op_argument 是第 2 代 no-op 之后加的必填项：
                       # 它强制诊断器说明「区分键为什么会变」，
                       # 而这正是第 2 代答不出来的那个问题。
                       "non_no_op_argument")
# depends_on_premises 单独校验（它是列表且要拿去核对），不在字符串键里


def validate_issue(issue):
    """结构校验。缺键就重试，不填默认值。

    填默认值会让「LLM 没给出可执行的改动」与「给出了」在下游不可区分，
    而 llm_author 会把 proposed_change 直接塞进 prompt。
    """
    problems = []
    if not isinstance(issue, dict):
        return ["issue 不是 JSON 对象"]
    for k in REQUIRED_ISSUE_KEYS:
        v = issue.get(k)
        if not isinstance(v, str) or not v.strip():
            problems.append(f"缺 {k} 或它不是非空字符串")
    for k in ("evidence", "must_not_change"):
        if k not in issue:
            problems.append(f"缺 {k}")
    epc = issue.get("expected_premise_changes")
    if not isinstance(epc, list) or not epc:
        problems.append("expected_premise_changes 缺失或为空"
                        "（没有后置条件就无法核对「声称的机制是否真的发生」）")
    else:
        for e in epc:
            if not isinstance(e, dict) or "id" not in e:
                problems.append(f"expected_premise_changes 的项缺 id：{e}")
                break
            has_bool = isinstance(e.get("expected_holds"), bool)
            q = e.get("expected")
            has_quant = (isinstance(q, dict) and "field" in q and "op" in q
                         and "value" in q)
            if not has_bool and not has_quant:
                problems.append(
                    f"后置条件 {e.get('id')} 既没有布尔 expected_holds、"
                    "也没有定量 expected{{field,op,value}}")
                break
            if has_quant and q.get("op") not in ("<=", ">=", "<", ">", "=="):
                problems.append(f"未知的比较符 {q.get('op')!r}")
                break
    dep = issue.get("depends_on_premises")
    if not isinstance(dep, list) or not dep:
        problems.append("depends_on_premises 缺失或为空（留空即 unverifiable，"
                        "无法核对的因果假设不采纳）")
    elif not all(isinstance(x, str) and x for x in dep):
        problems.append("depends_on_premises 必须是非空字符串列表")
    return problems


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--results", required=True)
    ap.add_argument("--src", required=True)
    ap.add_argument("--cases", required=True, help="case IR，供前提探针使用")
    ap.add_argument("--guidance", required=True,
                    help="guidance 缓存，供前提探针使用")
    ap.add_argument("--search-budget-graph-op", type=float, default=0.0,
                    help="kGraphOp 的搜索预算额度（limit × (1 − B_s 比例)）")
    ap.add_argument("--budget-scaled-results", default="",
                    help="把零链案在放大预算下重跑的结果 TSV。给了才能判定"
                         "零链案的成因是「预算饿死」还是「没有可用模板」——"
                         "只看原预算下的输出分不出这两者")
    ap.add_argument("--out", required=True)
    ap.add_argument("--offline", action="store_true",
                    help="用规则诊断，不调 LLM（确定性、可测、不花额度）")
    ap.add_argument("--retries", type=int, default=2)
    ap.add_argument("--model", default=DEFAULT_MODEL)
    ap.add_argument("--base-url", default=DEFAULT_BASE_URL)
    ap.add_argument("--api-key-env", default="",
                    help="显式指定 API key 的环境变量名。默认按 --base-url 的宿主"
                         "自动选（deepseek→DEEPSEEK_API_KEY、dashscope/aliyuncs→"
                         "DASHSCOPE_API_KEY）；接其他服务商时用本项")
    ap.add_argument("--temperature", type=float, default=0.3)
    ap.add_argument("--save-raw", default="")
    args = ap.parse_args()

    rows = load_results(args.results)
    stats = build_stats(rows)
    if stats is None:
        print("结果文件里没有可评分案，无法诊断", file=sys.stderr)
        return 1
    samples = failure_samples(rows)
    with open(args.src, encoding="utf-8") as f:
        src = f.read()

    # 前提探针：把可判定的命题交给程序判定，不依赖模型自觉。
    probe_list = premise_lib.all_probes(
        args.cases, args.guidance, args.results,
        args.budget_scaled_results or None,
        args.search_budget_graph_op or None)
    premise_text = premise_lib.format_for_prompt(probe_list)
    n_hold = sum(1 for p in probe_list if p.holds is True)
    n_ref = sum(1 for p in probe_list if p.holds is False)
    print(f"前提探针：{len(probe_list)} 条（成立 {n_hold}、不成立 {n_ref}、"
          f"事实 {len(probe_list) - n_hold - n_ref}）", file=sys.stderr)

    out = {
        "source": "rules" if args.offline else f"llm:{args.model}",
        "stats": stats,
        "failure_samples": samples,
        "premises": [p.to_dict() for p in probe_list],
        "issue": None,
        "attempts": 0,
        "parse_errors": [],
        "premise_refutations": [],
    }

    if args.offline:
        out["issue"] = rule_diagnosis(stats, samples)
        out["attempts"] = 1
        out["issue"].setdefault("depends_on_premises",
                                RULE_PREMISE_DEPS.get(out["issue"]["id"], []))
        out["issue"].setdefault("expected_premise_changes",
                                RULE_EXPECTED_CHANGES.get(out["issue"]["id"], []))
    else:
        # key 必须**跟随 base_url**，不能用固定优先级挑一个：诊断器与作者要能用
        # 不同服务商的模型（模型分离），拿错 key 会得到 401，看起来像「模型不可用」。
        api_key, key_src = resolve_api_key(args.base_url, args.api_key_env)
        if not api_key:
            print(f"拿不到 API key：{key_src}\n"
                  "用 --offline 跑规则诊断，或设置对应的 key / 用 --api-key-env 指定",
                  file=sys.stderr)
            return 2
        prompt = DIAG_PROMPT.format(
            premises=premise_text,
            stats=json.dumps(stats, ensure_ascii=False, indent=1),
            samples=json.dumps(samples, ensure_ascii=False, indent=1),
            src=src)
        out["prompt_chars"] = len(prompt)
        raw_all = []
        # 被证伪的前提会连同反证一起追加到 prompt 里重试。
        # 追加而不是重问：重问会得到同样风格的猜测，
        # 而明确告知「你上一条依赖的 X 实测不成立，含义是 Y」才有信息量。
        extra = ""
        for attempt in range(args.retries + 1):
            out["attempts"] = attempt + 1
            try:
                raw = call_llm(prompt + extra, args.model, args.base_url,
                               api_key, args.temperature)
            except urllib.error.HTTPError as exc:
                msg = (f"HTTP {exc.code}: "
                       f"{exc.read().decode('utf-8', 'replace')[:300]}")
                out["parse_errors"].append(msg)
                print(msg, file=sys.stderr)
                continue
            except (urllib.error.URLError, TimeoutError) as exc:
                out["parse_errors"].append(f"网络失败：{exc}")
                print(f"网络失败：{exc}", file=sys.stderr)
                continue
            raw_all.append(raw)
            try:
                issue = extract_json(raw)
            except (ValueError, json.JSONDecodeError) as exc:
                out["parse_errors"].append(f"解析失败：{exc}")
                print(f"解析失败（第 {attempt + 1} 次）：{exc}", file=sys.stderr)
                continue
            problems = validate_issue(issue)
            if problems:
                out["parse_errors"].append("结构不合格：" + "; ".join(problems))
                print(f"结构不合格（第 {attempt + 1} 次）：{problems}",
                      file=sys.stderr)
                continue
            # 前提核对：声明的前提里有实测不成立的 → 驳回重试
            declared = issue.get("depends_on_premises") or []
            okp, refuted, unknown, non_bool = premise_lib.refute(
                probe_list, declared)
            issue["premise_check"] = {
                "declared": declared,
                "refuted": [p.id for p in refuted],
                "unknown_ids": unknown,
                "non_boolean": [p.id for p in non_bool],
                "verdict": ("pass" if okp else
                            ("refuted" if refuted else "unknown_premise")),
            }
            if not okp:
                msgs = []
                for pr in refuted:
                    msgs.append(f"- {pr.id}：实测**不成立**。"
                                f"实测值 {json.dumps(pr.value, ensure_ascii=False)}。"
                                f"含义：{pr.if_false}")
                for u in unknown:
                    msgs.append(f"- {u}：不在前提清单里。前提只能从 "
                                f"<premises> 的 id 中选，不得发明。")
                out["premise_refutations"].append(
                    {"attempt": attempt + 1, "issue_id": issue.get("id"),
                     "refuted": [p.id for p in refuted], "unknown": unknown})
                extra = ("\n\n## 你上一条 issue 被驳回\n\n"
                         f"id: {issue.get('id')}\n"
                         f"它声明依赖的前提里有不成立或无法识别的：\n"
                         + "\n".join(msgs)
                         + "\n\n请重新诊断。若你认为现象仍然存在，"
                           "必须给出一个与上述前提**不冲突**的因果假设；"
                           "若找不到，就如实说明「无可诊断的问题」。")
                print(f"前提被证伪（第 {attempt + 1} 次）："
                      f"refuted={[p.id for p in refuted]} unknown={unknown}",
                      file=sys.stderr)
                continue
            out["issue"] = issue
            break
        if args.save_raw:
            with open(args.save_raw, "w", encoding="utf-8") as f:
                f.write("\n\n===== attempt =====\n\n".join(raw_all))
        if out["issue"] is None:
            print(f"LLM 诊断 {out['attempts']} 次都没产出合格 issue。"
                  "**不退回规则诊断**——静默退回会让「LLM 臂」实际跑的是规则版，"
                  "而报告里看不出来。", file=sys.stderr)
            os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
            with open(args.out, "w", encoding="utf-8") as f:
                json.dump(out, f, ensure_ascii=False, indent=1)
            return 1

    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False, indent=1)

    issue = out["issue"]
    print(f"诊断来源：{out['source']}　尝试 {out['attempts']} 次", file=sys.stderr)
    print(f"\nissue id: {issue['id']}", file=sys.stderr)
    print(f"现象：{issue['symptom']}", file=sys.stderr)
    print(f"成因：{issue['hypothesized_cause']}", file=sys.stderr)
    print(f"改动：{issue['proposed_change']}", file=sys.stderr)
    print(f"预期：{issue['expected_effect']}", file=sys.stderr)
    print(json.dumps({"out": args.out, "issue_id": issue["id"],
                      "source": out["source"]}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
