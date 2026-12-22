#!/usr/bin/env python3
"""核对 eval/answer_metrics.py 与 GraphRAG 原件在同一批真实预测上逐案一致。

`eval/answer_metrics.py` 是 GraphRAG/src/graphrag/evaluation/metrics.py 的
逐字复制品。复制品必然与原件漂移，而漂移的后果是**既有基线数字不可比**——
那正是「用同一个指标做对照」的全部意义。所以在真实数据上逐案比对，
任何一案超出容差即失败。

这个检查存在的直接原因：曾在 C++ 里复刻过同一套归一化，555 案中有 14 案
与 Python 不一致（最大逐案差 1.645e-02），根因是 Python 正则的 \\w 是
Unicode 感知的而 C++ 版按字节处理。那次漂移就是靠这个比对发现的。

用法：
    python3 tools/verify_answer_metrics.py [--predictions PATH] [--metrics-src PATH]

找不到 GraphRAG 原件时以退出码 2 结束（跳过），pin 会显示 SKIP 而不是 GREEN。
"""

import argparse
import json
import os
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_PREDICTIONS = (
    "/home/zhuxk/project/graph/GraphRAG/outputs/eval_hybrid_all_1024.json"
)
DEFAULT_METRICS_SRC = "/home/zhuxk/project/graph/GraphRAG/src"
TOLERANCE = 1e-12


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--predictions", default=DEFAULT_PREDICTIONS)
    ap.add_argument("--metrics-src", default=DEFAULT_METRICS_SRC)
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    if not os.path.exists(args.predictions):
        print(f"  SKIP  找不到预测文件：{args.predictions}")
        return 2
    if not os.path.isdir(args.metrics_src):
        print(f"  SKIP  找不到 GraphRAG 原件：{args.metrics_src}")
        return 2

    sys.path.insert(0, args.metrics_src)
    sys.path.insert(0, REPO_ROOT)
    from graphrag.evaluation.metrics import f1_score as ref_f1  # noqa: E402
    from graphrag.evaluation.metrics import normalize_answer as ref_norm  # noqa: E402
    from eval.answer_metrics import f1_score as our_f1  # noqa: E402
    from eval.answer_metrics import normalize_answer as our_norm  # noqa: E402

    with open(args.predictions, encoding="utf-8") as f:
        preds = json.load(f)["predictions"]
    if args.limit > 0:
        preds = preds[: args.limit]

    # 行式传输装不下换行，因此两侧都在同一份替换后的文本上算。
    # 若一侧用原文另一侧用替换后的文本，一旦哪天出现差异就无法判断
    # 是归一化漂移还是输入不一致。
    pairs = [
        ((p.get("answer") or "").replace("\n", " "),
         (p.get("gold_answer") or "").replace("\n", " "))
        for p in preds
    ]

    failures = 0
    norm_failures = 0
    worst = 0.0
    worst_index = -1
    for i, (pred, gold) in enumerate(pairs):
        for text in (pred, gold):
            if our_norm(text) != ref_norm(text):
                norm_failures += 1
                if norm_failures <= 3:
                    print(f"  FAIL  案 {i} 归一化不一致: {text[:60]!r}")
        diff = abs(our_f1(pred, gold) - ref_f1(pred, gold))
        if diff > worst:
            worst, worst_index = diff, i
        if diff > TOLERANCE:
            failures += 1
            if failures <= 3:
                print(f"  FAIL  案 {i}: 复制品={our_f1(pred, gold):.12f} "
                      f"原件={ref_f1(pred, gold):.12f}")

    n = len(pairs)
    mean_ours = sum(our_f1(a, b) for a, b in pairs) / n
    mean_ref = sum(ref_f1(a, b) for a, b in pairs) / n
    print(f"  ok    {n} 案逐案比对完成")
    print(f"  ok    复制品 mean f1 = {mean_ours:.12f}")
    print(f"  ok    原件   mean f1 = {mean_ref:.12f}")
    print(f"  ok    最大逐案绝对差 = {worst:.3e}（案 {worst_index}），"
          f"容差 {TOLERANCE:.0e}")

    total = failures + norm_failures
    if total == 0:
        print(f"\n全部通过（{n} 案，0 处不一致）")
        return 0
    print(f"\n存在失败（{total} 处不一致）", file=sys.stderr)
    print("narrative_token_f1 与既有基线不可比，不得报告", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
