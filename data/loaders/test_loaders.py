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

from loaders.base import (  # noqa: E402
    REGISTRY,
    CaseInstance,
    LoaderRegistry,
    Stratum,
)
from loaders.finreflectkg import (  # noqa: E402
    FinReflectKgLoader,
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
    global g_checks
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

print(f"\n{'全部通过' if g_failures == 0 else '存在失败'}"
      f"（{g_checks} 项，失败 {g_failures}）")
sys.exit(0 if g_failures == 0 else 1)
