#!/usr/bin/env python3
"""loader 纯函数与数据集事实的测试。

退出码约定（与 pin 脚本的 run_unit_test 对齐）：
    0 = 全部通过
    2 = 跳过（数据集不可用），pin 会显示 SKIP 而不是 GREEN
    1 = 有断言失败

跳过必须与通过在输出上可区分。一个静默跳过的检查和一个通过的检查
在日志里长得一样，那等于没有检查。

用法：
    python3 data/loaders/test_loaders.py [final_master_dataset.json 路径]
"""

import collections
import json
import os
import sys

# 按包导入而不是把本目录加进 sys.path：loader 模块内部用相对导入
# （from .base import ...），当顶层模块导入会报
# "attempted relative import with no known parent package"。
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from loaders.case_ir import (  # noqa: E402
    CASE_IR_VERSION,
    escape_field,
    unescape_field,
    write_case_ir_tsv,
)
from loaders.base import (  # noqa: E402
    REGISTRY,
    CaseInstance,
    LoaderRegistry,
    Stratum,
)
from loaders.finreflectkg import (  # noqa: E402
    FinReflectKgLoader,
    normalize_entity_name,
    ordered_entity_slots,
    parse_pattern,
)

DEFAULT_QA = (
    "/home/zhuxk/project/graph/GraphRAG/data/"
    "FinReflectKG-MultiHopQA/final_master_dataset.json"
)

g_failures = 0
g_checks = 0


def expect(ok: bool, what: str) -> None:
    # 两个计数器都要声明 global。只声明 g_checks 时，第一次模块级 FAIL
    # 会抛 UnboundLocalError 而不是记下失败——而这个 bug 在「从没失败过」
    # 的运行里完全隐形，正是测试脚手架最危险的那类缺陷。
    global g_checks, g_failures
    g_checks += 1
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    if not ok:
        g_failures += 1


# --- 纯函数：不依赖数据集 -------------------------------------------------

expect(
    parse_pattern("PERSON -> Has_Stake_In -> ORG -> Discloses -> FIN_METRIC")
    == (["PERSON", "ORG", "FIN_METRIC"], ["Has_Stake_In", "Discloses"]),
    "parse_pattern 2-hop → 3 类型 2 关系",
)
expect(
    parse_pattern("A -> R1 -> B -> R2 -> C -> R3 -> D")
    == (["A", "B", "C", "D"], ["R1", "R2", "R3"]),
    "parse_pattern 3-hop → 4 类型 3 关系",
)
expect(
    ordered_entity_slots({"start": "S", "intermediate": "I", "end": "E"})
    == [("start", "S"), ("intermediate", "I"), ("end", "E")],
    "ordered_entity_slots 2-hop 命名（intermediate）",
)
expect(
    ordered_entity_slots({"start": "S", "node_3": "N3", "node_2": "N2", "end": "E"})
    == [("start", "S"), ("node_2", "N2"), ("node_3", "N3"), ("end", "E")],
    "ordered_entity_slots 3-hop 命名（node_2/node_3）且按键名排序",
)
expect(ordered_entity_slots({}) == [], "ordered_entity_slots 空输入返回空")
expect(
    ordered_entity_slots({"start": "S", "end": None})[0] == ("start", "S"),
    "ordered_entity_slots 跳过值为空的槽",
)

# --- 实体名归一化 ---------------------------------------------------------
#
# 这是 golden 解析的承重件：仅小写只能对上 34.6% 的 end 槽，
# 加上这四步归一后是 67.7%，可解析案数从 77 升到 243。
# 两侧都归一化，所以断言写成「归一化后相等」而不是「等于某个字面量」。

_NAME_PAIRS = [
    ("Charles H. Robbins", "charles h. robbins"),   # 大小写 + 标点
    ("APJC Revenue", "apjc revenue"),               # 纯大小写
    ("CSCO", "csco"),                               # ticker 即 ORG 实体名
    ("Acquisition Charges", "acquisition charge"),  # 复数 → 单数
    ("Actuarial Gains", "actuarial gain"),
    ("S&P", "s & p"),                               # & 被 tokenize 成独立 token
    ("Pre-Tax Loss", "pre tax loss"),               # 连字符
    # 图里标点被 tokenize 成独立 token 且带空格，展示名没有。
    # 这一对是「去标点」那一步唯一的真实锚点：因为两侧都做归一化，
    # 若两侧都保留句点（如 'Charles H. Robbins' 对 'charles h. robbins'）
    # 则去掉去标点步骤后仍然相等，测不出来。负向测试暴露了这个覆盖缺口。
    ("Cisco Systems, Inc.", "cisco system , inc ."),
    ("Standard & Poor's", "standard & poor 's"),
]
for disp, graph in _NAME_PAIRS:
    expect(
        normalize_entity_name(disp) == normalize_entity_name(graph),
        f"归一化后 {disp!r} 与 {graph!r} 相等",
    )

# 语义相反的实体必须归一化后**不**相等。
# 这条是防子串匹配那类错误的回归测试：'non-accrued balance' 包含
# 'accrued balance'，若用子串匹配就会把 golden 绑到反义实体上且不报错。
expect(
    normalize_entity_name("Accrued Balance")
    != normalize_entity_name("non-accrued balance"),
    "语义相反的实体归一化后不相等（防子串匹配那类静默错绑）",
)
expect(
    normalize_entity_name("Estimated Fair Value")
    != normalize_entity_name("non-estimated fair value"),
    "同上：Estimated Fair Value 与 non-estimated fair value 不相等",
)
expect(normalize_entity_name("") == "", "空名归一化为空串")
expect(normalize_entity_name(None) == "", "None 归一化为空串而不是抛异常")

# --- case IR 转义往返 -----------------------------------------------------
#
# 转义必须可逆，否则问题文本或答案文本里的一个制表符会把整行的列数搞错，
# 而读取器只会看到「列数不对」，看不出是哪来的。
_ROUNDTRIP = [
    "",
    "plain text",
    "with\ttab",
    "with\nnewline",
    "with\\backslash",
    "\\\t\\n 三个转义连在一起",
    "trailing\\",
    "\t\n\r\\ 全都在开头",
    "a\\tb 反斜杠后跟 t，不是制表符",
]
for text in _ROUNDTRIP:
    expect(unescape_field(escape_field(text)) == text,
           f"转义往返一致: {text!r}")
expect("\t" not in escape_field("a\tb"),
       "制表符被转义后原字段里不再有裸制表符")
expect(escape_field("a\\b") == "a\\\\b", "反斜杠先于其他转义处理")
expect(CASE_IR_VERSION == 1, "case IR 版本为 1")

# --- 注册表 ---------------------------------------------------------------

reg = LoaderRegistry()
reg.register(FinReflectKgLoader())
expect(reg.find("finreflectkg-multihop") is not None, "注册表能查到已注册格式")
expect(reg.find("不存在的格式") is None, "注册表对未知格式返回 None 而非猜测")
try:
    reg.register(FinReflectKgLoader())
    expect(False, "重复注册应当抛错")
except ValueError:
    expect(True, "重复注册抛 ValueError（静默覆盖会让格式名指向错误实现）")

# --- IR 序列化 ------------------------------------------------------------

inst = CaseInstance(case_id="t1")
inst.strata = [Stratum("pattern", "A -> R -> B")]
inst.masked_facts = ["e(1,2,3)"]
js = inst.to_json()
expect(js["ir_version"] == 1, "IR 带版本号")
expect(js["masked_facts"] == ["e(1,2,3)"],
       "字段名是 masked_facts 而非 masked_evidence（后者会被读成 E_O 本身）")
expect(js["golden_path"] is None, "未设 golden_path 时序列化为 null")
expect(js["excluded_reason"] == "", "默认未被排除")

# --- 数据集事实：实体槽变长 ----------------------------------------------
#
# 这一组是「槽数是变长的」那条教训的可执行固化。
# 曾按固定三槽 {start, intermediate, end} 建模，导致 265 个 3-hop 案的
# node_2/node_3 全部丢失，且用错误模型测出的长度相关性偏低
# （+0.592，修正后 +0.656），即低估了问题严重性。

qa_path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_QA
if not os.path.exists(qa_path):
    print(f"\n  SKIP  数据集不可用：{qa_path}")
    print(f"\n已通过 {g_checks - 0} 项纯函数与 IR 检查，"
          f"数据集相关检查未执行（退出码 2）")
    sys.exit(2 if g_failures == 0 else 1)

with open(qa_path, encoding="utf-8") as f:
    questions = json.load(f)["questions"]

expect(len(questions) == 555, "数据集为 555 案")

slot_hist = collections.Counter()
naming_hist = collections.Counter()
for q in questions:
    slots = ordered_entity_slots(q.get("entities") or {})
    slot_hist[len(slots)] += 1
    mid = [k for k, _ in slots if k not in ("start", "end")]
    naming_hist[tuple(mid)] += 1

expect(
    dict(slot_hist) == {3: 290, 4: 265},
    f"槽数分布为 {{3: 290, 4: 265}}（实际 {dict(sorted(slot_hist.items()))}）",
)
expect(
    naming_hist[("intermediate",)] == 290,
    "2-hop 案用 intermediate 命名，共 290",
)
expect(
    naming_hist[("node_2", "node_3")] == 265,
    "3-hop 案用 node_2/node_3 命名，共 265",
)

# pattern 与槽数必须一致：类型数 == 槽数
types_hist = collections.Counter()
mismatch = 0
for q in questions:
    types, rels = parse_pattern(q.get("pattern", ""))
    slots = ordered_entity_slots(q.get("entities") or {})
    types_hist[len(types)] += 1
    if len(types) != len(slots):
        mismatch += 1
expect(mismatch == 0, f"每案 pattern 的类型数与槽数一致（不一致 {mismatch} 案）")
expect(dict(types_hist) == {3: 290, 4: 265},
       f"pattern 类型数分布与槽数分布一致（实际 {dict(sorted(types_hist.items()))}）")

# 末端关系高度集中：这是「多样性在路径形状而非目标」的依据
final_rels = collections.Counter(
    parse_pattern(q.get("pattern", ""))[1][-1].lower() for q in questions
)
expect(final_rels["discloses"] >= 540,
       f"末端关系以 discloses 为主（实际 {final_rels.most_common(3)}）")

# ---------------------------------------------------------------------------
# 合成 gMark 生成器（data/loaders/synthetic_gmark.py）
#
# 这里钉住三个**已实测踩过**的坑，它们共同的特征是「不报错、只是分数为 0」：
#   1. plant 的标签链类型不自洽 → TypeOk 永远判不过 → 规则认证不出来
#   2. guidance 的 VERSION 行用空格而非 TAB → C++ 侧报「VERSION 必须是第一条
#      数据行」，错误信息指向行号而不指向分隔符
#   3. TEMPLATE 的 root_var 填 0 而非 head 的 src 下标 → 根绑错变量 →
#      Ground 枚举不到任何与观测一致的 grounding → 每案 chains=0、分数全 0，
#      看起来像「基准无解」
# 三者都不会让生成器抛错，只会让基准静默失效，所以必须有断言盯着。
# ---------------------------------------------------------------------------
import shutil  # noqa: E402
import tempfile  # noqa: E402

from loaders.synthetic_gmark import (  # noqa: E402
    SyntheticConfig,
    SyntheticGMarkLoader,
)

_cfg_dir = os.path.join(os.path.dirname(os.path.dirname(
    os.path.dirname(os.path.abspath(__file__)))), "data", "synthetic")
_syn = SyntheticGMarkLoader()
_out1 = tempfile.mkdtemp(prefix="synth_t1_")
_syn_meta = _syn.build_graph(_cfg_dir, os.path.join(_out1, "graph"))
_syn_guid = os.path.join(_out1, "guidance.tsv")
_syn.write_guidance(_syn_guid)

expect(_syn_meta["num_rules_planted"] == _syn_meta["num_rules_requested"],
       f"配置的 n_rules 全部 plant 成功（请求 {_syn_meta['num_rules_requested']}"
       f"、实际 {_syn_meta['num_rules_planted']}、跳过 "
       f"{_syn_meta['num_rules_skipped']}）——否则难度旋钮静默没拧到位")
expect(_syn_meta["controls_visible_total"] > 0,
       f"CTRL_VIS 非空（{_syn_meta['controls_visible_total']} 条）——本批的验收点："
       "FinReflectKG 恒为 0，d_ctrl 因此恒 unknown")

# --- 确定性：同 seed 必须逐字节相同 ------------------------------------
_syn2 = SyntheticGMarkLoader()
_out2 = tempfile.mkdtemp(prefix="synth_t2_")
_syn2.build_graph(_cfg_dir, os.path.join(_out2, "graph"))
_same = True
for _fn in ("symbols.tsv", "entities.tsv", "vertices.bin", "edges.bin",
            "format.txt"):
    with open(os.path.join(_out1, "graph", _fn), "rb") as _fa, \
            open(os.path.join(_out2, "graph", _fn), "rb") as _fb:
        if _fa.read() != _fb.read():
            _same = False
expect(_same, "同 seed 两次生成的图 IR **逐字节相同**（不确定就让所有代际比较失效）")

# --- guidance 缓存的格式与 root_var 约定 -------------------------------
_lines = open(_syn_guid, encoding="utf-8").read().splitlines()
_data = [l for l in _lines if not l.startswith("#")]
expect(_data[0] == "VERSION\t1",
       "guidance 第一数据行是 TAB 分隔的 VERSION（写成空格会让 C++ 侧报"
       "「VERSION 必须是第一条数据行」，而错误信息不指向分隔符）")
_atom_bad = [l for l in _data if l.startswith("ATOM\t")
             and len(l.split("\t")) != 10]
expect(not _atom_bad,
       f"每条 ATOM 都是 10 列（异常 {len(_atom_bad)} 条）——空列的 TAB 也必须写")

# root_var 必须等于 HEAD 原子的 var_x；VAR 声明的类型必须与 ATOM/HEAD 要求的
# 端点类型一致（不自洽 → TypeOk 判不过 → 规则永远认证不出来，而图上边确实加了、
# golden 确实存在，只有分数莫名其妙地低）
_tmpl_root, _head_src, _var_type, _atom_ends = {}, {}, {}, []
for _l in _data:
    _f = _l.split("\t")
    if _f[0] == "TEMPLATE":
        _tmpl_root[_f[1]] = int(_f[3])
    elif _f[0] == "HEAD":
        _head_src[_f[1]] = (int(_f[3]), int(_f[4]), _f[5])
    elif _f[0] == "VAR":
        _var_type[(_f[1], int(_f[2]))] = _f[4]
    elif _f[0] == "ATOM":
        _atom_ends.append((_f[1], int(_f[4]), int(_f[5]), _f[6]))
expect(_tmpl_root and all(_tmpl_root[t] == _head_src[t][0] for t in _tmpl_root),
       "每个 TEMPLATE 的 root_var == 其 HEAD 的 src 变量下标（填错会让根绑到错误"
       "变量、Ground 枚举不到任何东西、每案 chains=0 而看起来像基准无解）")

_lbl = {e.name: e for e in _syn.cfg.edge_labels}
_type_ok = True
for _tid, _vx, _vy, _name in _atom_ends:
    _sp = _lbl[_name]
    if _var_type.get((_tid, _vx)) != _sp.src_type or \
            _var_type.get((_tid, _vy)) != _sp.dst_type:
        _type_ok = False
for _tid, (_hx, _hy, _hn) in _head_src.items():
    _sp = _lbl[_hn]
    if _var_type.get((_tid, _hx)) != _sp.src_type or \
            _var_type.get((_tid, _hy)) != _sp.dst_type:
        _type_ok = False
expect(_type_ok, "VAR 声明的类型与 ATOM/HEAD 要求的端点类型一致（VAR 类型照实填"
                 "而非留空，于是 TypeOk 这条能力在合成图上可测）")

# --- 案例级不变量 ------------------------------------------------------
_syn_cases = _syn.list_cases(_cfg_dir)
expect(len(_syn_cases) == _syn.cfg.n_cases,
       f"案例数与配置一致（{len(_syn_cases)}）")
_ctrl_bad = 0
_goal_unmasked = 0
_gap_unsolvable = 0
_nonderivable_kept = 0
_kinds = collections.Counter()
for _cid in _syn_cases:
    _inst = _syn.load_case(_cfg_dir, _cid)
    _info = _syn._cases[_cid]
    _kinds[_info["gap"]] += 1
    if set(_inst.controls_visible) & set(_inst.controls_test):
        _ctrl_bad += 1
    if not _inst.excluded_reason:
        # 目标事实必须被掩掉，否则就是「用结论解释结论」
        if _info["reference"].head_fact not in _inst.masked_facts:
            _goal_unmasked += 1
        if not _inst.controls_visible:
            _ctrl_bad += 1  # 可评分案必须有可见对照，否则 use_quality 打不开
    if _info["gap"] == "gap":
        _m = set(_inst.masked_facts)
        if not any(set(a.leaf_facts) - _m for a in _info["alternatives"]):
            _gap_unsolvable += 1
    if _info["gap"] == "non_derivable" and not _inst.excluded_reason:
        _nonderivable_kept += 1
expect(_ctrl_bad == 0,
       "两组对照不相交、且可评分案的 controls_visible 非空（否则 ValidateInstance "
       "在 use_quality 为真时直接拒）")
expect(_goal_unmasked == 0, "每个可评分案的目标事实都被掩掉（不能拿结论当前提）")
expect(_gap_unsolvable == 0,
       "每个 gap 案都还剩至少一条叶事实未被掩掉的替代链（否则是不可解而非有 gap）")
expect(_nonderivable_kept == 0,
       "non-derivable 案都带 excluded_reason（当前无「正确弃答」的评分语义，"
       "照生成照落盘但不进可评分集，而不是伪造一个分数）")
expect(_kinds["gap"] > 0 and _kinds["non_derivable"] > 0,
       f"gap 与 non-derivable 两类难度都真的生成了（实际 {dict(_kinds)}）")

# --- 未知配置键必须报错，不能静默用默认值 ------------------------------
_bad_cfg = tempfile.mkdtemp(prefix="synth_bad_")
with open(os.path.join(_bad_cfg, "config.json"), "w", encoding="utf-8") as _f:
    json.dump({"seed": 1, "n_verticez": 100}, _f)  # 故意拼错
try:
    SyntheticConfig.from_json(os.path.join(_bad_cfg, "config.json"))
    expect(False, "拼错的配置键应当报错")
except ValueError as _e:
    expect("n_verticez" in str(_e),
           "拼错的配置键被点名拒绝（静默退回默认值会让「以为改了难度」而实际没改，"
           "两批数据的分数变得不可比却无人察觉）")

for _d in (_out1, _out2, _bad_cfg):
    shutil.rmtree(_d, ignore_errors=True)

print(f"\n{'全部通过' if g_failures == 0 else '存在失败'}"
      f"（{g_checks} 项，失败 {g_failures}）")
sys.exit(0 if g_failures == 0 else 1)
