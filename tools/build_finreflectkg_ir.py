#!/usr/bin/env python3
"""构建 FinReflectKG 的图 IR 与 555 案实例 IR。

用法：
    python3 tools/build_finreflectkg_ir.py \\
        --qa-root /home/zhuxk/project/graph/GraphRAG/data \\
        --parquet-dir /ssd_data/zhuxk/graphs/KG/FinReflectKG/data \\
        --out data/finreflectkg

产出：
    <out>/graph/          图 IR（symbols.tsv, entities.tsv, vertices.bin,
                          edges.bin, meta.json）
    <out>/cases/*.json    每案一份实例 IR
    <out>/exclusions.json 被排除的案例及原因（**必须落盘**）
    <out>/summary.json    计数汇总

排除清单必须落盘的理由：「哪些案被排除」直接影响所有分数的口径。
静默丢弃会让不同实验的数字不可比而无人察觉。

全量扫描 103 个 parquet 分片约十分钟，因此构图与逐案加载分开，
构图只跑一次。建议后台运行：
    setsid nohup python3 tools/build_finreflectkg_ir.py ... > /tmp/ir.log 2>&1 &
"""

import argparse
import collections
import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data"))

from loaders.base import REGISTRY  # noqa: E402
from loaders.case_ir import write_case_ir_tsv  # noqa: E402
from loaders.finreflectkg import FinReflectKgLoader  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--qa-root", required=True,
                    help="含 FinReflectKG-MultiHopQA/ 的目录")
    ap.add_argument("--parquet-dir", required=True,
                    help="FinReflectKG 的 data/ 目录（train-*.parquet）")
    ap.add_argument("--out", required=True, help="IR 输出目录")
    ap.add_argument("--limit", type=int, default=0,
                    help="只处理前 N 案（0 = 全部），用于快速试跑")
    ap.add_argument("--skip-graph", action="store_true",
                    help="跳过构图，复用 <out>/graph 下已落盘的 provenance 索引。"
                         "消歧逻辑的调试迭代远快于十分钟的全量扫描。")
    args = ap.parse_args()

    REGISTRY.register(FinReflectKgLoader())
    loader = REGISTRY.find("finreflectkg-multihop")
    if loader is None:
        print("注册表找不到 finreflectkg-multihop", file=sys.stderr)
        return 1

    graph_dir = os.path.join(args.out, "graph")
    if args.skip_graph:
        print(f"[1/3] 跳过构图，从 {graph_dir} 恢复 provenance 索引", flush=True)
        loader.load_provenance(graph_dir, args.qa_root)
        with open(os.path.join(graph_dir, "meta.json"), encoding="utf-8") as f:
            meta = json.load(f)
    else:
        print(f"[1/3] 构图 → {graph_dir}", flush=True)
        meta = loader.build_graph(args.qa_root, graph_dir, args.parquet_dir)
    for k, v in meta.items():
        print(f"      {k}: {v}", flush=True)

    print("[2/3] 逐案加载", flush=True)
    case_ids = loader.list_cases(args.qa_root)
    if args.limit > 0:
        case_ids = case_ids[: args.limit]

    cases_dir = os.path.join(args.out, "cases")
    os.makedirs(cases_dir, exist_ok=True)

    exclusions = []
    slot_hist = collections.Counter()
    strata = collections.defaultdict(collections.Counter)
    ok = 0
    # TSV 是 C++ 侧读的机器格式，JSON 留给人看和调试。
    # 两份都写：JSON 的可读性在排查 golden 解析错误时不可替代，
    # 而 C++ 读 JSON 需要额外依赖。
    instances = []
    for cid in case_ids:
        inst = loader.load_case(args.qa_root, cid)
        instances.append(inst)
        with open(os.path.join(cases_dir, f"{cid}.json"), "w",
                  encoding="utf-8") as f:
            json.dump(inst.to_json(), f, ensure_ascii=False, indent=1)
        if inst.excluded_reason:
            exclusions.append({"case_id": cid, "reason": inst.excluded_reason})
        else:
            ok += 1
            if inst.golden_path is not None:
                slot_hist[len(inst.golden_path.entities)] += 1
        for s in inst.strata:
            strata[s.key][s.value] += 1

    ir_path = os.path.join(args.out, "cases.tsv")
    ir_counts = write_case_ir_tsv(instances, ir_path)
    print(f"[3/4] 写 case IR TSV → {ir_path}", flush=True)
    for key in sorted(k for k in ir_counts if not k.startswith("_")):
        print(f"      {key}: {ir_counts[key]}", flush=True)

    print("[4/4] 写排除清单与汇总", flush=True)
    with open(os.path.join(args.out, "exclusions.json"), "w",
              encoding="utf-8") as f:
        json.dump({"count": len(exclusions), "cases": exclusions}, f,
                  ensure_ascii=False, indent=1)

    # 槽数分布是「实体槽变长」这条事实的可执行记录。
    # 期望 {3: 290, 4: 265}（2-hop 三槽、3-hop 四槽）。
    # 若某天变成 {3: 555}，说明 3-hop 案的 node_2/node_3 又被丢了。
    summary = {
        "total_cases": len(case_ids),
        "loaded": ok,
        "excluded": len(exclusions),
        "slot_count_histogram": dict(sorted(slot_hist.items())),
        "strata": {k: dict(v.most_common()) for k, v in sorted(strata.items())},
        "case_ir_counts": ir_counts,
        "graph_meta": meta,
    }
    with open(os.path.join(args.out, "summary.json"), "w",
              encoding="utf-8") as f:
        json.dump(summary, f, ensure_ascii=False, indent=2)

    print(json.dumps({k: summary[k] for k in
                      ("total_cases", "loaded", "excluded",
                       "slot_count_histogram")}, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
