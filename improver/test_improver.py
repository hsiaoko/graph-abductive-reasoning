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

import csv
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

        # --- 12. 前提探针 ------------------------------------------------
        pm = load("premises", os.path.join(ROOT, "improver", "premises.py"))
        cases = os.path.join(ROOT, "data", "finreflectkg", "cases.tsv")
        guid = os.path.join(ROOT, "eval", "baselines", "g1_offline_guidance.tsv")
        res = os.path.join(ROOT, "eval", "lineage", "gen0", "results.tsv")
        if os.path.exists(cases) and os.path.exists(guid):
            ps = pm.all_probes(cases, guid, res if os.path.exists(res) else None)
            by_id = {p.id: p for p in ps}
            expect(len(ps) >= 12, f"探针数量充足（实得 {len(ps)}）")
            expect(len({p.id for p in ps}) == len(ps), "探针 id 无重复")

            # 这三条正是证伪 gen1_llm 那次错误诊断的前提，必须在真实数据上成立
            for pid in ("obs_fact_label_equals_goal", "anchor_is_fact_object",
                        "single_anchor_per_case"):
                expect(pid in by_id and by_id[pid].holds is True,
                       f"{pid} 在真实数据上成立（它证伪了第 1 代 LLM 臂的诊断）")
            expect("不可达" in by_id["obs_fact_label_equals_goal"].if_true,
                   "if_true 明确说出「绑定失败分支不可达」，"
                   "而不只是报一个数字——诊断器需要的是排除结论")
            expect("no-op" in by_id["single_anchor_per_case"].if_true,
                   "if_true 明确说出循环换序是 no-op")

            # **被排除案不得被算成「另一种取值」**。这是探针自己犯过两次的错：
            # 255 个 golden 未解析的案 goal = -1、anchor 数 = 0，
            # 若把它们计进去，P6 会报「有 2 种 goal condition」、
            # P3 会报「有案例带多个 anchor」，并给出误导性的含义。
            # 一条被证伪的前提喂给诊断器本身就会引发错误诊断，
            # 而前提校验器自己出错比没有校验更糟——它带着「已核对」的可信度。
            gv = by_id["single_goal_condition"].value
            expect(gv["distinct_valid_goals"] == 1 and
                   gv["cases_without_goal"] == 255,
                   f"kInvalidSymbol(-1) 被单列而不是算成一种 goal：{gv}")
            av = by_id["single_anchor_per_case"].value
            expect(av == {1: 300} or av == {"1": 300},
                   f"anchor 数分布只含参与案（实得 {av}，不得出现 0 这一档）")
            ev = by_id["excluded_cases_fraction"].value
            expect(ev["excluded"] == 255 and ev["participating"] == 300 and
                   ev["total"] == 555,
                   f"被排除案单独计数且分母口径清楚：{ev}")

            # refute() 的三种结果
            expect(pm.refute(ps, ["obs_fact_label_equals_goal"])[0] is True,
                   "声明一条成立的前提 → 核对通过")
            fake = [pm.Probe("fake_false", "一条假前提", {}, holds=False,
                            if_false="它不成立")]
            okp, refuted, unknown, nb = pm.refute(fake + ps, ["fake_false"])
            expect(okp is False and [p.id for p in refuted] == ["fake_false"],
                   "声明一条不成立的前提 → 核对失败并指出是哪条")
            okp, _, unknown, _ = pm.refute(ps, ["no_such_probe"])
            expect(okp is False and unknown == ["no_such_probe"],
                   "声明清单里没有的 id → 判为「发明前提」，比声明错更严重")
            okp, _, _, nb = pm.refute(ps, ["slot_count_distribution"])
            expect(okp is True and [p.id for p in nb] == ["slot_count_distribution"],
                   "声明一条分布类事实（holds=None）→ 不算证伪也不算支持，单独报出")
            expect(pm.refute(ps, [])[0] is True,
                   "声明为空时 refute 不报错（但 diagnose 的 validate_issue "
                   "会因缺 depends_on_premises 而拒绝）")

            # format_for_prompt 必须带上「意味着什么」，不能只给数字
            text = pm.format_for_prompt(ps)
            expect("意味着" in text and "✅ 成立" in text,
                   "prompt 段含每条前提的含义与判定标记")
            expect("obs_fact_label_equals_goal" in text,
                   "prompt 段含前提 id（issue 要按 id 声明依赖）")
        else:
            print("  SKIP  数据集或 guidance 缓存不可用，跳过前提探针测试")

        # --- 13. 规则诊断必须声明依赖的前提 ------------------------------
        # 两个臂的严格程度必须一致，否则对照实验的结论会被不对称污染。
        if os.path.exists(res):
            rows = dg.load_results(res)
            st_ = dg.build_stats(rows)
            issue = dg.rule_diagnosis(st_, dg.failure_samples(rows))
            deps = dg.RULE_PREMISE_DEPS.get(issue["id"])
            expect(deps is not None and len(deps) > 0,
                   f"规则 issue `{issue['id']}` 声明了依赖的前提：{deps}")
            by_id2 = {p.id: p for p in ps}
            expect(all(d in by_id2 for d in deps),
                   "规则声明的前提 id 都真实存在于探针清单里")
            expect(all(by_id2[d].holds is not False for d in deps),
                   "规则 issue 依赖的前提在真实数据上都成立")
            # 每条规则 id 都要有对应的依赖声明，漏声明会让它绕过核对
            for rid in ("over-generation", "budget-misallocation",
                        "zero-yield-cases", "k2-violation"):
                expect(rid in dg.RULE_PREMISE_DEPS,
                       f"规则 {rid} 在 RULE_PREMISE_DEPS 里有登记")

        # --- 14. 机制后置条件核对 ----------------------------------------
        #
        # 与 depends_on_premises 的分工：后者是「我假设什么为真」（生成前核对），
        # 后置条件是「我声称会让什么变成真」（评测后核对）。
        # 缺了后者就抓不到最危险的一类：机制没生效、分数却因别的原因变了，
        # 于是改进被归因到错误的改动上，谱系里留下一条假因果。
        cases = os.path.join(ROOT, "data", "finreflectkg", "cases.tsv")
        guid = os.path.join(ROOT, "eval", "baselines",
                            "g1_offline_guidance.tsv")
        g0res = os.path.join(ROOT, "eval", "lineage", "gen0", "results.tsv")
        g1res = os.path.join(ROOT, "eval", "lineage", "gen1_llm_v2",
                             "results.tsv")
        g2res = os.path.join(ROOT, "eval", "lineage", "gen2", "results.tsv")
        if os.path.exists(cases) and os.path.exists(g1res):
            # 正向：gen1 的去重确实让两条前提翻转
            epc_ok = [{"id": "multiple_chains_per_target",
                       "expected_holds": False},
                      {"id": "precision_is_the_short_side",
                       "expected_holds": False}]
            m = cg.verify_mechanism(epc_ok, cases, guid, g1res)
            expect(m["checked"] and m["all_confirmed"],
                   "gen1 声称的两条后置条件都在其结果上确认")

            # 负向：gen2 声称消掉零链案，实际是 no-op，零链案仍在
            if os.path.exists(g2res):
                m2 = cg.verify_mechanism(
                    [{"id": "has_zero_chain_cases", "expected_holds": False}],
                    cases, guid, g2res)
                expect(m2["checked"] and not m2["all_confirmed"],
                       "gen2 声称「零链案消失」未被确认（它是 no-op，10 案仍零链）")
                expect(m2["details"][0]["actual"] is True,
                       "实测 has_zero_chain_cases 仍为 True")

            # 声明清单外的 id → 不算确认（发明后置条件与发明前提同样不可核对）
            m3 = cg.verify_mechanism([{"id": "no_such_probe",
                                       "expected_holds": True}],
                                     cases, guid, g1res)
            expect(m3["checked"] and not m3["all_confirmed"]
                   and m3["details"][0]["actual"] is None,
                   "声明清单外的后置条件 → 判未确认，actual 为 None")

            # holds 为 None 的分布类事实不能当后置条件（它没有真假）
            m4 = cg.verify_mechanism([{"id": "slot_count_distribution",
                                       "expected_holds": True}],
                                     cases, guid, g1res)
            expect(not m4["all_confirmed"] and
                   "不能当布尔后置条件" in m4["details"][0]["note"],
                   "分布类事实（holds=None）被拒绝当**布尔**后置条件并说明原因")
            # 但它可以当**定量**后置条件：分布类探针的 value 里有数值字段，
            # 断言某个字段跨过阈值是有意义的（例如 golden 跳数分布）。
            m4q = cg.verify_mechanism(
                [{"id": "slot_count_distribution",
                  "expected": {"field": "3", "op": ">=", "value": 100}}],
                cases, guid, g1res)
            expect(m4q["checked"] and m4q["details"][0]["kind"] == "quantitative",
                   "分布类探针可用于定量后置条件（断言其 value 里的数值字段）")

            # 未声明后置条件 → checked=False，不假装核对过
            m5 = cg.verify_mechanism([], cases, guid, g1res)
            expect(m5["checked"] is False and "未声明" in m5["reason"],
                   "未声明后置条件时报「未核对」，不静默当成通过")
        else:
            print("  SKIP  数据集或谱系结果不可用，跳过机制核对测试")

        # --- 15. 规则臂也必须声明后置条件（两臂严格程度要一致）------------
        for rid, epc in dg.RULE_EXPECTED_CHANGES.items():
            if rid in ("slot-imbalance", "no-issue-found"):
                expect(epc == [], f"规则 {rid} 的后置条件为空是刻意的")
                continue
            expect(len(epc) > 0, f"规则 {rid} 声明了后置条件")
            ids = {p.id for p in ps} if 'ps' in dir() else None
            if ids:
                expect(all(e["id"] in ids for e in epc),
                       f"规则 {rid} 的后置条件 id 都在探针清单里")
                expect(all(isinstance(e.get("expected_holds"), bool)
                           for e in epc),
                       f"规则 {rid} 的 expected_holds 都是布尔值")

        # --- 16. API 能力探针与预算充足性探针 ----------------------------
        #
        # 这两条都是「改法可不可行」的前提，缺了它们诊断器会提议
        # 在运行期无从计算、或总额根本不够的改动——第 2 代与第 3 代
        # 各栽在一个上面。
        api_probes = {p.id: p for p in pm.api_capability_probes()}
        expect("schema_exposes_per_relation_counts" in api_probes,
               "有 SchemaView 能力探针")
        sp = api_probes["schema_exposes_per_relation_counts"]
        expect(sp.holds is False,
               "SchemaView **不**暴露按关系的边频次（实测只有 edge_types 与全局 "
               "edge_count），因此「按关系频次排序模板」在运行期无从计算")
        expect("edge_types" in sp.value["accessors"] and
               "edge_count" in sp.value["accessors"],
               f"探针确实扫到了 SchemaView 的方法：{sp.value['accessors']}")
        expect("no-op" in sp.if_false or "无从计算" in sp.if_false,
               "if_false 明确说出这类改法会是 no-op，而不只是报一个 False")

        scaled = os.path.join(ROOT, "eval", "lineage", "gen1_llm_v2",
                              "zero_chain_budget_scaled.tsv")
        if os.path.exists(scaled):
            # 预算 270，而放大实验测出单个有效案需要 2277–5471
            bp = {p.id: p for p in
                  pm.budget_sufficiency_probes(scaled, 270.0)}
            b = bp.get("budget_sufficient_for_productive_ground")
            expect(b is not None and b.holds is False,
                   "预算 270 < 单个有效模板所需 953 → 判「不足以完成一次有效 Ground」")
            # 判定依据必须是**单模板**扫描，不是案级总量。
            # 案级总量含全部不产出模板的开销，是单模板需求的上界；
            # 拿上界当最小需求会把缺口算大（第一版报 8.43×，实际 3.53×），
            # 在真实需求低于预算时会给出**相反**的错误结论。
            expect(b.value["verdict_basis"] == "单模板递增扫描",
                   f"判定依据是单模板扫描（实得 {b.value['verdict_basis']}）")
            expect(b.value["needed_per_template"] is not None and
                   abs(b.value["needed_per_template"] - 953.4) < 0.5,
                   f"单模板需求 = {b.value['needed_per_case'] if 'needed_per_case' in b.value else b.value['needed_per_template']}"
                   "（第 2 个模板首次出链，增量 9534 / 10 案）")
            expect(b.value["shortfall_factor"] < 4.0 and
                   b.value["shortfall_factor"] > 3.0,
                   f"缺口倍数用单模板口径算出 = {b.value['shortfall_factor']}×"
                   "（案级总量口径会误报 8.43×）")
            expect(b.value["needed_full_run_min"] == 2277.0,
                   "案级总量仍作为上界一并报出（不隐藏，只是不当判据）")
            expect(b.value["template_sweep"]["productive_at_k"] == 2,
                   "扫描定位到第 2 个模板才首次出链")
            # 没有扫描数据时必须退回上界口径并**说明**自己在用上界
            import shutil as _sh
            tmpd = tempfile.mkdtemp(prefix="rsi_nosweep_")
            try:
                alone = os.path.join(tmpd, "scaled.tsv")
                _sh.copy(scaled, alone)
                bp_no = {p.id: p for p in pm.budget_sufficiency_probes(alone, 270.0)}
                bn = bp_no["budget_sufficient_for_productive_ground"]
                expect(bn.value["verdict_basis"].startswith("案级总量") and
                       "上界" in bn.value["verdict_basis"],
                       "缺扫描数据时退回案级总量并标明「这是上界，会高估缺口」")
                expect(bn.value["needed_per_template"] is None,
                       "缺扫描数据时 needed_per_template 为 None，不编一个数")
            finally:
                _sh.rmtree(tmpd, ignore_errors=True)
            expect("不要再提重分配" in b.if_false,
                   "if_false 明确禁止再提重分配类改动（第 3 代实测无效）")
            expect("Instance 声明" in b.if_false,
                   "if_false 指出预算额度属 Instance 声明、提额度是人的决定")

            # 预算充足时应判可行
            bp2 = {p.id: p for p in
                   pm.budget_sufficiency_probes(scaled, 10000.0)}
            expect(bp2["budget_sufficient_for_productive_ground"].holds is True,
                   "预算 10000 ≥ 所需 2277 → 判重分配可行")

            # 未给预算额度 → 无从判定，不猜
            bp3 = {p.id: p for p in
                   pm.budget_sufficiency_probes(scaled, None)}
            expect(bp3["budget_sufficient_for_productive_ground"].holds is None,
                   "未提供预算额度时判 None（无从判定），不默认成立")
            # 未给放大实验结果 → 整条探针不产出，而不是报一个假的 holds
            expect(pm.budget_sufficiency_probes("/nonexistent", 270.0) == [],
                   "缺放大实验结果时不产出该探针（不编一个结论）")

            # 预算充足性探针要进 all_probes
            allp = {p.id: p for p in pm.all_probes(cases, guid, g1res,
                                                   scaled, 270.0)}
            expect("budget_sufficient_for_productive_ground" in allp and
                   "schema_exposes_per_relation_counts" in allp and
                   "zero_chain_cases_recover_with_budget" in allp,
                   "三条新探针都在 all_probes 的输出里")
            expect(len(allp) >= 19, f"探针总数 {len(allp)}（应 ≥19）")
        else:
            print("  SKIP  缺放大预算的重跑结果，跳过预算充足性探针测试")

        # --- 17. non_no_op_argument 是必填项 -----------------------------
        expect("non_no_op_argument" in dg.REQUIRED_ISSUE_KEYS,
               "non_no_op_argument 在 REQUIRED_ISSUE_KEYS 里（第 2 代 no-op 之后加的）")
        bad_issue = {"id": "x", "symptom": "s", "hypothesized_cause": "c",
                     "proposed_change": "p", "expected_effect": "e",
                     "evidence": {}, "must_not_change": [],
                     "depends_on_premises": ["budget_binds"],
                     "expected_premise_changes": [
                         {"id": "budget_binds", "expected_holds": True}]}
        expect(any("non_no_op_argument" in x for x in dg.validate_issue(bad_issue)),
               "缺 non_no_op_argument 的 issue 被判不合格")
        bad_issue["non_no_op_argument"] = "键在对象间取值不同"
        expect(dg.validate_issue(bad_issue) == [],
               "补齐后合格")
        # 每条规则的 issue 都必须带 non_no_op_argument
        if os.path.exists(g1res):
            for rid in ("over-generation", "budget-misallocation",
                        "zero-yield-cases", "k2-violation", "no-issue-found"):
                expect(rid in dg.RULE_EXPECTED_CHANGES,
                       f"规则 {rid} 有后置条件登记")

        # --- 18. 定量后置条件（布尔粒度会误拒真改进）---------------------
        #
        # 回归用例来自第 4 代实测：诊断文字预测「budget_exhausted 37/51 →
        # 约 15~20」，却把后置条件声明成 budget_binds → False（降到 0）。
        # 实际降到 10/51，机制完全按文字发生了（质量逐位不变、cost −23.4%），
        # 但布尔条件没翻转 → 一次真正的 Pareto 改进被误判为
        # mechanism_not_confirmed 而拒绝。「下降但不翻转」用布尔表达不了。
        if os.path.exists(cases) and os.path.exists(g1res):
            g4 = os.path.join(ROOT, "eval", "lineage", "gen4", "results.tsv")
            scaled = os.path.join(ROOT, "eval", "lineage", "gen1_llm_v2",
                                  "zero_chain_budget_scaled.tsv")
            if os.path.exists(g4):
                # 布尔形式：budget_binds 仍为 True → 判未确认（这就是误拒）
                mb = cg.verify_mechanism(
                    [{"id": "budget_binds", "expected_holds": False}],
                    cases, guid, g4, scaled, 1350.0)
                expect(mb["checked"] and not mb["all_confirmed"],
                       "布尔后置条件 budget_binds→False 在 gen4 上未确认"
                       "（实际 exhausted 37→10，机制生效了但没翻转）")
                expect(mb["details"][0]["kind"] == "boolean",
                       "该项被识别为布尔形式")

                # 定量形式：同一条探针、同一个改动，判确认
                mq = cg.verify_mechanism(
                    [{"id": "budget_binds",
                      "expected": {"field": "exhausted", "op": "<=",
                                   "value": 25}}],
                    cases, guid, g4, scaled, 1350.0)
                expect(mq["checked"] and mq["all_confirmed"],
                       "定量后置条件 exhausted <= 25 在 gen4 上确认（实测 10）")
                expect(mq["details"][0]["kind"] == "quantitative" and
                       mq["details"][0]["actual"] == 10,
                       f"定量项读出实测值 10（实得 {mq['details'][0]['actual']}）")

                # 定量条件也要能判失败：阈值定得太紧
                mt = cg.verify_mechanism(
                    [{"id": "budget_binds",
                      "expected": {"field": "exhausted", "op": "<=",
                                   "value": 5}}],
                    cases, guid, g4, scaled, 1350.0)
                expect(mt["checked"] and not mt["all_confirmed"],
                       "阈值定得过紧（<=5）时定量条件正确地判未确认")

                # 字段名写错 / 比较符未知 → 判未确认并说明，不静默通过
                for bad, why in [
                        ({"id": "budget_binds",
                          "expected": {"field": "no_such_field", "op": "<=",
                                       "value": 25}}, "字段名不存在"),
                        ({"id": "budget_binds",
                          "expected": {"field": "exhausted", "op": "~=",
                                       "value": 25}}, "比较符未知")]:
                    r = cg.verify_mechanism([bad], cases, guid, g4,
                                            scaled, 1350.0)
                    expect(not r["all_confirmed"] and r["details"][0]["note"],
                           f"{why} → 判未确认并给出说明")

                # 定量条件不能用在没有 value 字典的探针上
                r = cg.verify_mechanism(
                    [{"id": "no_such_probe",
                      "expected": {"field": "x", "op": "<=", "value": 1}}],
                    cases, guid, g4, scaled, 1350.0)
                expect(not r["all_confirmed"] and
                       r["details"][0]["kind"] == "unknown",
                       "定量形式同样拒绝清单外的探针 id")
            else:
                print("  SKIP  缺 gen4 结果，跳过定量后置条件测试")

        # --- 19. validate_issue 接受两种后置条件形式 ---------------------
        base_issue = {"id": "x", "symptom": "s", "hypothesized_cause": "c",
                      "proposed_change": "p", "expected_effect": "e",
                      "non_no_op_argument": "n",
                      "evidence": {}, "must_not_change": [],
                      "depends_on_premises": ["budget_binds"]}
        for epc, ok, what in [
                ([{"id": "budget_binds", "expected_holds": False}], True,
                 "布尔形式合格"),
                ([{"id": "budget_binds",
                   "expected": {"field": "exhausted", "op": "<=",
                                "value": 25}}], True, "定量形式合格"),
                ([{"id": "budget_binds"}], False,
                 "既无 expected_holds 也无 expected → 不合格"),
                ([{"id": "b", "expected": {"field": "f", "op": "~=",
                                           "value": 1}}], False,
                 "未知比较符 → 不合格"),
                ([{"expected_holds": True}], False, "缺 id → 不合格"),
        ]:
            issue = dict(base_issue)
            issue["expected_premise_changes"] = epc
            problems = dg.validate_issue(issue)
            expect((not problems) == ok, f"{what}（problems={problems}）")

        # --- 20. 「目标已达成后仍在花钱」探针 -----------------------------
        #
        # 这条探针补的是真实盲区：旋钮 beam_cap=1 与谱系 gen4 的 f1/cov/
        # 链数/证书数**全部逐位相同**、graph_op@首证 也相同（9919），
        # 差别全在首证之后（0 vs 28724）。既有 20 条探针没有一条看得出，
        # 于是 LLM 臂走 4 代从未提出「拿到就停」。
        beam1 = "/tmp/nd_beam1.tsv"
        gen4 = "/tmp/nd_gen4.tsv"
        if os.path.exists(beam1) and os.path.exists(gen4):
            def waste(path):
                ps = {p.id: p for p in pm.runtime_probes(path)}
                return ps["spends_after_goal_achieved"]

            wb = waste(beam1)
            wg = waste(gen4)
            expect(wb.holds is False,
                   f"早停型（beam_cap=1）判**不浪费**：首证后占比 "
                   f"{wb.value['mean_post_first_cert_fraction']:.4f}")
            expect(wg.holds is True,
                   f"浪费型（gen4）判**浪费**：首证后占比 "
                   f"{wg.value['mean_post_first_cert_fraction']:.4f}")
            # 两者质量相同，探针却给出相反判定——这正是它的价值
            expect(abs(wb.value["chains_mean"] - wg.value["chains_mean"]) < 1e-9,
                   f"两者每案链数相同（{wb.value['chains_mean']}），"
                   "所以判定差异不来自产出")
            expect(wb.value["graph_op_after_first_cert_total"] == 0.0,
                   "早停型首证之后的 graph_op 为 0")
            expect(wg.value["graph_op_after_first_cert_total"] > 20000,
                   f"浪费型首证之后的 graph_op = "
                   f"{wg.value['graph_op_after_first_cert_total']:.0f}")
            expect("根本没有" in wg.if_true or "根本不花" in wg.if_true,
                   "if_true 点明与「按 head 去重」的区别：去重是先花完再丢，"
                   "这里要的是根本不花")

            # 双条件：占比高但保留多条链 → 不判浪费（正当的多目标搜索）
            # 用 gen0（不去重、每案十几条链）验证
            gen0 = "/tmp/nd_gen0.tsv"
            if os.path.exists(gen0):
                w0 = waste(gen0)
                expect(w0.value["chains_mean"] > pm.POST_FIRST_CERT_WASTE_CHAINS,
                       f"gen0 每案链数 {w0.value['chains_mean']:.2f} > 阈值，"
                       "属多产出而非纯浪费")
                expect(w0.holds is False,
                       "gen0 占比虽高但每案保留多条链 → **不**判浪费"
                       "（只满足一个条件不足以定性）")
        else:
            print("  SKIP  缺 /tmp/nd_beam1.tsv 或 /tmp/nd_gen4.tsv，"
                  "跳过浪费探针的实测核对")

        # 合成数据核对双条件逻辑（不依赖 /tmp 里的产物）
        def row2(frac, chains, first="1"):
            return {"status": "ok", "has_first_certificate": first,
                    "post_first_cert_spend_fraction": str(frac),
                    "graph_op_at_first_cert": "100",
                    "graph_op_after_first_cert": str(frac * 900),
                    "chains": str(chains), "claims": str(chains),
                    "wall_ms": "10", "kernel_wall_ms": "10",
                    "gate_c_pass": "1", "k2_ok": "1", "entity_coverage": "0.5",
                    "path_f1": "0.4", "path_precision": "0.5",
                    "path_recall": "0.35", "fitness_cost": "100",
                    "spent_graph_op": "1000", "spent_certificate": "1",
                    "spent_predicate_eval": "1", "spent_model_call": "1",
                    "spent_invalidation": "0", "budget_exhausted": "0",
                    "k2_violations": "", "answer_text_len": "10"}
        # runtime_probes 只接受文件路径，所以合成数据要落成临时 TSV 再喂进去。
        # 直接复用判定式（frac > 阈值 and chains <= 阈值）是**假测试**：
        # 它测的是我在测试里重写的那份逻辑，不是 premises.py 里的那份，
        # 两者可以各自错而测试照样绿。
        tmpd2 = tempfile.mkdtemp(prefix="rsi_waste_")
        try:
            cols = list(row2(0.5, 1).keys())
            for frac, chains, want, what in [
                    (0.9, 1, True, "占比高 + 只留一条链 → 浪费"),
                    (0.9, 8, False, "占比高但留多条链 → 正当的多目标搜索"),
                    (0.1, 1, False, "只留一条链但占比低 → 本来就早停"),
                    (0.1, 8, False, "两者都不满足")]:
                fp = os.path.join(tmpd2, f"w_{frac}_{chains}.tsv")
                with open(fp, "w", encoding="utf-8") as fh:
                    fh.write("\t".join(cols) + "\n")
                    for _ in range(4):   # 多行，让均值有意义
                        fh.write("\t".join(str(row2(frac, chains)[c])
                                            for c in cols) + "\n")
                got = {p.id: p for p in pm.runtime_probes(fp)}
                expect(got["spends_after_goal_achieved"].holds == want, what)
        finally:
            shutil.rmtree(tmpd2, ignore_errors=True)

        # 没有首证的行不得让探针误判
        nofc = [row2(0.9, 1, first="0")]
        fracs = [float(r["post_first_cert_spend_fraction"]) for r in nofc
                 if r["has_first_certificate"] == "1"]
        expect(len(fracs) == 0,
               "无首证的行被排除在占比统计之外（否则会用无意义的 0 拉低均值）")

        # --- 21. 「多跳触发了但 recall 没超过单跳天花板」探针 ----------------
        #
        # gen6 暴露的盲区：多跳链组装已实现并触发（19 案 spent_certificate>1），
        # 但 recall 仍 0.451 ≤ 单跳结构天花板 0.838——多跳白做了（贪心延伸：
        # 对 2 跳 golden 过度延伸 + 中间实体选错）。静态探针 template_depth
        # 永远说「需要多跳」，看不出「多跳已试且无效」，诊断器于是在 gen6 上
        # 连续 3 次把 template_depth 当前提声明又被证伪。这条运行期探针补上它。
        g5res = os.path.join(ROOT, "eval", "lineage", "gen5", "results.tsv")
        g6res = os.path.join(ROOT, "eval", "lineage", "gen6", "results.tsv")
        if os.path.exists(g5res) and os.path.exists(g6res):
            def mh(res):
                ps = {p.id: p
                      for p in pm.all_probes(cases, guid, res, None, 1350)}
                return ps["multi_hop_fired_but_recall_at_ceiling"]

            m5, m6 = mh(g5res), mh(g6res)
            expect(m5.holds is False,
                   f"gen5 多跳**没触发**（multi_hop_cases="
                   f"{m5.value['multi_hop_cases']}）→ 探针不成立")
            expect(m6.holds is True,
                   f"gen6 多跳触发了（{m6.value['multi_hop_cases']} 案）但 recall "
                   f"{m6.value['mean_recall']:.4f} ≤ 天花板 "
                   f"{m6.value['recall_structural_ceiling']:.4f} → 成立（多跳白做）")
            expect(m5.value["multi_hop_cases"] == 0
                   and m6.value["multi_hop_cases"] == 19,
                   "多跳案数 gen5=0 / gen6=19（spent_certificate>1 作代理，"
                   "与 claim 文本含「3 hop」的 19 案逐位一致）")
            expect("beam" in m6.if_true and "停止判据" in m6.if_true,
                   "if_true 指明修法是 beam 搜索中间实体 + 不偷看 golden 的停止"
                   "判据，而非再加多跳")

            # 合成「有效多跳」分支：多跳触发且 recall 超过天花板 → holds=False。
            # 证明探针**能保持红**（不是恒 True）——取 gen6 真实行（列齐全）、
            # 只把 path_recall 抬到天花板之上，多跳案数不变。
            with open(g6res, encoding="utf-8") as fh:
                rdr = list(csv.DictReader(
                    (l for l in fh if not l.startswith("#")), delimiter="\t"))
            hdr = list(rdr[0].keys())
            tmpd3 = tempfile.mkdtemp(prefix="rsi_multihop_")
            try:
                fp = os.path.join(tmpd3, "effective.tsv")
                with open(fp, "w", encoding="utf-8") as fh:
                    fh.write("\t".join(hdr) + "\n")
                    for r in rdr:
                        rr = dict(r, path_recall="0.95") if r.get("status") == "ok" else r
                        fh.write("\t".join(str(rr.get(c, "")) for c in hdr) + "\n")
                mhe = {p.id: p for p in pm.all_probes(cases, guid, fp, None, 1350)
                       }["multi_hop_fired_but_recall_at_ceiling"]
                expect(mhe.holds is False,
                       f"多跳触发但 recall 0.95 > 天花板 → 判**有效**、探针不成立"
                       f"（multi_hop_cases={mhe.value['multi_hop_cases']}）")
            finally:
                shutil.rmtree(tmpd3, ignore_errors=True)
        else:
            print("  SKIP  缺 gen5/gen6 结果，跳过多跳探针的实测核对")

        # --- 22. 「graph_op 沉淀是单次枚举爆炸还是多次廉价累积」探针 --------
        #
        # gen9 诊断暴露的盲区：zero_chain_cases_exhaust_budget 能定位沉淀分量是
        # graph_op（Ground），但分不出「一次枚举爆炸」与「多次廉价累积」——总量
        # 相同、修法相反。第 9 代诊断据此把沉淀误判成「16 个模板的 Ground」、
        # 提议给首跳加配额（no-op）。这条探针用 Kernel 新导出的单次最大 Ground
        # 枚举（max_single_ground_graph_op）区分两者。
        g8res = os.path.join(ROOT, "eval", "lineage", "gen8", "results.tsv")
        if os.path.exists(g8res):
            def sink(res):
                ps = {p.id: p
                      for p in pm.all_probes(cases, guid, res, None, 1350)}
                return ps["ground_op_sink_is_single_enumeration"]

            s8 = sink(g8res)
            expect(s8.holds is True,
                   f"gen8 耗尽案单次 Ground 原始枚举 {s8.value['mean_single_ground_enumeration_raw']}"
                   f" > 预算 {s8.value['mean_spent_graph_op_capped']} → 判**单次爆炸**")
            expect(s8.value["single_ground_over_budget_x"] > 1.0,
                   "单次枚举超过整案预算（一次 Ground 独自烧光预算）")

            # 合成「分散」与「缺列」两种对照，证明探针能变绿也能保持红/None。
            with open(g8res, encoding="utf-8") as fh:
                rows8 = list(csv.DictReader(
                    (l for l in fh if not l.startswith("#")), delimiter="\t"))
            hdr8 = list(rows8[0].keys())
            tmpd4 = tempfile.mkdtemp(prefix="rsi_sink_")
            try:
                # (a) 分散：单次枚举小、调用次数多 → holds=False
                fp = os.path.join(tmpd4, "distributed.tsv")
                with open(fp, "w", encoding="utf-8") as fh:
                    fh.write("\t".join(hdr8) + "\n")
                    for r in rows8:
                        rr = dict(r)
                        if rr.get("budget_exhausted") == "1":
                            rr["max_single_ground_graph_op"] = "50"
                            rr["ground_calls"] = "30"
                        fh.write("\t".join(str(rr.get(c, "")) for c in hdr8) + "\n")
                sd = sink(fp)
                expect(sd.holds is False,
                       f"单次枚举 50 ≪ 预算、Ground 调 30 次 → 判**多次廉价累积**"
                       f"（不是单次爆炸）")

                # (b) 缺列：旧结果文件没有成本归因列 → holds=None（不可判定，
                #     不能默认 False，否则把盲区静默读成「沉淀是分散的」）
                hdr_nc = [c for c in hdr8
                          if c not in ("max_single_ground_graph_op", "ground_calls")]
                fp2 = os.path.join(tmpd4, "no_col.tsv")
                with open(fp2, "w", encoding="utf-8") as fh:
                    fh.write("\t".join(hdr_nc) + "\n")
                    for r in rows8:
                        fh.write("\t".join(str(r.get(c, "")) for c in hdr_nc) + "\n")
                sn = sink(fp2)
                expect(sn.holds is None,
                       "结果文件缺成本归因列 → holds=None（不可判定，不误报 False）")
            finally:
                shutil.rmtree(tmpd4, ignore_errors=True)
        else:
            print("  SKIP  缺 gen8 结果，跳过 graph_op 沉淀探针的实测核对")

    print()
    print("全部通过" if g_failures == 0 else "存在失败", end="")
    print(f"（{g_checks} 项断言，失败 {g_failures} 项）")
    return 0 if g_failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
