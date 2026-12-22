"""答案文本相似度的评测指标。

**逐字复制自** GraphRAG/src/graphrag/evaluation/metrics.py，只加了注释。
之所以复制而不是 import：那个仓库不在本项目的依赖里，而跨仓库 import 会让
本项目的评测结果依赖一个不受版本控制的外部路径。

tools/verify_answer_metrics.py 拿本文件与原件在同一批真实预测上逐案比对，
任何一案超出 1e-12 即失败。这个检查已经抓到过一次漂移：第一版复制品是凭
「标准 SQuAD 脚本长什么样」写的，而不是读原件，结果顺序、空输入分支、
f1_score 的双空边界三处都与原件不同，58 处不一致。

为什么用 Python 而不是在 C++ 里再实现一遍：

`normalize_answer` 依赖 Python 正则的 Unicode `\\w` 与 `str.split()` 的
Unicode 空白切分。曾在 C++ 里复刻过一版，把 >= 0x80 的字节一律当词字符
（为了让 "éa" 不被拆成 "é" + "a"），结果在 FinReflectKG 的 555 案上有
**14 案**与 Python 不一致，最大逐案差 1.645e-02。根因是 U+2019（`’`，
UTF-8 为 \\xe2\\x80\\x99）：Python 的 `\\w` 不含它（是标点），所以 "the’"
里的 "the" 会被当独立词删掉；C++ 版把三个字节都当词字符，整个词串变成
"the\\xe2\\x80\\x99"，不删。精确复刻需要 UTF-8 解码加 Unicode 类别表，
为一个**只报告、不进 fitness** 的指标付这个代价不值得。

因此分工是：进 fitness 的三个结构分量（entity_coverage / path_f1 /
certified_target_coverage）在 C++ 侧算；本文件的叙述 token F1 在 Python
侧算，只报告。这也符合 A′ 的分工（推理侧 C++，评测侧 Python）。

⚠ 与标准 SQuAD 脚本的一处差异，读数字时要记得：
**本实现先去标点、再去冠词**，而标准 SQuAD 脚本是先去冠词、再去标点。
两者对 "the," 这类输入的结果不同：先去标点时 "the," 变成 "the" 然后被删；
先去冠词时 `\\bthe\\b` 因为 e 与 , 之间是词边界也能匹配，同样被删——
但对 "the-cat" 这类连字符输入两者会给出不同结果。
既有基线（555 案 mean = 0.1942）出自本实现，因此**必须照抄，不要"修正"**。
"""

import re
import string
from collections import Counter
from typing import Any, Dict, List


def normalize_answer(text: str) -> str:
    """小写 → 去 ASCII 标点 → 去冠词 → 合并空白。

    四步顺序与原件一致，不可交换。
    `string.punctuation` 只含 ASCII，因此 U+2019（`’`）这类非 ASCII 标点
    **不会**被删除，会留在 token 里参与比对。这是原件的行为，改它会破坏
    与既有基线的可比性。
    """
    if not text:
        return ""

    text = text.lower()
    text = text.translate(str.maketrans("", "", string.punctuation))
    text = re.sub(r"\b(a|an|the)\b", " ", text)
    # str.split() 不带参数时按 Unicode 空白切分并丢弃空串，
    # 比 re.sub(r"\\s+", " ") 多覆盖了 \\xa0 之类。照抄原件。
    text = " ".join(text.split())
    return text


def exact_match(pred: str, gold: str) -> bool:
    """归一化后完全匹配。

    本项目**不用**它做指标：实测 FinReflectKG 555 案上恒为 0（0/555），
    恒为 0 的量不提供任何选择信号。保留此函数只为与原件形状一致。
    """
    return normalize_answer(pred) == normalize_answer(gold)


def f1_score(pred: str, gold: str) -> float:
    """token 级 F1。

    用 Counter 交集而不是集合交集：重复 token 按次数配对。
    集合交集会让 "the the cat" 与 "the cat" 得到满分。

    双空边界返回 1.0（两个空答案视为完全相同）——这是原件的行为，
    照抄。它看起来反直觉，但改掉会让本实现与既有基线不可比。
    """
    pred_tokens = normalize_answer(pred).split()
    gold_tokens = normalize_answer(gold).split()

    if not pred_tokens or not gold_tokens:
        return 1.0 if pred_tokens == gold_tokens else 0.0

    common = Counter(pred_tokens) & Counter(gold_tokens)
    num_common = sum(common.values())

    if num_common == 0:
        return 0.0

    precision = num_common / len(pred_tokens)
    recall = num_common / len(gold_tokens)
    return 2 * precision * recall / (precision + recall)


def evaluate_predictions(predictions: List[Dict[str, Any]]) -> Dict[str, float]:
    """对 [{answer, gold_answer}] 求 EM 与 F1 的均值。"""
    if not predictions:
        return {"exact_match": 0.0, "f1": 0.0, "num_predictions": 0}
    total_em = 0.0
    total_f1 = 0.0
    for p in predictions:
        total_em += float(exact_match(p.get("answer", ""), p.get("gold_answer", "")))
        total_f1 += f1_score(p.get("answer", ""), p.get("gold_answer", ""))
    n = len(predictions)
    return {"exact_match": total_em / n, "f1": total_f1 / n, "num_predictions": n}
