#!/usr/bin/env python3
"""构建合成 gMark 工作负载：图 IR + 案例 IR + guidance 缓存。

用法：
    python3 tools/build_synthetic_gmark.py \\
        --config-dir data/synthetic \\
        --out data/synthetic

产出：
    <out>/graph/        图 IR（symbols.tsv, entities.tsv, vertices.bin,
                        edges.bin, format.txt, meta.json）
    <out>/cases.tsv     案例 IR（含 CTRL_VIS / CTRL_TEST 记录——这是本批的重点）
    <out>/cases/*.json  每案一份人读副本
    <out>/guidance.tsv  plant 的 GAR 作为候选规则模板（Solver 取规则的唯一通道）
    <out>/summary.json  计数汇总，含「请求 vs 实际 plant」的规则数

为什么必须有这个数据集：FinReflectKG 没有任何 validated negative controls
（它的 loader 把 controls_visible/controls_test 写死为空，cases.tsv 里一条
CTRL_VIS 都没有），于是 d_ctrl 恒 unknown → Q_s 恒 unknown →
ValidateInstance 拒绝「use_quality 为真且 controls 为空」，9 代演化全程
use_quality=false，**内部度量轴一次都没被算过**（architecture.md §9 后果二、
§9.1、§15.26）。

配置在 <config-dir>/config.json，属 **Instance 声明**：人写、入库，
Improver 与 Solver 都不可写。改它等于改考卷，须走 §11.1 人工审计，
且改完之后所有既有基线都要重测（跨配置的分数不可比）。
"""

import argparse
import collections
import json
import os
import sys

sys.path.insert(0, os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "data"))

from loaders.base import REGISTRY  # noqa: E402
from loaders.case_ir import write_case_ir_tsv  # noqa: E402
from loaders.synthetic_gmark import (  # noqa: E402
    FORMAT_NAME,
    SyntheticGMarkLoader,
)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--config-dir", default="data/synthetic",
                    help="含 config.json 的目录（Instance 声明，人写不可演化）")
    ap.add_argument("--out", default="data/synthetic", help="输出目录")
    args = ap.parse_args()

    REGISTRY.register(SyntheticGMarkLoader())
    loader = REGISTRY.find(FORMAT_NAME)
    if loader is None:
        print(f"注册表找不到 {FORMAT_NAME}", file=sys.stderr)
        return 1

    graph_dir = os.path.join(args.out, "graph")
    print(f"[1/4] 生成图与案例 → {graph_dir}", flush=True)
    meta = loader.build_graph(args.config_dir, graph_dir)
    for k in ("seed", "num_vertices", "num_edges", "num_symbols",
              "num_rules_requested", "num_rules_planted", "num_rules_skipped",
              "num_cases", "num_cases_scorable", "controls_visible_total",
              "hub_exponent"):
        print(f"      {k}: {meta.get(k)}", flush=True)
    if meta.get("rules_skipped"):
        # 请求数与实际数不一致必须**显眼**：难度旋钮没拧到位而无人察觉，
        # 会让之后每一批的分数都不可比。
        print("      ⚠ 有规则未能 plant：", flush=True)
        for s in meta["rules_skipped"]:
            print(f"        - {s}", flush=True)

    print("[2/4] 逐案落盘", flush=True)
    case_ids = loader.list_cases(args.config_dir)
    cases_dir = os.path.join(args.out, "cases")
    os.makedirs(cases_dir, exist_ok=True)
    instances = []
    exclusions = []
    strata = collections.defaultdict(collections.Counter)
    ctrl_vis_total = 0
    ctrl_test_total = 0
    for cid in case_ids:
        inst = loader.load_case(args.config_dir, cid)
        instances.append(inst)
        with open(os.path.join(cases_dir, f"{cid}.json"), "w",
                  encoding="utf-8") as f:
            json.dump(inst.to_json(), f, ensure_ascii=False, indent=1)
        if inst.excluded_reason:
            exclusions.append({"case_id": cid, "reason": inst.excluded_reason})
        ctrl_vis_total += len(inst.controls_visible)
        ctrl_test_total += len(inst.controls_test)
        for s in inst.strata:
            strata[s.key][s.value] += 1

    ir_path = os.path.join(args.out, "cases.tsv")
    ir_counts = write_case_ir_tsv(instances, ir_path)
    print(f"[3/4] 写 case IR TSV → {ir_path}", flush=True)
    for key in sorted(k for k in ir_counts if not k.startswith("_")):
        print(f"      {key}: {ir_counts[key]}", flush=True)

    guid_path = os.path.join(args.out, "guidance.tsv")
    n_tmpl = loader.write_guidance(guid_path)
    print(f"[4/4] 写 guidance 缓存 → {guid_path}（{n_tmpl} 个模板）", flush=True)

    with open(os.path.join(args.out, "exclusions.json"), "w",
              encoding="utf-8") as f:
        json.dump({"count": len(exclusions), "cases": exclusions}, f,
                  ensure_ascii=False, indent=1)

    # CTRL_VIS 的计数是本批的**验收点**：它为 0 就等于什么都没做成
    # （那正是 FinReflectKG 的状态，也是 d_ctrl 恒 unknown 的原因）。
    if ir_counts.get("CTRL_VIS", 0) == 0:
        print("✗ CTRL_VIS 记录数为 0：A⁻_vis 仍为空，d_ctrl 依旧 unknown，"
              "本批的目标没达成", file=sys.stderr)
        return 1

    summary = {
        "graph_meta": meta,
        "case_ir_counts": ir_counts,
        "guidance_templates": n_tmpl,
        "excluded": len(exclusions),
        "controls_visible_total": ctrl_vis_total,
        "controls_test_total": ctrl_test_total,
        "strata": {k: dict(v.most_common()) for k, v in sorted(strata.items())},
    }
    with open(os.path.join(args.out, "summary.json"), "w",
              encoding="utf-8") as f:
        json.dump(summary, f, ensure_ascii=False, indent=2)

    print(json.dumps({"rules_planted": meta["num_rules_planted"],
                      "cases": meta["num_cases"],
                      "scorable": meta["num_cases_scorable"],
                      "CTRL_VIS": ir_counts.get("CTRL_VIS"),
                      "CTRL_TEST": ir_counts.get("CTRL_TEST"),
                      "guidance_templates": n_tmpl},
                     ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
