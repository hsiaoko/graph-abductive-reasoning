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

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import premises as premise_lib  # noqa: E402  同目录模块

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


def verify_mechanism(expected_changes, cases_path, guidance_path, child_results,
                     budget_scaled_path=None, search_budget_graph_op=None):
    """核对 issue 声称的**后置条件**是否真的发生。

    与 depends_on_premises 的分工：后者是「我假设什么为真」（在生成前核对），
    本函数是「我声称会让什么变成真」（在评测后核对）。

    为什么必须有这一步：分数变化与机制生效是两件事。一个改动可能
    (a) 机制生效且分数变好——真正的改进；
    (b) 机制没生效、分数也没变——no-op，由 is_no_op 抓；
    (c) 机制没生效、分数却因**别的原因**变了——最危险的一类，
        它会把改进归因到错误的改动上，谱系里于是留下一条假因果。
    is_no_op 只能抓 (b)，抓不到 (c)。后置条件核对同时覆盖 (b) 与 (c)。
    """
    if not expected_changes:
        return {"checked": False, "reason": "issue 未声明后置条件"}
    # 传入放大实验结果与预算额度，否则依赖这两者的探针会退化成
    # holds=None（无从判定），于是声明它们的后置条件永远无法确认——
    # 那会让「机制已确认」变成「机制没被检验」，方向恰好是危险的那一侧。
    probes = premise_lib.all_probes(cases_path, guidance_path, child_results,
                                    budget_scaled_path,
                                    search_budget_graph_op)
    by_id = {p.id: p for p in probes}
    rows = []
    all_ok = True
    for e in expected_changes:
        pid = e.get("id")
        p = by_id.get(pid)
        if p is None:
            rows.append({"id": pid, "kind": "unknown", "expected": None,
                         "actual": None, "ok": False,
                         "note": "探针清单里没有这个 id"})
            all_ok = False
            continue

        # 两种后置条件形式：
        #   (a) expected_holds: bool        —— 断言探针的真假**翻转**
        #   (b) expected: {field, op, value} —— 断言探针 value 里某个量跨过阈值
        # (b) 是必需的：布尔翻转的粒度常常是错的。第 4 代实测——诊断的
        # 文字预测是「budget_exhausted 从 37/51 降到约 15~20」，但它声明的
        # 后置条件是 budget_binds → False（即降到 0）。实际降到 10/51，
        # 机制**完全按文字描述发生了**（cost 还降了 23.4%、质量逐位不变），
        # 而布尔条件没翻转，于是一次真正的 Pareto 改进被误判为
        # 「机制未确认」而拒绝。「下降但不翻转」这类预测用布尔表达不了。
        q = e.get("expected")
        if isinstance(q, dict):
            field = q.get("field")
            op = q.get("op")
            want = q.get("value")
            actual = (p.value or {}).get(field) if isinstance(p.value, dict) else None
            if actual is None:
                ok, note = False, f"探针 {pid} 的 value 里没有字段 {field}"
            elif not isinstance(actual, (int, float)) or \
                    not isinstance(want, (int, float)):
                ok, note = False, "定量比较要求两侧都是数值"
            else:
                ok = {"<=": actual <= want, ">=": actual >= want,
                      "<": actual < want, ">": actual > want,
                      "==": actual == want}.get(op)
                if ok is None:
                    ok, note = False, f"未知的比较符 {op!r}"
                else:
                    note = ""
            rows.append({"id": pid, "kind": "quantitative",
                         "expected": f"{field} {op} {want}", "actual": actual,
                         "probe_holds": p.holds, "value": p.value,
                         "ok": bool(ok), "note": note})
            if not ok:
                all_ok = False
            continue

        want = e.get("expected_holds")
        if not isinstance(want, bool):
            rows.append({"id": pid, "kind": "malformed", "expected": want,
                         "actual": p.holds, "ok": False,
                         "note": "既没有 expected（定量）也没有布尔 expected_holds"})
            all_ok = False
            continue
        ok = (p.holds == want)
        # holds 为 None（分布类事实）不能被当作布尔后置条件：
        # 它没有真假，声称它「翻转」是无意义的。
        if p.holds is None:
            ok = False
        rows.append({"id": pid, "kind": "boolean", "expected": want,
                     "actual": p.holds, "value": p.value, "ok": ok,
                     "note": ("holds 为 None，分布类事实不能当布尔后置条件"
                              if p.holds is None else "")})
        if not ok:
            all_ok = False
    return {"checked": True, "all_confirmed": all_ok, "details": rows}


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
    ap.add_argument("--diagnosis", default="",
                    help="产出该子代的诊断 JSON；给了就核对它声称的后置条件")
    ap.add_argument("--cases", default="", help="case IR，核对后置条件时需要")
    ap.add_argument("--guidance", default="", help="guidance 缓存，同上")
    ap.add_argument("--budget-scaled-results", default="",
                    help="零链案在放大预算下的重跑结果；机制核对需要它才能"
                         "判定 budget_sufficient / recover_with_budget 两条探针")
    ap.add_argument("--search-budget-graph-op", type=float, default=0.0,
                    help="kGraphOp 的搜索预算额度（limit × (1 − B_s 比例)）")
    args = ap.parse_args()

    result = compare(args.parent, args.child)

    if args.diagnosis and "error" not in result:
        with open(args.diagnosis, encoding="utf-8") as f:
            diag = json.load(f)
        epc = (diag.get("issue") or {}).get("expected_premise_changes") or []
        if args.cases and args.guidance:
            result["mechanism"] = verify_mechanism(
                epc, args.cases, args.guidance, args.child,
                args.budget_scaled_results or None,
                args.search_budget_graph_op or None)
            result["mechanism"]["issue_id"] = (diag.get("issue") or {}).get("id")
            # 机制未确认时，即使分数变好也不能记为这一代的功劳：
            # 那属于 compare 里的 (c) 类，会把改进归因到错误的改动上。
            if (result.get("verdict") == "accept"
                    and result["mechanism"].get("checked")
                    and not result["mechanism"].get("all_confirmed")):
                result["verdict"] = "reject"
                result["reason"] = "mechanism_not_confirmed"
        else:
            result["mechanism"] = {
                "checked": False,
                "reason": "未提供 --cases/--guidance，无法重算探针"}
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
    mech = result.get("mechanism")
    if mech:
        if mech.get("checked"):
            mark = "✅ 全部确认" if mech.get("all_confirmed") else "❌ 未确认"
            print(f"  机制后置条件（issue {mech.get('issue_id')}）：{mark}",
                  file=sys.stderr)
            for d in mech.get("details", []):
                if d.get("kind") == "quantitative":
                    print(f"    {d['id']}.{d['expected']} "
                          f"实测={d['actual']} "
                          f"{'✓' if d['ok'] else '✗'} {d.get('note', '')}",
                          file=sys.stderr)
                else:
                    print(f"    {d['id']}: 期望 holds={d['expected']} "
                          f"实测 holds={d['actual']} "
                          f"{'✓' if d['ok'] else '✗'} {d.get('note', '')}",
                          file=sys.stderr)
            if not mech.get("all_confirmed"):
                # 只在**真的因机制未确认而降级**时才说「假因果」。
                # 若已经是 no_op_change，分数根本没变，说「分数变好」是错的，
                # 而错误的提示会把排查引向不存在的问题。
                if result["reason"] == "mechanism_not_confirmed":
                    print("  → 分数变好但声称的机制没发生，属「假因果」，"
                          "已由 accept 降级为 reject(mechanism_not_confirmed)",
                          file=sys.stderr)
                else:
                    print(f"  → 机制未确认，但本轮判定已是 "
                          f"{result['reason']}（更早的判据先命中），"
                          "不再改判", file=sys.stderr)
        else:
            print(f"  机制后置条件：未核对（{mech.get('reason')}）",
                  file=sys.stderr)
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
