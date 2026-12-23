#!/usr/bin/env python3
"""前提探针：把「诊断依赖的、可从数据直接判定的命题」算出来。

## 为什么需要它

2026-12-23 第 1 代的 LLM 诊断臂产出了一个**字面 no-op**：它引用的数字全对
（slot 0 命中率 0.0784、37/51 预算耗尽、10 案零链），但因果前提是
「`BindHeadFromFacts` 绑定失败 → 退回 root_var→anchor → Ground 空转烧预算」。
这个前提可被数据直接证伪——实测 300/300 案的 `OBS_FACT` 标签恒等于
goal condition、anchor 恒为该边的宾语，所以 head 的两个变元总能绑出来，
绑定从不失败；而每案只有 1 个 anchor，循环换序也不改变任何枚举结果。

代价是一整代：一次 LLM 调用 + 一次编译 + 一次全量评测，
以及谱系里一条「reject，分数没变好」的记录——而真相是**压根没试到**。

**根因不是模型不会推理，是它没有可核对的前提。** LLM 擅长从数字里看出模式
（它确实独立注意到了规则版没用的 slot 0 信号），但不擅长核对
「某个代码分支在这份数据上是否可达」——后者是程序的活，而且很便宜。

## 机制

1. 本模块算出一组**命题**（probe），每条含：id、自然语言陈述、实测值、
   `holds`（True / False / None=不是布尔命题）、以及真/假各自意味着什么。
2. 探针结果**先喂给诊断器**（写进 prompt 的 `<premises>` 段），
   于是 LLM 不必猜——它是在一份已知事实清单上做选择。
3. 诊断器产出的 issue 必须声明 `depends_on_premises: [probe_id, ...]`。
   声明是从给定清单里**选**，不是发明，因此可机械校验。
4. 任何被声明的前提 `holds == False` → issue 在花费一代之前被驳回，
   并把反证回灌给 LLM 重试。

## 为什么不直接让 LLM 自查

`llm_author.py` 的 prompt 已经明确邀请过质疑（「若前提不成立，不要照它改，
先说明反证」），gen1_llm 的作者**没有提出任何质疑**，而是把诊断原样复述再实现。
很可能因为诊断与作者是同一个模型，让它质疑自己上一轮的输出，
它既没动机也没新信息。把可判定的命题交给程序判定，不依赖模型的自觉。
"""

import collections
import csv
import json
import os

csv.field_size_limit(10**9)


class Probe:
    """一条可判定的命题。

    holds 为 None 表示这不是布尔命题（例如分布），只提供事实供参考；
    此时它不能被用来驳回 issue，也不能被 issue 声明为「成立的前提」。
    """

    __slots__ = ("id", "statement", "value", "holds", "if_true", "if_false",
                 "source")

    def __init__(self, pid, statement, value, holds=None, if_true="",
                 if_false="", source=""):
        self.id = pid
        self.statement = statement
        self.value = value
        self.holds = holds
        self.if_true = if_true
        self.if_false = if_false
        self.source = source

    def to_dict(self):
        return {"id": self.id, "statement": self.statement,
                "value": self.value, "holds": self.holds,
                "if_true": self.if_true, "if_false": self.if_false,
                "source": self.source}


def _load_case_records(path):
    """把 case IR 读成 {记录类型: {case_id: [字段...]}}。"""
    rec = collections.defaultdict(lambda: collections.defaultdict(list))
    with open(path, encoding="utf-8") as f:
        for line in f:
            p = line.rstrip("\n").split("\t")
            if len(p) < 2 or p[0].startswith("#"):
                continue
            rec[p[0]][p[1]].append(p[2:])
    return rec


def _parse_edge_fact(text):
    """"e(src,label,dst)" → (src, label, dst) 的字符串三元组；解析不出返回 None。

    与 Kernel 的 EdgeFactId 格式一致（kernel/include/rsi/kernel/language.h）。
    这里只做形状校验，不猜：格式不对就返回 None，让调用方把它算进
    「不可解析」的计数，而不是当成 0 或跳过。
    """
    t = text.strip()
    if len(t) < 6 or t[0] != "e" or t[1] != "(" or t[-1] != ")":
        return None
    parts = t[2:-1].split(",")
    if len(parts) != 3:
        return None
    return tuple(parts)


def _load_guidance(path):
    """读 guidance 缓存，返回 [{template_id, head, atoms, var_types}]。"""
    out = []
    cur = None
    with open(path, encoding="utf-8") as f:
        for line in f:
            p = line.rstrip("\n").split("\t")
            if not p or p[0].startswith("#"):
                continue
            if p[0] == "TEMPLATE":
                cur = {"template_id": p[1], "goal": p[2], "head": None,
                       "atoms": [], "var_types": []}
                out.append(cur)
            elif cur is None:
                continue
            elif p[0] == "VAR":
                # VAR  tid idx name type；type 为空 = 不受类型约束
                cur["var_types"].append(p[4] if len(p) > 4 else "")
            elif p[0] == "ATOM":
                cur["atoms"].append({"negated": p[2], "kind": p[3],
                                     "vx": p[4], "vy": p[5], "name": p[6]})
            elif p[0] == "HEAD":
                cur["head"] = {"kind": p[2], "vx": p[3], "vy": p[4],
                               "name": p[5]}
    return out


# ---------------------------------------------------------------------------
# 数据集探针：从 case IR + guidance 缓存算，与 Solver 无关
# ---------------------------------------------------------------------------

def dataset_probes(cases_path, guidance_path):
    rec = _load_case_records(cases_path)
    templates = _load_guidance(guidance_path) if guidance_path else []
    probes = []

    all_ids = sorted(rec.get("CASE", {}), key=lambda x: (len(x), x))

    # **参与案例集**：有有效 goal condition（>= 0）且有至少一个 anchor。
    #
    # 所有数据集探针都只在这个集合上统计，被排除的案单独计数。
    # 不这么做会把「缺席」读成「另一种取值」——本文件里连着犯了两次：
    #   P6 把 255 个 goal = kInvalidSymbol(-1) 的被排除案算成
    #      「第 2 种 goal condition」，报 ❌ 并给出误导含义
    #      「缓存需按 condition 分组」；
    #   P3 把同样这 255 个「0 个 anchor」的案算成 anchor 数分布的一个取值，
    #      报 ❌ 并给出误导含义「有案例带多个 anchor，循环顺序会影响预算分配」
    #      ——而实际没有任何案例有 >1 个 anchor。
    # 一条被证伪的前提喂给诊断器，本身就会引发错误诊断；
    # 前提校验器自己出错比没有校验更糟，因为它带着「已核对」的可信度。
    def _valid_goal(cid):
        g = rec["GOAL"].get(cid, [])
        return bool(g) and int(g[0][0]) >= 0

    case_ids = [cid for cid in all_ids
                if _valid_goal(cid) and rec["ANCHOR"].get(cid)]
    excluded_ids = [cid for cid in all_ids if cid not in set(case_ids)]

    # --- P1：OBS_FACT 的标签是否恒等于 goal condition -------------------
    # 决定 head 能否从 observation.facts 绑出来。
    total = mismatch = unparsable = no_fact = 0
    anchor_is_dst = anchor_is_src = 0
    anchors_per_case = collections.Counter()
    for cid in case_ids:
        goals = rec["GOAL"].get(cid, [])
        facts = rec["OBS_FACT"].get(cid, [])
        anchors = rec["ANCHOR"].get(cid, [])
        anchors_per_case[len(anchors)] += 1
        if not goals or not facts:
            no_fact += 1
            continue
        goal = goals[0][0]
        for f in facts:
            e = _parse_edge_fact(f[0])
            if e is None:
                unparsable += 1
                continue
            total += 1
            if e[1] != goal:
                mismatch += 1
            if anchors and anchors[0][0] == e[2]:
                anchor_is_dst += 1
            if anchors and anchors[0][0] == e[0]:
                anchor_is_src += 1
    probes.append(Probe(
        "obs_fact_label_equals_goal",
        "每个案例 OBS_FACT 的边标签都等于该案的 goal condition",
        {"checked": total, "mismatch": mismatch,
         "unparsable": unparsable, "cases_without_fact": no_fact,
         "participating_cases": len(case_ids),
         "excluded_cases": len(excluded_ids)},
        holds=(total > 0 and mismatch == 0 and unparsable == 0),
        if_true="head 的两个变元总能从 observation.facts 绑出来，"
                "「绑定失败退回 root_var→anchor」这条分支不可达。"
                "任何以『绑定失败』为前提的诊断都不成立。",
        if_false="存在标签不匹配的案，那些案上 head 绑不全、会退回兜底绑定。",
        source="cases.tsv 的 GOAL / OBS_FACT 记录"))

    # --- P2：anchor 是目标事实的宾语还是主语 ----------------------------
    probes.append(Probe(
        "anchor_is_fact_object",
        "anchor 恒等于 OBS_FACT 那条边的 **dst**（宾语），而非 src",
        {"anchor_is_dst": anchor_is_dst, "anchor_is_src": anchor_is_src,
         "checked": total},
        holds=(total > 0 and anchor_is_dst == total and anchor_is_src == 0),
        if_true="anchor 是 goal condition 的宾语。把 root_var（通常是 head 的"
                "主语位）绑到 anchor 是**错的**，会让类型检查刷掉全部匹配。"
                "这也意味着『anchor 与 root_var 对不上』类诊断的前提不成立。",
        if_false="anchor 不总是宾语，绑定策略需要按案判断。",
        source="cases.tsv 的 ANCHOR / OBS_FACT 记录"))

    # --- P3：每案 anchor 数 --------------------------------------------
    probes.append(Probe(
        "single_anchor_per_case",
        "每个案例只有 1 个 anchor",
        dict(sorted(anchors_per_case.items())),
        holds=(set(anchors_per_case) == {1}),
        if_true="anchor 外层循环每案只跑一轮，**把 anchor 与 rule 的循环"
                "换序不改变任何枚举结果**，此类改动是 no-op。",
        if_false="有案例带多个 anchor，循环顺序会影响预算分配。",
        source="cases.tsv 的 ANCHOR 记录"))

    # --- P4：所有模板是否共享同一个 head --------------------------------
    # 决定「按 head 去重」会不会把所有链压成一条。
    heads = collections.Counter()
    for t in templates:
        if t["head"]:
            heads[(t["head"]["vx"], t["head"]["vy"], t["head"]["name"])] += 1
    probes.append(Probe(
        "all_templates_share_head",
        "guidance 缓存里所有模板的 head 谓词完全相同",
        {"templates": len(templates), "distinct_heads": len(heads),
         "heads": [f"{k[2]}(x{k[0]},x{k[1]})×{v}"
                   for k, v in heads.most_common(5)]},
        holds=(len(heads) == 1 and len(templates) > 0),
        if_true="同一 anchor 下所有链的 head 三元组**必然相同**，"
                "因此「按 head 去重」等价于「每个目标只留一条链」，"
                "它会大幅抬 precision；也意味着 head 去重与 beam_cap=1 "
                "在产出上等效（实测两者 cov 与 f1 逐 seed 相同）。",
        if_false="不同模板的 head 不同，按 head 去重不会塌缩成一条链。",
        source="guidance 缓存的 HEAD 记录"))

    # --- P5：模板的变量类型是否受约束 ----------------------------------
    n_vars = sum(len(t["var_types"]) for t in templates)
    n_typed = sum(1 for t in templates for v in t["var_types"] if v)
    probes.append(Probe(
        "template_var_types_unconstrained",
        "guidance 模板的变量类型全部留空（= 不受类型约束）",
        {"vars_total": n_vars, "vars_typed": n_typed},
        holds=(n_vars > 0 and n_typed == 0),
        if_true="类型检查不会刷掉任何 grounding，因此「类型约束过紧导致"
                "零匹配」类诊断的前提不成立；零链案的成因要到别处找。",
        if_false="有变量带类型约束，类型不匹配会导致匹配被刷掉。",
        source="guidance 缓存的 VAR 记录"))

    # --- P6：goal condition 的种类数 -----------------------------------
    #
    # 必须把 kInvalidSymbol（-1）单独算，不能混进「种类数」。
    # 实测 555 案里 300 案是 discloses、**255 案是 -1**，而那 255 案正是
    # golden 未解析而被排除的案——它们的 -1 表示「没有 goal condition」，
    # 不是「另一种 goal condition」。
    # 第一版没区分，于是这条探针报「❌ 不成立，distinct_goals = 2」，
    # 并给出误导性含义「缓存需按 condition 分组」。
    # 一条被证伪的前提喂给诊断器，本身就会引发错误诊断——
    # 前提校验器自己出错，比没有校验更糟，因为它带着「已核对」的可信度。
    goals = collections.Counter(
        rec["GOAL"][cid][0][0] for cid in case_ids if rec["GOAL"].get(cid))
    valid_goals = {g: n for g, n in goals.items() if int(g) >= 0}
    invalid_goal_cases = len(excluded_ids)
    probes.append(Probe(
        "single_goal_condition",
        "全部**有 goal condition 的**案例共用同一个 goal condition",
        {"distinct_valid_goals": len(valid_goals),
         "cases_with_valid_goal": sum(valid_goals.values()),
         "cases_without_goal": invalid_goal_cases,
         "note": "被排除的案 goal = kInvalidSymbol(-1) 且无 anchor，"
                 "那是「没有 goal condition」而不是「另一种 goal condition」，"
                 "因此不计入 distinct_valid_goals"},
        holds=(len(valid_goals) == 1),
        if_true="一次 guidance 请求即可覆盖全部可评分案例，模板缓存的命中率"
                "与 goal condition 无关；也意味着 local mining 的 anchor 组"
                " V_g 覆盖全部可评分案例（Σ_tr = ∅ 时挖掘通道仍不可用，"
                "因为它需要跨案累积）。",
        if_false="有多种**有效**的 goal condition，缓存需按 condition 分组，"
                "且要核对每种都有对应模板（否则那些案会走 fallback，"
                "于是不能声称提议通道的收益）。",
        source="cases.tsv 的 GOAL 记录"))

    # --- P6b：被排除的案占比 -------------------------------------------
    # 单列出来，因为它决定所有分数的**分母口径**：
    # 「在 300 案上 mean = X」与「在 555 案上 mean = X」不可比。
    probes.append(Probe(
        "excluded_cases_fraction",
        "被排除（golden 未解析）的案例占比",
        {"excluded": len(excluded_ids), "participating": len(case_ids),
         "total": len(all_ids),
         "fraction": round(len(excluded_ids) / max(len(all_ids), 1), 4)},
        holds=None,   # 这是事实，不是待判定的前提
        source="cases.tsv 的 GOAL / ANCHOR 记录（无有效 goal 或无 anchor 即被排除）"))

    # --- P7：掩码事实与 golden 路径的关系 -------------------------------
    masked_total = masked_in_golden = 0
    for cid in case_ids:
        msk = {m[0] for m in rec["MASKED"].get(cid, [])}
        if not msk:
            continue
        nodes = {int(a[0]): int(a[1]) for a in rec["GP_NODE"].get(cid, [])}
        rels = {int(a[0]): int(a[1]) for a in rec["GP_REL"].get(cid, [])}
        masked_total += len(msk)
        for i, lab in rels.items():
            if i in nodes and i + 1 in nodes:
                if f"e({nodes[i]},{lab},{nodes[i+1]})" in msk:
                    masked_in_golden += 1
    probes.append(Probe(
        "masked_fact_is_golden_hop",
        "被掩掉的事实同时是 golden 路径的一跳",
        {"masked_total": masked_total, "masked_in_golden": masked_in_golden},
        holds=(masked_total > 0 and masked_total == masked_in_golden),
        if_true="掩码的作用是阻断「用结论解释结论」：被掩的边正是 head 本身，"
                "它作为**结论**出现是允许的，作为**叶前提**则被拒。"
                "因此 golden 路径仍可被完整认证（经 head 而非叶前提）。",
        if_false="有掩码事实不在 golden 路径上，掩码范围需要重新核对。",
        source="cases.tsv 的 MASKED / GP_NODE / GP_REL 记录"))

    # --- P8：槽数分布 ---------------------------------------------------
    slots = collections.Counter(
        len(rec["GP_ENT"].get(cid, [])) for cid in case_ids
        if rec["GP_ENT"].get(cid))
    probes.append(Probe(
        "slot_count_distribution",
        "golden 实体槽数的分布（变长，不是固定 3 槽）",
        dict(sorted(slots.items())),
        holds=None,   # 分布不是布尔命题
        source="cases.tsv 的 GP_ENT 记录"))

    # --- P9：guidance 是否有 fallback ----------------------------------
    # 这条要从评测结果算，数据集侧只声明它必须为 0 才可声称提议通道的收益。
    probes.append(Probe(
        "no_guidance_fallback",
        "所有案例的 guidance 请求都命中缓存（fallbacks = 0）",
        {"note": "该命题由 runtime_probes 从评测结果算，此处仅登记 id"},
        holds=None,
        source="评测结果的 guidance_fallbacks 列"))

    return probes


# ---------------------------------------------------------------------------
# 运行期探针：从评测结果 TSV 算
# ---------------------------------------------------------------------------

def _fnum(row, key):
    try:
        return float(row.get(key) or 0.0)
    except ValueError:
        return 0.0


def runtime_probes(results_path):
    with open(results_path, encoding="utf-8") as f:
        rows = list(csv.DictReader(
            (line for line in f if not line.startswith("#")), delimiter="\t"))
    ok = [r for r in rows if r.get("status") == "ok"]
    probes = []
    if not ok:
        return [Probe("no_scorable_cases", "结果文件里没有可评分案",
                      {"rows": len(rows)}, holds=False,
                      if_true="", if_false="无法从这份结果算任何运行期前提。",
                      source=results_path)]

    n = len(ok)
    fallbacks = sum(int(_fnum(r, "guidance_fallbacks")) for r in rows)
    calls = sum(int(_fnum(r, "guidance_calls")) for r in rows)
    probes.append(Probe(
        "no_guidance_fallback",
        "所有 guidance 请求都命中缓存（fallbacks = 0）",
        {"calls": calls, "fallbacks": fallbacks},
        holds=(fallbacks == 0),
        if_true="可以声称提议通道起了作用。",
        if_false="**有案例走了 canonical fallback，本轮结果不能用于声称"
                "LLM 提议的收益**（guidance_cache.h 记录的纪律）。",
        source="评测结果的 guidance_calls / guidance_fallbacks 列"))

    exhausted = sum(1 for r in ok if r.get("budget_exhausted") == "1")
    probes.append(Probe(
        "budget_binds",
        "搜索预算确实咬住（有案例耗尽）",
        {"exhausted": exhausted, "scorable": n,
         "fraction": round(exhausted / n, 4)},
        holds=(exhausted > 0),
        if_true="预算是真实约束，因此「少花预算换同样质量」是可测的策略差异。",
        if_false="预算从未成为约束，此时 entity_coverage 对链数单调不减，"
                "「多吐链」必然最高分，任何基于 coverage 的比较都失去意义"
                "（见 architecture.md §15.9）。",
        source="评测结果的 budget_exhausted 列"))

    zero = [r for r in ok if int(_fnum(r, "chains")) == 0]
    zero_exhausted = sum(1 for r in zero if r.get("budget_exhausted") == "1")
    probes.append(Probe(
        "zero_chain_cases_exhaust_budget",
        "零链案的预算是耗尽的（钱花完了但没产出）",
        {"zero_chain_cases": len(zero),
         "of_which_exhausted": zero_exhausted},
        holds=(len(zero) == 0 or zero_exhausted == len(zero)),
        if_true="零链案的成因是**预算被烧光**，不是「没有可用模板」或"
                "「Ground 产出 0 个应用」。诊断应指向预算分配，"
                "而不是指向绑定或类型约束。",
        if_false="有零链案并未耗尽预算，说明它们在预算之内就什么都没找到，"
                "成因与预算无关。",
        source="评测结果的 chains / budget_exhausted 列"))

    # head 去重的可行性：链数远大于案数，说明每个目标产出了多条链
    chains = [int(_fnum(r, "chains")) for r in ok]
    multi = sum(1 for c in chains if c > 1)
    probes.append(Probe(
        "multiple_chains_per_target",
        "多数案例产出多条链（同一目标有多条竞争解释）",
        {"cases_with_gt1_chain": multi, "scorable": n,
         "chains_total": sum(chains), "chains_mean": round(sum(chains) / n, 2),
         "chains_max": max(chains)},
        holds=(multi > n * 0.2),
        if_true="存在过生成，按 head 去重或设 beam 上限有明确的 precision 收益。",
        if_false="每案链数已接近 1，去重与 beam 上限都没有作用空间。",
        source="评测结果的 chains 列"))

    # 有没有「跑了但零产出」的案。单独一条，因为它是可被修复的**目标状态**：
    # 诊断若声称「我的改动能消掉零链案」，就需要一条能翻转的探针来核对。
    # zero_chain_cases_exhaust_budget 只说「零链案的预算是耗尽的」，
    # 零链案数为 0 时它空转为真，无法当作后置条件。
    probes.append(Probe(
        "has_zero_chain_cases",
        "存在跑了但产出 0 条链的可评分案",
        {"zero_chain_cases": len(zero), "scorable": n,
         "fraction": round(len(zero) / n, 4)},
        holds=(len(zero) > 0),
        if_true="有案例在预算内什么都没产出，recall 与 entity_coverage 被系统性压低。",
        if_false="每个可评分案都至少产出一条链。",
        source="评测结果的 chains 列"))

    k2_bad = [r for r in rows if r.get("k2_violations")]
    probes.append(Probe(
        "k2_all_pass",
        "所有可评分案都通过 K2 的六条检查",
        {"k2_pass": sum(1 for r in ok if r.get("k2_ok") == "1"),
         "scorable": n, "cases_with_violations": len(k2_bad),
         "violations": sorted({v for r in k2_bad for v in
                               (r.get("k2_violations") or "").split("|") if v})},
        holds=(not k2_bad),
        if_true="输出契约合规，可以谈分数。",
        if_false="**先修合规性再谈分数**：K2 不过的案直接不可评分，"
                "任何 fitness 改进都被它吃掉。",
        source="评测结果的 k2_ok / k2_violations 列"))

    gc_bad = [r for r in ok if r.get("gate_c_pass") != "1"]
    probes.append(Probe(
        "gate_c_all_pass",
        "所有可评分案都通过 Gate C（成本归因守恒）",
        {"gate_c_pass": sum(1 for r in ok if r.get("gate_c_pass") == "1"),
         "scorable": n, "failing": len(gc_bad)},
        holds=(not gc_bad),
        if_true="墙钟归因完整，成本没有被挪进不计费的桶。",
        if_false="有案例的墙钟归因不完整，**成本类结论不可信**，"
                "应先查 Gate C 再谈 cost 键。",
        source="评测结果的 gate_c_pass 列"))

    # precision 与 recall 的相对位置：决定主键 f1 的短板在哪一侧
    prec = [_fnum(r, "path_precision") for r in ok]
    rec_ = [_fnum(r, "path_recall") for r in ok]
    mp, mr = sum(prec) / n, sum(rec_) / n
    probes.append(Probe(
        "precision_is_the_short_side",
        "path_precision 显著低于 path_recall（f1 的短板在 precision 一侧）",
        {"mean_precision": round(mp, 6), "mean_recall": round(mr, 6),
         "ratio": round(mp / mr, 4) if mr else None},
        holds=(mr > 0 and mp < 0.5 * mr),
        if_true="主键 path_f1 是 precision 与 recall 的调和平均、对短板敏感，"
                "因此**抬 precision 的边际收益最大**；任何抬 recall 的改动"
                "（例如放宽探索）都会压低 f1。",
        if_false="precision 不是短板，应查 recall 或 cost 侧。",
        source="评测结果的 path_precision / path_recall 列"))

    return probes


def all_probes(cases_path, guidance_path, results_path=None):
    """数据集探针 + 运行期探针，按 id 去重（运行期覆盖数据集侧的占位）。"""
    out = {}
    for p in dataset_probes(cases_path, guidance_path):
        out[p.id] = p
    if results_path and os.path.exists(results_path):
        for p in runtime_probes(results_path):
            out[p.id] = p   # 运行期的值更权威
    return list(out.values())


def format_for_prompt(probes):
    """压成 prompt 里的 <premises> 段。

    每条都给出「若成立意味着什么」，因为诊断器需要的不是原始数字，
    而是这些数字**排除了哪些解释**。只给数字的话，模型仍会自己推断，
    而它推断出的因果链正是第 1 代 LLM 臂出错的地方。
    """
    lines = []
    for p in probes:
        if p.holds is True:
            mark = "✅ 成立"
        elif p.holds is False:
            mark = "❌ 不成立"
        else:
            mark = "ℹ 事实（非布尔命题）"
        lines.append(f"- [{p.id}] {mark}\n"
                     f"  命题：{p.statement}\n"
                     f"  实测：{json.dumps(p.value, ensure_ascii=False)}")
        if p.holds is True and p.if_true:
            lines.append(f"  → 意味着：{p.if_true}")
        if p.holds is False and p.if_false:
            lines.append(f"  → 意味着：{p.if_false}")
        lines.append(f"  来源：{p.source}")
    return "\n".join(lines)


def refute(probes, declared_ids):
    """核对 issue 声明的前提。返回 (可判定, 被证伪的列表, 未知 id 列表)。

    - 被证伪：声明了某条 probe 而它 holds == False → issue 的前提不成立。
    - 未知 id：声明了清单里没有的 id → 说明模型在发明前提，
      这比声明错更严重（发明出来的前提无法核对）。
    - holds 为 None 的 probe 被声明时不算证伪也不算支持，单独报出来：
      它是分布类事实，不能当布尔前提用。
    """
    by_id = {p.id: p for p in probes}
    unknown = [i for i in declared_ids if i not in by_id]
    refuted = [by_id[i] for i in declared_ids
               if i in by_id and by_id[i].holds is False]
    non_bool = [by_id[i] for i in declared_ids
                if i in by_id and by_id[i].holds is None]
    return (len(unknown) == 0 and len(refuted) == 0), refuted, unknown, non_bool


if __name__ == "__main__":
    import argparse
    import sys
    ap = argparse.ArgumentParser()
    ap.add_argument("--cases", required=True)
    ap.add_argument("--guidance", required=True)
    ap.add_argument("--results", default="")
    ap.add_argument("--json", default="", help="把探针结果写到此路径")
    args = ap.parse_args()
    ps = all_probes(args.cases, args.guidance, args.results or None)
    print(format_for_prompt(ps))
    n_true = sum(1 for p in ps if p.holds is True)
    n_false = sum(1 for p in ps if p.holds is False)
    n_info = sum(1 for p in ps if p.holds is None)
    print(f"\n共 {len(ps)} 条：成立 {n_true}、不成立 {n_false}、事实 {n_info}",
          file=sys.stderr)
    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump([p.to_dict() for p in ps], f, ensure_ascii=False, indent=1)
