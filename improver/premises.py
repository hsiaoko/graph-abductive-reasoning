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
import re
import statistics as st

csv.field_size_limit(10**9)

# 「目标已达成后仍在花钱」的判定阈值。
#
# 0.5：首张证书之后花掉超过一半搜索预算。取一半而不是更低，是因为多模板
# 搜索天然会在首个成功之后继续试别的模板，占比略高属正常；实测浪费型
# （谱系 gen4）与早停型（旋钮 beam_cap=1）相距很远，阈值放中间即可，
# 不需要精调。
# 1.0 条链：每案平均只留一条链，说明后续花费没换来更多产出。
#
# 两个条件必须**同时**满足才判浪费：占比高但保留多条链是正当的多目标搜索，
# 只留一条链但占比低说明本来就早停。理由见 spends_after_goal_achieved 探针。
POST_FIRST_CERT_WASTE_FRAC = 0.5
POST_FIRST_CERT_WASTE_CHAINS = 1.0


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

    # --- P10：模板前件深度能否覆盖 golden 路径的跳数 ---------------------
    #
    # 一条单 motif 链派生的三元组 = head + 全部**正**前件。
    # golden 路径有 h 个三元组（= GP_REL 记录数）。
    # 若 1 + 正前件数 < h，则该案 recall 的**结构上限**就是 (1+正前件数)/h，
    # 无论怎么调预算、排序、去重都突破不了——那需要多跳链组装
    # （contract.md §7 列的可演化面之一：「链的组装方式（单跳 / 多跳）」）。
    depths = collections.Counter()
    for t in templates:
        pos = sum(1 for a in t["atoms"] if a.get("negated") == "0")
        depths[1 + pos] += 1     # head + 正前件
    max_depth = max(depths) if depths else 0
    hops = collections.Counter()
    for cid in case_ids:
        rels = rec["GP_REL"].get(cid, [])
        if rels:
            hops[len(rels)] += 1
    # 逐案的 recall 结构上限，按案数加权
    covered = sum(n * min(max_depth, h) for h, n in hops.items())
    total = sum(n * h for h, n in hops.items())
    ceiling = covered / total if total else None
    insufficient = {str(h): n for h, n in sorted(hops.items()) if h > max_depth}
    probes.append(Probe(
        "template_depth_can_cover_golden_path",
        "单个 motif 派生的三元组数 ≥ golden 路径的跳数（对所有案）",
        {"template_derived_triple_counts": dict(sorted(depths.items())),
         "max_derived_triples": max_depth,
         "golden_hop_distribution": {str(k): v for k, v in sorted(hops.items())},
         "cases_exceeding_depth": insufficient,
         "recall_structural_ceiling": round(ceiling, 4) if ceiling else None},
        holds=(not insufficient and max_depth > 0),
        if_true="单 motif 链在结构上足以覆盖全部 golden 跳，"
                "recall 上不去应从策略或预算找原因。",
        if_false="**有案例的 golden 跳数超过单 motif 能派生的三元组数**，"
                 "这些案的 recall 有结构性上限，调预算/排序/去重都突破不了。"
                 "唯一的出路是**多跳链组装**（把上一个 motif 的结论当作"
                 "下一个 motif 的前提），那是 contract.md §7 列的可演化面。"
                 "recall_structural_ceiling 给出了在当前模板深度下 recall 的"
                 "加权上限——**任何改动的 recall 都不可能超过它**，"
                 "所以拿它当目标之前先确认它有多高。"
                 "⚠ 本条是**静态**事实（只取决于单 motif 深度与 golden 跳数）："
                 "多跳链组装**不会**让它翻 True（多跳是把多个 motif 链起来，"
                 "单个 motif 的派生深度不变）。所以**不要**把它当 depends_on "
                 "前提或 expected_change 声明（声明了必被证伪）；要追踪多跳本身"
                 "有没有效，用运行期探针 multi_hop_fired_but_recall_at_ceiling。",
        source="guidance 缓存的 ATOM 记录 + cases.tsv 的 GP_REL 记录"))

    return probes


# ---------------------------------------------------------------------------
# 运行期探针：从评测结果 TSV 算
# ---------------------------------------------------------------------------

def _fnum(row, key):
    try:
        return float(row.get(key) or 0.0)
    except ValueError:
        return 0.0


def _scan_schema_view_accessors():
    """扫 solver_api.h 里 SchemaView 声明的方法名。

    用静态扫描而不是写死一个布尔值：SchemaView 是窄腰的一部分，
    将来若加了按关系的频次访问器，这条探针必须自动跟着翻转，
    否则它会继续告诉诊断器「排序类改动不可行」，而那时已经可行了。
    写死常量的探针是谎言的温床——它带着「已核对」的可信度。
    """
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                        "kernel", "include", "rsi", "kernel", "solver_api.h")
    if not os.path.exists(path):
        return None, path
    with open(path, encoding="utf-8") as f:
        body = f.read()
    begin = body.find("class SchemaView")
    if begin < 0:
        return None, path
    end = body.find("\nclass ", begin + 1)
    section = body[begin:end if end > 0 else len(body)]
    names = re.findall(r"virtual\s+[\w:<>,\s\*&]+?\b(\w+)\s*\([^)]*\)\s*const\s*=\s*0",
                       section)
    return sorted(set(names)), path


# 「按关系的边频次」这类访问器的名字模式。命中任一个即认为可排序。
_FREQ_ACCESSOR_RE = re.compile(
    r"(edge_count_of|edges_of_label|label_frequency|edge_frequency|"
    r"count_of_label|degree_of_label|relation_count)")


def api_capability_probes():
    """Solver 经窄腰能拿到什么。这决定哪些改法**可实施**。

    第 2 代之所以是 no-op，一半原因是排序键恒定，另一半是它提议的键
    （按关系频次排序）在当前 SchemaView 下**根本无从计算**——
    SchemaView 只给 edge_types() 与全局 edge_count()，没有按关系的计数。
    诊断器不知道这一点，于是提议了一个既恒定又不可算的键。
    """
    names, path = _scan_schema_view_accessors()
    probes = []
    if names is None:
        probes.append(Probe(
            "schema_view_scannable", "能扫到 SchemaView 的方法声明",
            {"path": path}, holds=False,
            if_false="扫不到 SchemaView，API 能力探针全部失效，"
                     "诊断器将不知道哪些改法可实施。",
            source=path))
        return probes
    joined = " ".join(names)
    has_freq = bool(_FREQ_ACCESSOR_RE.search(joined))
    probes.append(Probe(
        "schema_exposes_per_relation_counts",
        "SchemaView 暴露了「按关系/标签的边计数」访问器",
        {"accessors": names, "matched_frequency_accessor": has_freq},
        holds=has_freq,
        if_true="Solver 可以在运行期按关系频次给模板排序，"
                "因此「频次优先」类的排序改法是**可实施**的。",
        if_false="Solver **拿不到**按关系的边频次（只有 edge_types() 与全局 "
                 "edge_count()）。因此任何「按关系频次排序模板」的改法都无从计算，"
                 "提出来只会是 no-op。要按频次排序得先扩 SchemaView"
                 "（属 Kernel API 变更，走 §11.1 人工审计）。"
                 "在扩之前，解决「预算被前几个模板烧光」只能走**不依赖区分键**的路子："
                 "给单次 Ground 设扩展上限、按模板分阶段配预算、"
                 "或在预算接近耗尽时保留余量给尚未尝试的模板。",
        source=f"{path} 的 SchemaView 声明（静态扫描，随头文件自动更新）"))
    return probes


def budget_scaling_probes(scaled_results_path, original_zero_chain_cases):
    """「零链案在放大预算后能否产出链」——区分两种成因的决定性实验。

    零链案有两种完全不同的成因，处置相反：
      (i)  预算饿死：能出结果的模板排在后面，前面的把预算烧光了
           → 处置是预算分配 / 扩展上限，与模板内容无关
      (ii) 压根没有可用模板：该案的 head 前件在图里没有匹配
           → 处置是提议侧（换模板、多跳组装），调预算无用
    只看原预算下的输出**分不出这两者**：两者都表现为 chains=0 且
    budget_exhausted=1（(ii) 也会把预算烧在徒劳的枚举上）。

    因此必须做一次放大预算的重跑。这不是推测，是实验。
    """
    probes = []
    if not scaled_results_path or not os.path.exists(scaled_results_path):
        probes.append(Probe(
            "zero_chain_cases_recover_with_budget",
            "零链案在放大预算后能产出链",
            {"note": "未提供放大预算的重跑结果，无法判定成因是 (i) 还是 (ii)"},
            holds=None,   # 测不出来就是测不出来，不猜
            source="需要 --budget-scaled-results"))
        return probes
    with open(scaled_results_path, encoding="utf-8") as f:
        rows = [r for r in csv.DictReader(
            (line for line in f if not line.startswith("#")), delimiter="\t")
            if r.get("status") == "ok"]
    if not rows:
        probes.append(Probe(
            "zero_chain_cases_recover_with_budget",
            "零链案在放大预算后能产出链",
            {"note": "放大预算的结果文件里没有可评分案"},
            holds=None, source=scaled_results_path))
        return probes
    recovered = [r for r in rows if float(r.get("chains") or 0) > 0]
    still_zero = [r for r in rows if float(r.get("chains") or 0) == 0]
    graph_ops = [float(r.get("spent_graph_op") or 0) for r in rows]
    probes.append(Probe(
        "zero_chain_cases_recover_with_budget",
        "零链案在放大预算后能产出链（→ 成因是预算饿死，不是没有可用模板）",
        {"rerun_cases": len(rows), "recovered": len(recovered),
         "still_zero": len(still_zero),
         "graph_op_min": round(min(graph_ops), 1) if graph_ops else None,
         "graph_op_max": round(max(graph_ops), 1) if graph_ops else None,
         "original_zero_chain_cases": original_zero_chain_cases},
        holds=(len(recovered) == len(rows) and len(rows) > 0),
        if_true="成因是 **(i) 预算饿死**：能出结果的模板确实存在，只是排不到。"
                "处置是预算分配 / 单次 Ground 的扩展上限，"
                "**不要**去改模板或提议侧。"
                "注意 min/max graph_op 给出了「要出结果至少需要多少额度」的量级。",
        if_false="有案在放大预算后仍然零链 → 至少部分是 **(ii) 没有可用模板**。"
                 "对这些案调预算无用，处置在提议侧（换模板 / 多跳组装）。",
        source=scaled_results_path))
    return probes


def _cheapest_productive_template(scaled_dir):
    """从「按模板数递增」的一组重跑结果里，找出最便宜的**单个**有效模板。

    输入是 `<scaled_dir>/template_sweep/mt<k>.tsv` 一族文件（k = 用到的模板数），
    都在放大预算下跑。取链数首次 > 0 的那个 k，其 graph_op 增量除以案数
    就是「第 k 个模板单独所需的 graph_op」。

    为什么不能拿一次完整跑的案级总量当需求：总量里含全部不产出模板的开销，
    它是单模板需求的**上界**。用上界判「够不够」会把缺口算大，
    在真实需求低于预算时给出相反的错误结论。
    """
    sweep_dir = os.path.join(os.path.dirname(scaled_dir) if os.path.isdir(scaled_dir)
                             else os.path.dirname(scaled_dir), "template_sweep")
    if not os.path.isdir(sweep_dir):
        return None
    ks = []
    for name in os.listdir(sweep_dir):
        if name.startswith("mt") and name.endswith(".tsv"):
            try:
                ks.append((int(name[2:-4]), os.path.join(sweep_dir, name)))
            except ValueError:
                continue
    if not ks:
        return None
    ks.sort()

    def total_graph_op_and_chains(path):
        with open(path, encoding="utf-8") as f:
            rows = [r for r in csv.DictReader(
                (line for line in f if not line.startswith("#")),
                delimiter="\t") if r.get("status") == "ok"]
        g = sum(float(r.get("spent_graph_op") or 0.0) for r in rows)
        c = sum(int(float(r.get("chains") or 0)) for r in rows)
        return g, c, len(rows)

    prev_g = 0.0
    for k, path in ks:
        g, c, n = total_graph_op_and_chains(path)
        if c > 0:
            return {"productive_at_k": k, "templates_tried": k,
                    "graph_op_increment_total": round(g - prev_g, 1),
                    "cases": n,
                    "graph_op_per_case": round((g - prev_g) / n, 1) if n else None,
                    "chains_at_k": c,
                    "sweep_dir": sweep_dir}
        prev_g = g
    return {"productive_at_k": None, "note": "扫到最大模板数仍无链",
            "sweep_dir": sweep_dir}


def budget_sufficiency_probes(scaled_results_path, search_budget_graph_op):
    """预算是否够**一次**有效 Ground。这决定「重新分配预算」这类改法可不可行。

    第 3 代就栽在这里：诊断正确识别了「预算饿死」（放大 370 倍后 10/10 零链案
    都能出链），并提议按「剩余额度 / 尚未尝试的模板数」给单次 Ground 设上限。
    结果是**原来的 10 个零链案一个都没救回来，反而弄坏了 5 个原本正常的案**
    （零链案 10 → 15，两代的 spent_graph_op 合计逐位相同 = 10609）。

    原因：搜索预算是 300 × (1 − 0.1) = 270，分给 16 个模板每个约 17；
    而放大实验测出**单个**有效模板需要 2277–5471 graph_op。
    总额比任何一次有效 Ground 所需的量小一个数量级，
    因此**任何**分配策略都救不回这些案——不是策略选得不好，是总额不够。
    而预算额度属 Instance 声明（Improver 与 Solver 都不可写），
    所以这是一个需要人来定的决定，不是演化能解决的。

    这条探针的作用就是在花费一代之前把「重分配无用」说出来。
    """
    probes = []
    if not scaled_results_path or not os.path.exists(scaled_results_path):
        return probes
    if not search_budget_graph_op or search_budget_graph_op <= 0:
        probes.append(Probe(
            "budget_sufficient_for_productive_ground",
            "搜索预算够完成一次有效的 Ground",
            {"note": "未提供 --search-budget-graph-op，无法判定"},
            holds=None, source="需要搜索预算额度"))
        return probes
    with open(scaled_results_path, encoding="utf-8") as f:
        rows = [r for r in csv.DictReader(
            (line for line in f if not line.startswith("#")), delimiter="\t")
            if r.get("status") == "ok"]
    needed = [float(r.get("spent_graph_op") or 0.0) for r in rows]
    if not needed:
        return probes
    lo, hi = min(needed), max(needed)
    # ⚠ 这里用的是「一次完整跑（全部模板都 Ground）的案级总消耗」，
    # 它是**单个有效 Ground 所需量的上界，不是下界**：
    # 总量里包含了所有不产出的模板的开销。拿它当「最小需求」会把缺口
    # 算大——2026-12-23 第一版就是这么错的，报出缺口 8.43 倍，
    # 而按模板递增扫描实测最便宜的**单个**有效模板只需约 953 graph_op/案，
    # 对 270 的搜索预算缺口是 3.5 倍。结论（重分配无用）碰巧仍成立，
    # 因为 953 > 270；但若真实需求低于预算，这条探针会给出**相反的错误结论**，
    # 而它带着「已核对」的可信度。
    # 因此单模板扫描的结果（若提供）优先，案级总量只作上界报出。
    per_template = _cheapest_productive_template(scaled_results_path)
    need_for_verdict = per_template["graph_op_per_case"] if per_template else lo
    ok = search_budget_graph_op >= need_for_verdict
    probes.append(Probe(
        "budget_sufficient_for_productive_ground",
        "搜索预算 ≥ **单个**最便宜的有效模板所需的 graph_op",
        {"search_budget_graph_op": search_budget_graph_op,
         "needed_per_template": (round(per_template["graph_op_per_case"], 1)
                                 if per_template else None),
         "needed_full_run_min": round(lo, 1),
         "needed_full_run_max": round(hi, 1),
         "verdict_basis": ("单模板递增扫描" if per_template else
                           "案级总量（**上界**，会高估缺口）"),
         "shortfall_factor": round(need_for_verdict / search_budget_graph_op, 2)
         if search_budget_graph_op else None,
         "template_sweep": per_template},
        holds=ok,
        if_true="预算够跑完至少一次有效 Ground，因此**重新分配**预算"
                "（分阶段配额、单次 Ground 上限、模板间切分）是可行的改法类别。",
        if_false="**预算总额不足以完成一次有效 Ground**"
                 f"（判定依据：{('单个最便宜的有效模板需 ' + format(per_template['graph_op_per_case'], '.0f')) if per_template else ('案级总量下界 ' + format(lo, '.0f') + '（这是上界口径，会高估缺口）')}，"
                 f"实际只有 {search_budget_graph_op:.0f}，"
                 f"差 {need_for_verdict / search_budget_graph_op:.1f} 倍）。"
                 "因此**任何**分配策略都救不回这些案——第 3 代实测："
                 "按「剩余额度 / 尚未尝试模板数」设单次上限后，"
                 "原 10 个零链案一个都没救回，反而弄坏 5 个原本正常的案"
                 "（零链 10 → 15，两代 spent_graph_op 合计逐位相同）。"
                 "**不要再提重分配类的改动。** 预算额度属 Instance 声明"
                 "（Improver 与 Solver 都不可写），提额度是人的决定；"
                 "在额度不变的前提下，可改的方向是那些**不需要**跑完"
                 "整次 Ground 的策略，或转向别的短板。",
        source=f"{scaled_results_path} 的 spent_graph_op + 搜索预算额度"))
    return probes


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
    # 零链耗尽案到底把预算烧在**哪个分量**——这决定该修哪里，而只看
    # budget_exhausted 这一个布尔分不出来（2026-12-24 第 9 代诊断实测：
    # 它知道 19 案耗尽预算，却把成因归到「首跳 Certify 循环」，提议给首跳
    # application 加上限——而成本模型直接证伪：Ground 扣 kGraphOp，Certify
    # 只扣 kPredicateEval + kCertificate、**从不扣 kGraphOp**，所以 graph_op
    # 被烧光只可能是 Ground 枚举，给 Certify 加上限是 no-op）。
    zex = [r for r in zero if r.get("budget_exhausted") == "1"]

    def _zmean(k):
        return round(st.mean([_fnum(r, k) for r in zex]), 3) if zex else 0.0

    z_gop = _zmean("spent_graph_op")
    z_pred = _zmean("spent_predicate_eval")
    z_cert = _zmean("spent_certificate")
    if not zex:
        sink = "n/a（无零链耗尽案）"
    elif z_gop >= max(z_pred, z_cert):
        sink = "graph_op（= Ground 枚举；Certify 不扣此分量）"
    else:
        sink = "predicate_eval/certificate（= Certify/Check）"
    probes.append(Probe(
        "zero_chain_cases_exhaust_budget",
        "零链案的预算是耗尽的（钱花完了但没产出）",
        {"zero_chain_cases": len(zero),
         "of_which_exhausted": zero_exhausted,
         "exhausted_mean_spent_graph_op": z_gop,
         "exhausted_mean_spent_predicate_eval": z_pred,
         "exhausted_mean_spent_certificate": z_cert,
         "budget_sink_component": sink},
        holds=(len(zero) == 0 or zero_exhausted == len(zero)),
        if_true="零链案的成因是**预算被烧光**，不是「没有可用模板」。但**先看 "
                "value.budget_sink_component 定位烧在哪个分量**：Ground 扣 "
                "kGraphOp（rooted 枚举，全系统最贵），Certify 只扣 kPredicateEval "
                "+ kCertificate、**从不扣 kGraphOp**（kernel_runtime.cc）。所以若 "
                "graph_op 是耗尽分量而 predicate_eval/certificate 很小，沉淀必在 "
                "**Ground 枚举**——「首跳 Certify 循环烧光 graph_op」在成本模型上"
                "不可能，给首跳 application 加 Certify 上限是 no-op。若 solver 有"
                "多跳延伸（free 变量的再 Ground 会枚举该顶点**全部出边**，高度数"
                "顶点上一次就能烧光预算），延伸 Ground 才是沉淀处：要给它加成本"
                "上界（候选数上限 / 按度截断 / 为 Assemble 预留预算），并确认 "
                "Assemble 不被延伸失败拖垮（首跳链应先保住），而不是动首跳循环。",
        if_false="有零链案并未耗尽预算，说明它们在预算之内就什么都没找到，"
                "成因与预算无关。",
        source="评测结果的 chains / budget_exhausted / spent_* 列 + Kernel 成本模型"))

    # --- graph_op 沉淀是「单次枚举爆炸」还是「多次廉价枚举累积」 -----------
    #
    # 这条探针补的是 2026-12-24 第 9 代诊断暴露的盲区。zero_chain_cases_
    # exhaust_budget 能定位沉淀**分量**是 graph_op（Ground），但分不出是
    # 「一次 Ground 枚举爆炸」还是「模板循环把每个模板廉价 Ground 一遍累积」——
    # 两者 spent_graph_op 总量可以完全相同，而修法相反：前者要给那次昂贵的
    # Ground 加成本上界，后者要减调用次数/重分预算。第 9 代诊断正是把它误判成
    # 后者（「16 个模板的 Ground 枚举」），提议给首跳加配额、还声明「不动多跳
    # 扩展」——而真正爆炸的是多跳延伸的 Ground（释放 var_dst 后枚举该顶点全部
    # 出边）。光看结果总量分不出来，需要 Kernel 提供**单次 Ground 的最大扣费**。
    #
    # 数据来自 RunResult.max_single_ground_graph_op（单次 Ground 的 expansions
    # 最大值）与 ground_calls（调用次数），由 driver 导出成列。在**预算耗尽案**
    # 上算集中度 = 单次最大 / 该案 graph_op 总量：接近 1 = 一次枚举烧光了预算。
    exh = [r for r in ok if r.get("budget_exhausted") == "1"]
    has_col = bool(exh) and ("max_single_ground_graph_op" in exh[0])
    if not has_col:
        # 旧结果文件没有这两列（成本归因是 2026-12-24 才加的）。判 None 而不是
        # False：「测不出来」与「测出来是分散的」必须可区分，否则会把这个盲区
        # 静默读成「沉淀是分散的」、又把诊断引向「减模板数」的错误方向。
        probes.append(Probe(
            "ground_op_sink_is_single_enumeration",
            "预算耗尽案的 graph_op 沉淀集中在**单次** Ground 枚举（一次爆炸）",
            {"note": "结果文件缺 max_single_ground_graph_op / ground_calls 列，"
                     "无从判定（需用含成本归因列的 driver 重跑）"},
            holds=None,
            source="评测结果的 max_single_ground_graph_op / ground_calls 列"))
    else:
        # 口径要点：max_single_ground_graph_op 是单次 Ground 的**原始枚举规模**
        # （expansions，账本按剩余额度封顶前的值），spent_graph_op 是**被封顶后**
        # 的实际扣费总量。耗尽案的 spent_graph_op ≈ 预算上限。所以「单次原始枚举
        # > 全案封顶扣费」意味着**一次 Ground 枚举独自就能烧光整个预算**——这正是
        # 单次爆炸的判据，且两个量口径不同（原始 vs 封顶）要讲清，否则比值 >1 会被
        # 误读成自相矛盾。
        budget_proxy = (round(st.mean([_fnum(r, "spent_graph_op")
                                       for r in exh]), 1) if exh else 0.0)
        mean_max = (round(st.mean([_fnum(r, "max_single_ground_graph_op")
                                   for r in exh]), 1) if exh else 0.0)
        mean_calls = (round(st.mean([_fnum(r, "ground_calls")
                                     for r in exh]), 2) if exh else 0.0)
        over = (round(mean_max / budget_proxy, 2)
                if budget_proxy > 0 else 0.0)
        probes.append(Probe(
            "ground_op_sink_is_single_enumeration",
            "预算耗尽案里**单次** Ground 的原始枚举规模已超过整案 graph_op 预算"
            "（一次枚举独自烧光预算 = 单次爆炸，非多次廉价累积）",
            {"exhausted_cases": len(exh),
             "mean_single_ground_enumeration_raw": mean_max,
             "mean_spent_graph_op_capped": budget_proxy,
             "single_ground_over_budget_x": over,
             "mean_ground_calls": mean_calls,
             "note": "single_ground_enumeration 是原始 expansions（封顶前），"
                     "spent_graph_op 是封顶后扣费；前者 > 后者即一次枚举 exceeds 预算"},
            holds=(budget_proxy > 0 and mean_max > budget_proxy),
            if_true=f"预算耗尽案里，单次 Ground 的**原始枚举规模**（{mean_max}）"
                    f"已超过整案 graph_op 封顶扣费（{budget_proxy}）的 {over}×——"
                    f"**一次 Ground 枚举独自就能烧光整个预算**（而这些案 Ground 只调了 "
                    f"{mean_calls} 次）。这是单次枚举爆炸，不是多次廉价累积。结合 src "
                    f"定位是哪次 Ground：若 solver 有多跳延伸（释放 head 的 dst 变量后"
                    f"再 Ground 会枚举该顶点**全部出边**，这里一次就枚举了 ~{mean_max} "
                    f"条），爆炸的就是**延伸 Ground**。**修法：用有界 Ground**——Kernel "
                    f"现提供 `Ground(motif, max_expansions)`，传 `max_expansions = "
                    f"ledger().remaining(kGraphOp)`（或更小、为 Assemble 预留余量）即可把"
                    f"这次枚举的 graph_op 扣费界定到 ≤ 剩余预算，撞上限时 "
                    f"matching_exhaustive=false 须当部分结果处理。**不是**减少模板数或给"
                    f"首跳 Certify 加上限（首跳 Ground 廉价、不是沉淀处；且 graph_op 在 "
                    f"Ground 内部就扣完，Ground 返回后再封顶收集是 no-op）。还要确认延伸"
                    f"失败不拖垮首跳：Assemble 在延伸循环之后、延伸耗尽预算会让 Assemble "
                    f"被 BudgetExhausted 挡住、首跳已认证的链一起丢（应先保住单跳链再延伸，"
                    f"或为 Assemble 预留预算）。",
            if_false="graph_op 沉淀**分散在多次廉价 Ground**（单次原始枚举 ≪ 预算、"
                     "ground_calls 大），是模板循环逐次累积；该修的是调用次数 / 预算"
                     "分配，不是某一次 Ground。",
            source="评测结果的 max_single_ground_graph_op / ground_calls / "
                   "spent_graph_op 列"))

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

    # --- 「目标已达成后是否仍在花钱」-------------------------------------
    #
    # 这条探针补的是 2026-12-23 发现的诊断盲区。当时实测：旋钮 beam_cap=1
    # （拿到一条认证链就停止探索）与谱系第 4 代（继续 Ground 全部 16 个模板）
    # 的 path_f1 与 entity_coverage **逐位相同**、链数与证书数也逐位相同
    # （56/56），而 spent_graph_op 是 7246 vs 34633（4.8×）、
    # 墙钟 45 vs 305 ms（6.8×）。
    #
    # 20 条既有探针**没有一条**能看出这个差别：它们要么比质量
    # （两者相同），要么比总量（只说「预算咬住了」，不说钱花在拿到结果
    # 之前还是之后）。于是 LLM 臂走了 4 代从未提出「拿到就停」——
    # gen1 改「怎么处理已找到的」、gen4 改「预算不足时跳过模板」，
    # 两代都在优化找到之后的事，没有一代想到找到了就别再找。
    #
    # **占比高本身不等于浪费**：多 anchor、多目标的 Solver 本就该在首个
    # 成功之后继续花钱。因此判浪费要两个条件合起来——
    #   (1) 首证之后仍花掉大部分搜索预算，且
    #   (2) 每案只保留约一条链（说明后续花费没有换来更多产出）。
    # 只满足 (1) 时可能是正当的多目标搜索，只满足 (2) 时可能是本来就便宜。
    first_cert = [r for r in ok if r.get("has_first_certificate") == "1"]
    fracs = [_fnum(r, "post_first_cert_spend_fraction") for r in first_cert]
    chains_mean = sum(int(_fnum(r, "chains")) for r in ok) / n
    mean_frac = st.mean(fracs) if fracs else 0.0
    gop_after = sum(_fnum(r, "graph_op_after_first_cert") for r in first_cert)
    gop_at = sum(_fnum(r, "graph_op_at_first_cert") for r in first_cert)
    wasteful = (len(fracs) > 0 and mean_frac > POST_FIRST_CERT_WASTE_FRAC
                and chains_mean <= POST_FIRST_CERT_WASTE_CHAINS)
    probes.append(Probe(
        "spends_after_goal_achieved",
        "首张证书发出之后仍花掉大部分搜索预算，**且**每案只保留约一条链"
        "（= 在为已完成的目标继续付钱）",
        {"cases_with_first_certificate": len(first_cert),
         "scorable": n,
         "mean_post_first_cert_fraction": round(mean_frac, 4),
         "waste_fraction_threshold": POST_FIRST_CERT_WASTE_FRAC,
         "chains_mean": round(chains_mean, 3),
         "chains_threshold": POST_FIRST_CERT_WASTE_CHAINS,
         "graph_op_at_first_cert_total": round(gop_at, 1),
         "graph_op_after_first_cert_total": round(gop_after, 1),
         "note": "分量口径与 fitness 的 cost 键一致（排除 kWall）"},
        holds=wasteful,
        if_true=(
            f"平均 {100 * mean_frac:.0f}% 的搜索预算花在**首张证书之后**，"
            f"而每案平均只留 {chains_mean:.2f} 条链——后续花费没有换来更多产出。"
            "这是可优化的浪费：拿到该目标的第一条认证链后就停止对它继续 Ground。"
            "注意这与「按 head 去重」不同：去重是**先全部 Ground 完再丢掉**，"
            "钱已经花了；这里要的是**根本不花**。"
            "实测两者的产出可以逐位相同而 spent_graph_op 差 4.8 倍。"),
        if_false=(
            "不属于这种浪费：要么首证之后的花费占比不高（Solver 本来就早停），"
            "要么每案保留多条链（后续花费换来了更多产出，属正当的多目标搜索）。"
            "此时不要提议「拿到就停」类改动。"),
        source="评测结果的 has_first_certificate / "
               "post_first_cert_spend_fraction / chains 列"))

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

    # precision 与 recall 互为镜像，两条都要有：短板会随改动翻转
    # （gen0→gen1 从 precision 短板翻成 recall 短板）。只有一条的话，
    # 翻转之后诊断器就看不到新短板在哪——实测第 4 代之前 LLM 连续 3 次
    # 提议被证伪的前提，正是因为清单里只有「precision 是短板」这一条，
    # 而它已经翻成 False，于是没有任何探针指出「现在是 recall 侧」。
    probes.append(Probe(
        "recall_is_the_short_side",
        "path_recall 显著低于 path_precision（f1 的短板在 recall 一侧）",
        {"mean_precision": round(mp, 6), "mean_recall": round(mr, 6),
         "ratio": round(mr / mp, 4) if mp else None},
        holds=(mp > 0 and mr < 0.5 * mp),
        if_true="主键 path_f1 是调和平均、对短板敏感，因此**抬 recall 的边际"
                "收益最大**；继续压 precision（例如更激进的去重或更窄的 beam）"
                "会压低 f1。",
        if_false="recall 不是短板。注意本条为 False 不代表 recall 已经够高，"
                 "只代表它不比 precision 差一半以上；"
                 "两侧都低时应看 template_depth_can_cover_golden_path。",
        source="评测结果的 path_precision / path_recall 列"))

    # --- 2. 单 motif 链在结构上能否覆盖整条 golden 路径 -------------------
    #
    # 这是「recall 上不去」的**结构性**解释，与预算无关、与策略无关。
    # 一条单 motif 链派生的三元组 = head + 全部正前件，
    # 而 golden 路径有 h 个三元组。若 1 + 前件数 < h，则无论怎么调策略，
    # 该案 recall 的上限就是 (1 + 前件数) / h。
    probes.append(Probe(
        "template_depth_can_cover_golden_path",
        "单个 motif 派生的三元组数足以覆盖 golden 路径的全部跳",
        {"note": "需要 golden 跳数分布与模板前件深度，见 dataset 侧同名探针"},
        holds=None,
        source="运行期结果里没有 golden 跳数，本条由 dataset 侧计算"))

    # --- 3. 多跳链组装是否「触发了但没把 recall 推过单跳天花板」 -------------
    #
    # 这是 gen6 暴露的诊断盲区。template_depth_can_cover_golden_path 是**静态**
    # 事实（单 motif 派生 2 个三元组 < 3 跳 golden），它的 if_false 永远说
    # 「唯一出路是多跳」。但 gen6 **已经实现了多跳**（贪心：把上一跳 head.dst
    # 绑成下一跳 head.src、取再 Ground 的第一个候选、只要预算够就伸到 3 跳），
    # recall 却纹丝不动（0.451）、precision 腰斩（0.50→0.41）。诊断器看到
    # 「探针说要多跳 + src 里已有多跳 + recall 还是平」就死循环，连续 3 次把
    # template_depth 当前提声明又被证伪。
    #
    # 缺的正是这条**运行期**探针：多跳到底触发了没有、触发了 recall 有没有
    # 超过单跳天花板。可观测信号是 spent_certificate——单跳链每案只认证 1 张
    # 证书（spent_certificate=1），多跳链每跳认证一张（>1）。实测 gen5 全 1.0、
    # gen6 是 {1.0:32, 5.0:19}，spent_certificate>1 的 19 案与 claim 文本含
    # 「3 hop」的 19 案逐位一致，所以它是「多跳已触发」的可靠代理，无需改驱动
    # 导出链长。
    #
    # 判据用 recall 与**单跳结构天花板**的关系：天花板（recall_structural_ceiling）
    # 是单 motif 深度下 recall 的加权上限，多跳若**有效**应把 recall 推到它
    # **之上**（趋向 1.0）。所以「多跳触发了 但 recall 仍 ≤ 天花板」= 多跳白做了。
    # holds 在 all_probes 里用 dataset 侧算出的天花板定稿（运行期结果里没有
    # golden 跳数，算不出天花板），此处先记多跳案数与 mean_recall。
    multi_hop_cases = sum(1 for r in ok if _fnum(r, "spent_certificate") > 1.0)
    mean_recall = (sum(_fnum(r, "path_recall") for r in ok) / n) if n else 0.0
    max_cert = max((_fnum(r, "spent_certificate") for r in ok), default=0.0)
    probes.append(Probe(
        "multi_hop_fired_but_recall_at_ceiling",
        "多跳链组装已触发（有案认证了多张证书）但 mean recall 仍未超过单跳结构天花板",
        {"multi_hop_cases": multi_hop_cases, "single_hop_cases": n - multi_hop_cases,
         "scorable": n, "max_spent_certificate": round(max_cert, 4),
         "mean_recall": round(mean_recall, 6),
         "note": "holds 由 all_probes 用 recall_structural_ceiling 定稿"},
        holds=None,
        source="评测结果的 spent_certificate / path_recall 列 + dataset 侧天花板"))

    return probes


def all_probes(cases_path, guidance_path, results_path=None,
               budget_scaled_path=None, search_budget_graph_op=None):
    """数据集探针 + API 能力探针 + 运行期探针，按 id 去重。

    顺序有意义：后面的覆盖前面的同名 id（运行期的值比数据集侧的占位更权威）。
    """
    out = {}
    for p in dataset_probes(cases_path, guidance_path):
        out[p.id] = p
    for p in api_capability_probes():
        out[p.id] = p
    zero_cases = None
    if results_path and os.path.exists(results_path):
        for p in runtime_probes(results_path):
            out[p.id] = p   # 运行期的值更权威
        zero_cases = out.get("has_zero_chain_cases")
        zero_cases = (zero_cases.value.get("zero_chain_cases")
                      if zero_cases else None)
    for p in budget_scaling_probes(budget_scaled_path, zero_cases):
        out[p.id] = p
    # template_depth_can_cover_golden_path 在 dataset 侧算出真值、
    # 在 runtime 侧是 holds=None 的占位（运行期结果里没有 golden 跳数）。
    # 用真值覆盖占位，否则诊断器看到的是「无从判定」。
    if "template_depth_can_cover_golden_path" in out:
        ds = {p.id: p for p in dataset_probes(cases_path, guidance_path)}
        real = ds.get("template_depth_can_cover_golden_path")
        if real is not None and real.holds is not None:
            out["template_depth_can_cover_golden_path"] = real
    # multi_hop_fired_but_recall_at_ceiling 的 holds 同样要等天花板才能定：
    # 多跳触发了（multi_hop_cases>0）但 mean_recall 仍 ≤ 单跳结构天花板，
    # 说明多跳白做了（贪心延伸没盖住 golden）。天花板从上面刚定稿的
    # template_depth 探针里取（它的 value.recall_structural_ceiling）。
    mh = out.get("multi_hop_fired_but_recall_at_ceiling")
    td = out.get("template_depth_can_cover_golden_path")
    if mh is not None and mh.holds is None:
        ceiling = (td.value.get("recall_structural_ceiling")
                   if td is not None and isinstance(td.value, dict) else None)
        v = mh.value if isinstance(mh.value, dict) else {}
        fired = v.get("multi_hop_cases", 0) > 0
        rec = v.get("mean_recall")
        if ceiling is None or rec is None:
            # 天花板算不出（无 golden 跳数分布）→ 无从判定，保持 holds=None，
            # 不能默认成 False（那会让「多跳白做」被读成「多跳没问题」）。
            mh.if_true = ""
            mh.if_false = ("天花板无从计算（缺 golden 跳数分布），本条不可判定。")
        else:
            mh.value = dict(v, recall_structural_ceiling=ceiling,
                            recall_gap_to_ceiling=round(ceiling - rec, 6))
            mh.holds = bool(fired and rec <= ceiling + 1e-9)
            mh.if_true = (
                f"多跳链组装**已实现并触发**（{v.get('multi_hop_cases')} 案 "
                f"spent_certificate>1，即每案认证了多张证书=多跳），但 mean recall "
                f"仍 = {rec:.4f} ≤ 单跳结构天花板 {ceiling:.4f}——多跳**没把 recall "
                f"推过单 motif 就能达到的上限**，等于白做。病根不是『缺多跳』"
                f"（已经有了），而是**延伸策略无效**：贪心取再 Ground 的第一个候选 + "
                f"只要预算够就伸到上限，导致 (a) 对 2 跳 golden 案过度延伸（多出的"
                f"三元组非 golden → precision 掉）、(b) 中间实体选错（盖的不是 golden "
                f"路径 → recall 不动）。修法是**对中间实体做 beam 搜索**（而非贪心首"
                f"扩展）+ 一个**不偷看 golden 的停止判据**（按已覆盖槽数/剩余预算/"
                f"新证书是否引入 golden 外实体决定停在哪跳），**不是再加多跳**。")
            mh.if_false = (
                "holds=False 有**两种成因，必须结合 spent_certificate 与源码区分**："
                "(1) 多跳没触发、且 src 里**没有**延伸逻辑（spent_certificate 全 =1、"
                "源码无 hop 循环 / BindChainExtension）——还没实现多跳，要不要加看 "
                "template_depth_can_cover_golden_path；"
                "(2) 多跳没触发、但 src 里**已有**延伸逻辑（hop 循环 / beam 候选 / "
                "BindChainExtension）——延伸在认证任何一跳之前就被**挡住**了。"
                "对 (2)，去**读 src 的延伸段绑定与过滤**：典型根因是 head 的某个变量"
                "从首跳绑定起就被钉死、延伸时没释放（例如 BindHeadFromFacts 绑了 head "
                "的 dst，而 BindChainExtension 只重绑 src 没解锁 dst），于是再 Ground "
                "只返回与首跳同 dst 的候选，被去重/回退过滤全部刷掉 → 候选空 → 零延伸"
                "（外在表现正是 spent_certificate 全 =1、而 graph_op 比纯单跳略高，"
                "因为白做了延伸 Ground）。此时**不要**把本探针或 template_depth 当 "
                "depends_on 前提（两者都 False、声明必被证伪）；应声明那些**为真**的"
                "静态前提（如 template_var_types_unconstrained：类型检查没刷掉候选，"
                "故候选空是绑定/过滤所致而非真无候选），并把改动指向「释放被钉死的"
                "延伸变量，让再 Ground 能找到新的中间实体」。")
    for p in budget_sufficiency_probes(budget_scaled_path,
                                       search_budget_graph_op):
        out[p.id] = p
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
    ap.add_argument("--budget-scaled-results", default="",
                    help="零链案在放大预算下重跑的结果 TSV")
    ap.add_argument("--search-budget-graph-op", type=float, default=0.0,
                    help="kGraphOp 的**搜索**预算额度（= limit × (1 − B_s 比例)）。"
                         "给了才能判定「重分配预算」这类改法可不可行")
    ap.add_argument("--json", default="", help="把探针结果写到此路径")
    args = ap.parse_args()
    ps = all_probes(args.cases, args.guidance, args.results or None,
                    args.budget_scaled_results or None,
                    args.search_budget_graph_op or None)
    print(format_for_prompt(ps))
    n_true = sum(1 for p in ps if p.holds is True)
    n_false = sum(1 for p in ps if p.holds is False)
    n_info = sum(1 for p in ps if p.holds is None)
    print(f"\n共 {len(ps)} 条：成立 {n_true}、不成立 {n_false}、事实 {n_info}",
          file=sys.stderr)
    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump([p.to_dict() for p in ps], f, ensure_ascii=False, indent=1)
