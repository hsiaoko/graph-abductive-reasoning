#!/usr/bin/env python3
"""代际比较器：判定第 n+1 代是否改进了第 n 代，并识别 no-op 代。

这是**代码空间**上的选择步骤，与 `tools/run_select.py` 的 `decide()` 同规则
（聚合严格更优 **且** 配对检验不反对，§8.1 第 4 步），但对象不同：
run_select 比的是四个旋钮的格点，这里比的是两份 `.cc`。

## 为什么必须有 no-op 检测

2026-12-23 第 1 代实测：LLM 诊断器给出的 issue 因果前提是
「`BindHeadFromFacts` 绑定失败 → 退回 root_var→anchor → Ground 空转烧预算」，
LLM_author 忠实照它改了（循环换序 + 加前置过滤），编译过、Gate A/0 过、
K2 与 Gate C 全过——而**每个指标与父代逐位相同**，51 案配对 W=0 L=0 T=51。

前提之所以错：实测 300/300 案的 OBS_FACT 标签恒等于 goal condition、
anchor 恒为该边的宾语，因此 head 的两个变元总能绑出来，绑定从不失败；
而每案只有 1 个 anchor，循环换序也不改变任何枚举结果。

没有 no-op 检测的话，这一代会被记成「accepted/rejected 因为分数没变」，
而真正该记下来的是**这一代的预算完全白花、且诊断的前提被数据证伪**。
两者的处置不同：前者只要再试一次，后者要回头修诊断器。

用法：
    python3 improver/compare_generations.py \\
        --parent eval/lineage/gen0/results.tsv \\
        --child  eval/lineage/gen1_rules/results.tsv \\
        --out    eval/lineage/gen1_rules/verdict.json
"""

import argparse
import csv
import json
import os
import statistics as st
import sys

csv.field_size_limit(10**9)

# 参与比对的实质字段。**刻意排除**墙钟类（wall_ms / kernel_wall_ms /
# phase_* / gate_c_accounted_ratio）与答案文本类（answer_text*）：
# 前者是真实计时，两次运行必然有抖动；后者取决于 claim_text 的排版，
# 第 0 代与离线基线就差 5.62 倍长度而推理内容完全相同。
# 把它们算进「逐位相同」会让 no-op 检测永远报「有变化」，
# 于是真正的 no-op 反而漏检。
SUBSTANTIVE_FIELDS = (
    "status", "reason", "k2_ok", "k2_violations", "has_golden",
    "entity_coverage", "slots_matched", "slots_total", "slot_matched",
    "path_precision", "path_recall", "path_f1", "matches_reference_path",
    "valid_alternative", "certified_target_coverage", "anchors_certified",
    "anchors_total", "fitness_entity_coverage", "fitness_path_f1",
    "fitness_cost", "fitness_scorable", "guidance_calls", "guidance_fallbacks",
    "guidance_rejected", "chains", "claims", "budget_exhausted",
    "spent_graph_op", "spent_model_call", "spent_predicate_eval",
    "spent_certificate", "spent_invalidation",
    "reserve_graph_op", "reserve_model_call", "reserve_predicate_eval",
    "reserve_certificate", "reserve_invalidation",
    "gate_c_pass",
)

# 文本类字段单独报：它们变了不代表推理变了（claim_text 的排版），
# 但也不该完全忽略——答案文本是交付物的一部分。
TEXT_FIELDS = ("answer_text_len",)


def fnum(row, key):
    try:
        return float(row.get(key) or 0.0)
    except ValueError:
        return 0.0


def load(path):
    with open(path, encoding="utf-8") as f:
        rows = list(csv.DictReader(
            (line for line in f if not line.startswith("#")), delimiter="\t"))
    by_case = {r["case_id"]: r for r in rows}
    ok = {cid: r for cid, r in by_case.items() if r.get("status") == "ok"}
    return rows, by_case, ok


def aggregate(ok):
    """聚合 fitness 键：(path_f1, entity_coverage, cost)，与 Kernel 的
    FitnessKey 同序（2026-12-23 起 path_f1 是主键，见 §15.9）。"""
    if not ok:
        return None
    rows = list(ok.values())
    m = lambda k: st.mean([fnum(r, k) for r in rows])
    return {"path_f1": m("path_f1"), "entity_coverage": m("entity_coverage"),
            "cost": m("fitness_cost"), "n": len(rows)}


def better(a, b):
    """字典序：path_f1 降 → entity_coverage 降 → cost 升。"""
    if a is None or b is None:
        return None
    if a["path_f1"] != b["path_f1"]:
        return a["path_f1"] > b["path_f1"]
    if a["entity_coverage"] != b["entity_coverage"]:
        return a["entity_coverage"] > b["entity_coverage"]
    return a["cost"] < b["cost"]


def compare(parent_path, child_path):
    _, p_all, p_ok = load(parent_path)
    _, c_all, c_ok = load(child_path)

    common = sorted(set(p_all) & set(c_all), key=lambda x: (len(x), x))
    if not common:
        return {"error": "两份结果没有共同案例，无法配对比较"}

    # 逐案配对，只在双方都可评分的案上比
    paired = [cid for cid in common
              if cid in p_ok and cid in c_ok]
    key = lambda r: (fnum(r, "path_f1"), fnum(r, "entity_coverage"),
                     -fnum(r, "fitness_cost"))
    wins = [c for c in paired if key(c_ok[c]) > key(p_ok[c])]
    losses = [c for c in paired if key(c_ok[c]) < key(p_ok[c])]
    ties = [c for c in paired if key(c_ok[c]) == key(p_ok[c])]

    # no-op 检测：实质字段逐案逐字段相同
    diff_fields = {}
    for cid in common:
        for f in SUBSTANTIVE_FIELDS:
            if p_all[cid].get(f) != c_all[cid].get(f):
                diff_fields.setdefault(f, []).append(cid)
    text_diff = {}
    for cid in common:
        for f in TEXT_FIELDS:
            if p_all[cid].get(f) != c_all[cid].get(f):
                text_diff.setdefault(f, []).append(cid)

    is_no_op = not diff_fields
    p_agg, c_agg = aggregate(p_ok), aggregate(c_ok)
    agg_better = better(c_agg, p_agg)

    if is_no_op:
        # no-op 优先于其他判定：分数「没变好」与「压根没变」是两件事，
        # 前者说明这个方向不行，后者说明改动没有落到行为上、
        # 诊断的前提很可能是错的。
        verdict, reason = "reject", "no_op_change"
    elif agg_better is None:
        verdict, reason = "reject", "not_scorable"
    elif not agg_better:
        verdict, reason = "reject", "aggregate_not_better"
    elif len(losses) > len(wins):
        verdict, reason = "reject", "paired_test_against"
    else:
        verdict, reason = "accept", "fitness_better"

    return {
        "verdict": verdict,
        "reason": reason,
        "is_no_op": is_no_op,
        "parent_aggregate": p_agg,
        "child_aggregate": c_agg,
        "delta": (None if p_agg is None or c_agg is None else {
            "path_f1": round(c_agg["path_f1"] - p_agg["path_f1"], 6),
            "entity_coverage": round(
                c_agg["entity_coverage"] - p_agg["entity_coverage"], 6),
            "cost": round(c_agg["cost"] - p_agg["cost"], 3),
        }),
        "paired": {"n": len(paired), "wins": len(wins),
                   "losses": len(losses), "ties": len(ties),
                   "win_cases": wins[:20], "loss_cases": losses[:20]},
        "common_cases": len(common),
        "substantive_fields_differing": {k: len(v)
                                         for k, v in sorted(diff_fields.items())},
        "text_fields_differing": {k: len(v)
                                  for k, v in sorted(text_diff.items())},
        "substantive_fields_compared": len(SUBSTANTIVE_FIELDS),
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--parent", required=True)
    ap.add_argument("--child", required=True)
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    result = compare(args.parent, args.child)
    text = json.dumps(result, ensure_ascii=False, indent=1)
    if args.out:
        os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text + "\n")

    if "error" in result:
        print(result["error"], file=sys.stderr)
        return 1

    p = result["verdict"] == "accept"
    print(f"判定：{'✅ accept' if p else '· reject'}（{result['reason']}）",
          file=sys.stderr)
    if result["is_no_op"]:
        print(f"⚠ **no-op**：{result['substantive_fields_compared']} 个实质字段 × "
              f"{result['common_cases']} 案逐位相同，这一代的改动没有落到行为上。",
              file=sys.stderr)
        print("  处置：不是「这个方向不行」，而是「改动的前提很可能是错的」，",
              file=sys.stderr)
        print("  下一代的诊断必须带上这条反证，否则会在同一个错误前提上再花一代。",
              file=sys.stderr)
        td = result["text_fields_differing"]
        if td:
            print(f"  （文本类字段有变化 {td}，但那是 claim_text 排版，不是推理内容）",
                  file=sys.stderr)
    d = result["delta"]
    if d:
        print(f"  Δpath_f1={d['path_f1']:+.4f}  "
              f"Δentity_coverage={d['entity_coverage']:+.4f}  "
              f"Δcost={d['cost']:+.1f}", file=sys.stderr)
    pr = result["paired"]
    print(f"  逐案配对（{pr['n']} 案）：W={pr['wins']} L={pr['losses']} "
          f"T={pr['ties']}", file=sys.stderr)
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
