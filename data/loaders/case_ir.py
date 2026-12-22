"""case IR 的 TSV 序列化。

格式是**行式 + 记录类型标签**，不用嵌套结构。

为什么不用 JSON：C++ 侧要读它，而 MatrixGraph 只带了 yaml-cpp、没有
nlohmann/json。为一个扁平的数据结构引入 JSON 库不值得，而手写 JSON 解析很脆。
TSV 逐行读、按首列分派，C++ 侧几十行就够，且格式错误能精确定位到行号。

为什么带记录类型标签而不是宽表：一案的 anchor、golden 实体槽、分层标签
数量都**不固定**（2-hop 三槽、3-hop 四槽）。宽表要么留大量空列，
要么把列表塞进一个单元格里再二次分隔，两种都比多行记录更难读也更易错。

单独成模块而不是放进 finreflectkg.py，因为 SyntheticGMarkLoader 也要产出
同一份 IR。格式必须与数据集无关，否则 C++ 侧就得为每种格式写一个读取器。

── 格式规范 v1 ────────────────────────────────────────────────────────
每行以制表符分隔，第一列是记录类型。以 # 开头的行是注释，空行跳过。

VERSION   version            （必须是第一条数据行）
CASE      case_id  question  golden_answer  excluded_reason
GOAL      case_id  goal_condition_symbol_id
ANCHOR    case_id  vertex_id
OBS_FACT  case_id  fact_string
MASKED    case_id  fact_string
CTRL_VIS  case_id  vertex_id
CTRL_TEST case_id  vertex_id
VALIDATED case_id  fact_string
GP_NODE   case_id  position  vertex_id
GP_REL    case_id  position  symbol_id
GP_ENT    case_id  position  graph_name  display_name  vertex_id  entity_type
GP_PROV   case_id  position  provenance_string
STRATUM   case_id  key  value

约束：
  - CASE 行必须先于该案的其他行出现（读取器据此建档）
  - excluded_reason 非空的案，其 GP_* 行可以缺失
  - position 从 0 开始连续递增
  - 一案只允许一个 GOAL 行

转义：文本字段里的反斜杠、制表符、换行分别写成 \\\\、\\t、\\n。
必须转义，否则问题文本或答案文本里的一个制表符就会把整行的列数搞错，
而读取器只会看到「列数不对」，看不出是哪来的。
"""

from __future__ import annotations

from typing import Iterable, List

from .base import CaseInstance

CASE_IR_VERSION = 1

RECORD_TYPES = (
    "VERSION", "CASE", "GOAL", "ANCHOR", "OBS_FACT", "MASKED",
    "CTRL_VIS", "CTRL_TEST", "VALIDATED",
    "GP_NODE", "GP_REL", "GP_ENT", "GP_PROV", "STRATUM",
)


def escape_field(text: str) -> str:
    """转义一个文本字段。顺序有意义：先转义反斜杠，否则后面产生的
    \\t 里的反斜杠会被再转义一次，变成 \\\\t。"""
    return (
        (text or "")
        .replace("\\", "\\\\")
        .replace("\t", "\\t")
        .replace("\n", "\\n")
        .replace("\r", "\\r")
    )


def unescape_field(text: str) -> str:
    """escape_field 的逆。逐字符扫描而不是链式 replace，
    因为链式 replace 无法区分「原文里的 \\\\t」与「转义产生的 \\t」。"""
    out: List[str] = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == "\\" and i + 1 < n:
            nxt = text[i + 1]
            if nxt == "n":
                out.append("\n"); i += 2; continue
            if nxt == "t":
                out.append("\t"); i += 2; continue
            if nxt == "r":
                out.append("\r"); i += 2; continue
            if nxt == "\\":
                out.append("\\"); i += 2; continue
        out.append(c)
        i += 1
    return "".join(out)


def write_case_ir_tsv(cases: Iterable[CaseInstance], path: str) -> dict:
    """把实例集写成 case IR TSV。返回计数摘要。"""
    counts = {t: 0 for t in RECORD_TYPES}
    n_cases = 0
    n_excluded = 0

    with open(path, "w", encoding="utf-8") as f:
        f.write("# 每行首列是记录类型，制表符分隔，# 开头为注释\n")
        f.write("# 文本字段转义：反斜杠、制表符、换行分别写成双反斜杠、\\t、\\n\n")
        # VERSION 必须是正式记录而不是注释行。写成注释的话 C++ 侧会按
        # 「# 开头跳过」的规则略过它，版本核对就形同虚设——
        # 而这正是版本核对要防的情形（列错位读出一堆看起来合法的垃圾）。
        f.write(f"VERSION\t{CASE_IR_VERSION}\n")
        counts["VERSION"] = 1

        for inst in cases:
            n_cases += 1
            if inst.excluded_reason:
                n_excluded += 1
            row = [
                "CASE", inst.case_id,
                escape_field(inst.question_text),
                escape_field(inst.golden_answer_text),
                escape_field(inst.excluded_reason),
            ]
            f.write("\t".join(row) + "\n")
            counts["CASE"] += 1

            f.write(f"GOAL\t{inst.case_id}\t{inst.goal_condition}\n")
            counts["GOAL"] += 1

            for v in inst.observation_anchors:
                f.write(f"ANCHOR\t{inst.case_id}\t{v}\n")
                counts["ANCHOR"] += 1
            for s in inst.observation_facts:
                f.write(f"OBS_FACT\t{inst.case_id}\t{escape_field(s)}\n")
                counts["OBS_FACT"] += 1
            for s in inst.masked_facts:
                f.write(f"MASKED\t{inst.case_id}\t{escape_field(s)}\n")
                counts["MASKED"] += 1
            for v in inst.controls_visible:
                f.write(f"CTRL_VIS\t{inst.case_id}\t{v}\n")
                counts["CTRL_VIS"] += 1
            for v in inst.controls_test:
                f.write(f"CTRL_TEST\t{inst.case_id}\t{v}\n")
                counts["CTRL_TEST"] += 1
            for s in inst.validated_facts:
                f.write(f"VALIDATED\t{inst.case_id}\t{escape_field(s)}\n")
                counts["VALIDATED"] += 1

            gp = inst.golden_path
            if gp is not None:
                for pos, v in enumerate(gp.nodes):
                    f.write(f"GP_NODE\t{inst.case_id}\t{pos}\t{v}\n")
                    counts["GP_NODE"] += 1
                for pos, r in enumerate(gp.relations):
                    f.write(f"GP_REL\t{inst.case_id}\t{pos}\t{r}\n")
                    counts["GP_REL"] += 1
                for e in gp.entities:
                    f.write("\t".join([
                        "GP_ENT", inst.case_id, str(e.position),
                        escape_field(e.graph_name),
                        escape_field(e.display_name),
                        str(e.vertex), escape_field(e.entity_type),
                    ]) + "\n")
                    counts["GP_ENT"] += 1
                for pos, p in enumerate(gp.provenance):
                    f.write(f"GP_PROV\t{inst.case_id}\t{pos}\t{escape_field(p)}\n")
                    counts["GP_PROV"] += 1

            for s in inst.strata:
                f.write("\t".join([
                    "STRATUM", inst.case_id,
                    escape_field(s.key), escape_field(s.value),
                ]) + "\n")
                counts["STRATUM"] += 1

    counts["_cases"] = n_cases
    counts["_excluded"] = n_excluded
    counts["_version"] = CASE_IR_VERSION
    return counts
