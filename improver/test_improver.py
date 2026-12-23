#!/usr/bin/env python3
"""Improver 支架的纯函数测试：诊断器（规则版）与代际比较器。

重点覆盖两处「错了也不报错」的判断：

1. **no-op 检测的字段范围**。墙钟类字段两次运行必然抖动、答案文本类字段
   取决于 claim_text 的排版（第 0 代与离线基线差 5.62 倍长度而推理内容相同）。
   把它们算进「实质字段」会让 no-op 检测永远报「有变化」，
   于是真正的 no-op 漏检——而 2026-12-23 第 1 代的 LLM 臂正是这种情况。

2. **判定优先级**。no-op 必须优先于「分数没变好」：两者的处置完全不同，
   前者要回头修诊断器，后者只是这个方向不行。混为一谈会让谱系里
   留下一条「试过、没用」的记录，而真相是「压根没试到」。

退出码：0 通过、2 跳过、其他失败。
"""

import importlib.util
import json
import os
import shutil
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

g_checks = 0
g_failures = 0


def expect(ok, what):
    global g_checks, g_failures
    g_checks += 1
    if ok:
        print(f"  ok    {what}")
    else:
        print(f"  FAIL  {what}")
        g_failures += 1


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# 一份最小的结果 TSV。列名必须与 tools/run_cases.cc 的 kColumns 对齐，
# 否则测试测的是另一套字段。
COLS = ["case_id", "status", "reason", "k2_ok", "k2_violations", "has_golden",
        "entity_coverage", "slots_matched", "slots_total", "slot_matched",
        "path_precision", "path_recall", "path_f1", "matches_reference_path",
        "valid_alternative", "certified_target_coverage", "anchors_certified",
        "anchors_total", "fitness_entity_coverage", "fitness_path_f1",
        "fitness_cost", "fitness_scorable", "guidance_calls",
        "guidance_fallbacks", "guidance_rejected", "chains", "claims",
        "budget_exhausted", "spent_graph_op", "spent_model_call",
        "spent_predicate_eval", "spent_certificate", "spent_invalidation",
        "spent_wall", "reserve_graph_op", "reserve_model_call",
        "reserve_predicate_eval", "reserve_certificate", "reserve_invalidation",
        "reserve_wall", "wall_ms", "answer_text_len", "answer_text_truncated",
        "answer_text", "golden_answer_text", "question_text", "failure_reason",
        "gate_c_pass", "gate_c_accounted_ratio", "kernel_wall_ms",
        "phase_ground_ms", "phase_check_ms", "phase_certify_ms",
        "phase_assemble_ms", "phase_invalidate_ms", "phase_finalize_ms",
        "phase_guidance_ms", "phase_solver_side_ms"]


def make_row(case_id, f1, cov, cost, chains, **over):
    r = {c: "" for c in COLS}
    r.update({"case_id": case_id, "status": "ok", "k2_ok": "1",
              "has_golden": "1", "entity_coverage": str(cov),
              "path_f1": str(f1), "path_precision": "0.4",
              "path_recall": "0.35", "fitness_cost": str(cost),
              "fitness_scorable": "1", "chains": str(chains),
              "claims": str(chains), "spent_graph_op": "100",
              "spent_certificate": "10", "gate_c_pass": "1",
              "gate_c_accounted_ratio": "0.999", "wall_ms": "12.5",
              "answer_text_len": str(chains * 8),
              "answer_text_truncated": "0", "slot_matched": "011",
              "slots_total": "3", "slots_matched": "2"})
    r.update({k: str(v) for k, v in over.items()})
    return r


def write_tsv(path, rows):
    with open(path, "w", encoding="utf-8") as f:
        f.write("# test fixture\n")
        f.write("\t".join(COLS) + "\n")
        for r in rows:
            f.write("\t".join(r.get(c, "") for c in COLS) + "\n")


def main():
    print("ImproverSupport")
    cg = load("compare_generations",
              os.path.join(ROOT, "improver", "compare_generations.py"))
    dg = load("diagnose", os.path.join(ROOT, "improver", "diagnose.py"))
    tmp = tempfile.mkdtemp(prefix="rsi_improver_test_")

    try:
        base = [make_row("1", 0.19, 0.58, 270.0, 15),
                make_row("2", 0.10, 0.50, 200.0, 8),
                make_row("3", 0.00, 0.00, 1.0, 0)]
        p = os.path.join(tmp, "parent.tsv")
        write_tsv(p, base)

        # --- 1. 完全相同 → no-op -----------------------------------------
        c_same = os.path.join(tmp, "same.tsv")
        write_tsv(c_same, [dict(r) for r in base])
        res = cg.compare(p, c_same)
        expect(res["is_no_op"] and res["reason"] == "no_op_change",
               "逐位相同的结果判为 no_op_change")
        expect(res["verdict"] == "reject", "no-op 判 reject")
        expect(res["paired"]["wins"] == 0 and res["paired"]["losses"] == 0
               and res["paired"]["ties"] == 3, "配对 W/L/T = 0/0/3")

        # --- 2. 只有墙钟不同 → 仍是 no-op --------------------------------
        # 墙钟是真实计时，两次运行必然抖动。若把它算进实质字段，
        # no-op 检测就永远不会触发，而 2026-12-23 第 1 代的 LLM 臂
        # 正是这种情况（38 个实质字段逐位相同、只有墙钟与文本长度不同）。
        rows_wall = []
        for i, r in enumerate(base):
            q = dict(r)
            q["wall_ms"] = str(12.5 + i * 0.37)
            q["kernel_wall_ms"] = str(12.4 + i * 0.37)
            q["phase_ground_ms"] = str(11.0 + i)
            q["phase_solver_side_ms"] = str(0.5 + i * 0.1)
            q["gate_c_accounted_ratio"] = str(0.999 - i * 0.001)
            rows_wall.append(q)
        c_wall = os.path.join(tmp, "wall.tsv")
        write_tsv(c_wall, rows_wall)
        res = cg.compare(p, c_wall)
        expect(res["is_no_op"],
               "只有墙钟类字段不同 → 仍判 no-op（墙钟不参与实质比较）")
        expect("wall_ms" not in cg.SUBSTANTIVE_FIELDS
               and "kernel_wall_ms" not in cg.SUBSTANTIVE_FIELDS
               and "phase_ground_ms" not in cg.SUBSTANTIVE_FIELDS,
               "墙钟类字段不在 SUBSTANTIVE_FIELDS 里")
        expect("gate_c_accounted_ratio" not in cg.SUBSTANTIVE_FIELDS,
               "Gate C 比例不在实质字段里（它由墙钟算出，同样会抖动）")

        # --- 3. 只有答案文本长度不同 → 仍是 no-op -------------------------
        # 第 0 代与离线基线的 claim_text 排版差 5.62 倍长度，
        # 而 23 个实质字段逐案相同。文本长度变了不等于推理变了。
        rows_txt = []
        for i, r in enumerate(base):
            q = dict(r)
            # 每行都给一个非零长度：chains=0 那行原本是 0，而 0 × 5 仍是 0，
            # 于是「只有文本长度不同」这一组会少一行差异，测不到想测的东西。
            q["answer_text_len"] = str(10 + i * 7)
            q["answer_text_truncated"] = "1"
            rows_txt.append(q)
        c_txt = os.path.join(tmp, "txt.tsv")
        write_tsv(c_txt, rows_txt)
        res = cg.compare(p, c_txt)
        expect(res["is_no_op"], "只有答案文本长度不同 → 仍判 no-op")
        expect(res["text_fields_differing"].get("answer_text_len") == 3,
               "文本类差异被单独报出来（不是被忽略，是被分类）")

        # --- 4. 实质字段变了 → 不是 no-op --------------------------------
        rows_diff = [dict(r) for r in base]
        rows_diff[0]["path_f1"] = "0.99"
        c_diff = os.path.join(tmp, "diff.tsv")
        write_tsv(c_diff, rows_diff)
        res = cg.compare(p, c_diff)
        expect(not res["is_no_op"], "path_f1 变了 → 不是 no-op")
        expect(res["substantive_fields_differing"].get("path_f1") == 1,
               "差异被定位到具体字段与案数")
        expect(res["verdict"] == "accept" and res["reason"] == "fitness_better",
               "聚合更优且配对不反对 → accept")

        # --- 5. 判定优先级：no-op 优先于「分数没变好」---------------------
        # 构造一个既 no-op 又「聚合不更优」的情形（相同即不更优）。
        # 若优先级反了，reason 会是 aggregate_not_better，
        # 于是谱系里记下「试过这个方向、没用」，而真相是「压根没试到」。
        res = cg.compare(p, c_same)
        expect(res["reason"] == "no_op_change"
               and res["reason"] != "aggregate_not_better",
               "no-op 与 aggregate_not_better 同时成立时，报 no_op_change")

        # --- 6. 聚合更差 → 拒绝，即使逐案胜多于负 ------------------------
        # 这是 run_select.py 里踩过的同一个坑：符号检验对幅度无知。
        rows_worse = [make_row("1", 0.01, 0.01, 1.0, 1),   # 大幅变差
                      make_row("2", 0.11, 0.50, 1.0, 8),    # 只赢 cost
                      make_row("3", 0.00, 0.00, 0.5, 0)]    # 只赢 cost
        c_worse = os.path.join(tmp, "worse.tsv")
        write_tsv(c_worse, rows_worse)
        res = cg.compare(p, c_worse)
        expect(res["verdict"] == "reject"
               and res["reason"] == "aggregate_not_better",
               "聚合更差时拒绝，即使有两案靠 cost 键取胜")
        expect(res["paired"]["wins"] >= 2,
               f"确实有逐案胜（W={res['paired']['wins']}），"
               "所以这条测的是聚合判据压过符号检验")

        # --- 7. 聚合键的顺序必须与 Kernel FitnessKey 一致 -----------------
        a = {"path_f1": 0.39, "entity_coverage": 0.52, "cost": 189.0, "n": 58}
        b = {"path_f1": 0.19, "entity_coverage": 0.63, "cost": 258.0, "n": 58}
        expect(cg.better(a, b) is True,
               "path_f1 高者胜，即使 coverage 与 cost 都更差（§15.9 的改序）")
        expect(cg.better(b, a) is False, "反向")
        expect(cg.better(a, dict(a)) is False, "全等不算更优")
        expect(cg.better(None, a) is None, "有一方不可评分时返回 None 而不是猜")
        c = {"path_f1": 0.39, "entity_coverage": 0.52, "cost": 100.0, "n": 58}
        expect(cg.better(c, a) is True, "前两键相等时 cost 低者胜")

        # --- 8. 案例集不同 → 只在共同案上配对 ----------------------------
        rows_other = [make_row("9", 0.99, 0.99, 1.0, 1)]
        c_other = os.path.join(tmp, "other.tsv")
        write_tsv(c_other, rows_other)
        res = cg.compare(p, c_other)
        # 案例集不相交是**配置错误**，不是「配对 0 胜」：
        # 后者的含义是「比过了、没赢」，前者的含义是「压根没比」。
        # 混为一谈会让一次跑错池子的评测看起来像「这个方向不行」。
        expect("error" in res, "父子案例集不相交 → 返回 error 而不是 verdict")
        expect("verdict" not in res,
               "此时不给 verdict（给了就等于把「没比」当成「比输了」）")

        # --- 9. 规则诊断器：喂第 0 代的真实统计，应读出过生成 -------------
        real = os.path.join(ROOT, "eval", "lineage", "gen0", "results.tsv")
        if os.path.exists(real):
            rows = dg.load_results(real)
            stats = dg.build_stats(rows)
            expect(stats is not None and stats["cases_scorable"] > 0,
                   f"能从真实结果算出统计包（{stats['cases_scorable']} 案可评分）")
            issue = dg.rule_diagnosis(stats, dg.failure_samples(rows))
            expect(issue["id"] == "over-generation",
                   f"规则诊断对第 0 代读出 over-generation（实得 {issue['id']}）")
            expect("0.1418" in issue["symptom"] or "precision" in issue["symptom"],
                   "issue 的 symptom 引用了具体数值，不是「表现不佳」这类空话")
            expect(len(issue["proposed_change"]) > 20,
                   "proposed_change 非空且可执行")
            expect(issue["must_not_change"],
                   "must_not_change 非空（红线必须随 issue 一起下发）")
            # per_slot_hit_rate 是 LLM 诊断器唯一读对而规则版没直接用的信号，
            # 它必须在统计包里，否则下一代拿不到
            expect("per_slot_hit_rate" in stats and stats["per_slot_hit_rate"],
                   "统计包含逐槽命中率")
            expect("0" in stats["per_slot_hit_rate"],
                   "逐槽命中率含第 0 槽（实测第 0 槽命中率仅 0.0784）")
        else:
            print("  SKIP  找不到 eval/lineage/gen0/results.tsv")

        # --- 10. 规则诊断的优先级：K2 违规必须压过一切 --------------------
        stats_k2 = {"mean_path_precision": 0.01, "mean_path_recall": 0.9,
                    "chains_total": 100, "cases_scorable": 10, "chains_max": 50,
                    "chains_mean": 10.0, "chain_count_histogram": {},
                    "budget_exhausted": 0, "spent": {"graph_op": 1},
                    "phase_wall_ms": {}, "mean_path_f1": 0.02,
                    "mean_entity_coverage": 0.5,
                    "cases_with_zero_chains": 0,
                    "slot_pattern_histogram": {},
                    "per_slot_hit_rate": {},
                    "k2_violations": ["断言引用了不存在的证书"],
                    "k2_pass": 0}
        issue = dg.rule_diagnosis(stats_k2, [])
        expect(issue["id"] == "k2-violation",
               "有 K2 违规时它优先于过生成（K2 不过则该案不可评分，"
               "谈分数没有意义）")

        # --- 11. 无可评分案 → 统计包为 None，不猜 -------------------------
        empty = os.path.join(tmp, "empty.tsv")
        write_tsv(empty, [{**make_row("1", 0, 0, 0, 0), "status": "excluded"}])
        expect(dg.build_stats(dg.load_results(empty)) is None,
               "没有可评分案时 build_stats 返回 None（而不是全 0 的假统计）")

    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print()
    print("全部通过" if g_failures == 0 else "存在失败", end="")
    print(f"（{g_checks} 项断言，失败 {g_failures} 项）")
    return 0 if g_failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
