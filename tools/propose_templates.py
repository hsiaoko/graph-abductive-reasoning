#!/usr/bin/env python3
"""让 LLM 读 schema 提出假设模板，写成 guidance 缓存。

这是论文 §5.1 第三条提议通道（metadata-guided LLM proposal）的实现：
「For goal condition g, the LLM reads the vertex types, edge types, and
attributes in S, together with the declared inventory. It proposes templates
whose consequences match g(x).」

用法：
    # 真调 LLM
    python3 tools/propose_templates.py --graph-ir data/finreflectkg/graph \\
        --goal discloses --out data/finreflectkg/guidance.tsv --count 12

    # 离线：不调 LLM，产出一组手写基线模板（用于打通链路与做对照臂）
    python3 tools/propose_templates.py --graph-ir data/finreflectkg/graph \\
        --goal discloses --out /tmp/baseline.tsv --offline

为什么必须有 --offline：端到端链路不能被网络与 API 可用性绑住。
而且离线基线是一个**对照臂**——如果 LLM 提议的模板不比手写基线好，
那说明提议通道没有贡献，这本身是 G2（随机/朴素对照）要回答的问题之一。

输出格式见 kernel/include/rsi/kernel/guidance_cache.h。
本脚本产出的模板必须能被 LoadGuidanceCache 接受，因此：
  - 只用 schema 里真实存在的顶点类型与边标签（否则加载期就被拒）
  - 不用 ML 谓词（无 MlModelRegistry，整个缓存会被拒）
  - HEAD 必须是 edge 且标签等于 goal condition
"""

import argparse
import array
import collections
import json
import os
import sys
import urllib.error
import urllib.request

DEFAULT_MODEL = "deepseek-chat"
DEFAULT_BASE_URL = "https://api.deepseek.com"


def load_schema(graph_dir: str, top_relations: int):
    """从图 IR 读顶点类型、边标签，并按频次取最常用的若干边标签。

    只给 LLM 最常用的关系，不给全部：FinReflectKG 子图有 8,542 个符号，
    全塞进 prompt 既超上下文又让模型在长尾关系上瞎猜。
    频次从 edges.bin 直接数，1.2M 条边在 Python 里用 array 读是秒级。
    """
    symbols = {}
    with open(os.path.join(graph_dir, "symbols.tsv"), encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) >= 2:
                symbols[int(parts[0])] = parts[1]

    vertex_types = collections.Counter()
    with open(os.path.join(graph_dir, "vertices.bin"), "rb") as f:
        labels = array.array("I")
        labels.frombytes(f.read())
    for lab in labels:
        vertex_types[symbols.get(lab, f"?{lab}")] += 1

    edge_labels = collections.Counter()
    with open(os.path.join(graph_dir, "edges.bin"), "rb") as f:
        raw = f.read()
    n = len(raw) // 12
    flat = array.array("I")
    flat.frombytes(raw[: n * 12])
    # edges.bin 的字段序是 (src, dst, label)，即 label 在 **index 2**。
    #
    # 这里曾经读 index 1（那是 dst），于是「关系频次表」统计的其实是
    # dst 顶点 id 的分布：484,750 个「关系」、discloses 排在第 14 万名、
    # golden 用到的 8 种关系一个都不在频次前 60。基于它得出的结论
    # （「按频次取 top-N 恰好给出最错的那 N 个」）整个是废的。
    # 正确读法下关系只有 8,048 种，discloses 是频次第 1，
    # golden 的 8 种关系有 7 种在前 60、8 种全在前 200。
    for i in range(2, n * 3, 3):
        label_id = flat[i]
        if label_id < len(symbols):
            edge_labels[symbols[label_id]] += 1

    return {
        "num_vertices": len(labels),
        "num_edges": n,
        "vertex_types": vertex_types.most_common(40),
        "edge_types": edge_labels.most_common(top_relations),
    }


PROMPT_TEMPLATE = """你在为一个图溯因推理系统提出**候选解释规则**。

系统要在一个金融知识图谱上解释「为什么某个实体 {goal} 某个目标实体」。
图谱的统计信息：
- 顶点 {num_vertices} 个，边 {num_edges} 条
- 常见顶点类型（类型名: 数量）：
{vertex_types}
- 常见关系（关系名: 数量）：
{edge_types}

请提出 {count} 条**规则模板**，每条形如：
  若 <若干前提> 成立，则 {goal}(x0, x1) 成立

硬性约束（违反任何一条，模板会被加载器直接拒绝）：
1. 只能使用上面列出的顶点类型名与关系名，**逐字一致**，不得自创、不得改写大小写
2. 前提只能是边原子 `rel(var_a, var_b)`，不得使用属性比较、不得使用任何模型/相似度谓词
3. 结论（head）必须是 `{goal}(x0, x1)`，即 x0 是根变量、x1 是目标
4. 变量命名为 x0, x1, x2, ...，root 是 x0
5. 每个变量必须声明一个上面列出的顶点类型
6. 前提里出现的每个变量都必须在变量表里声明
7. 模板之间要有实质差异：不要只是换个变量名或调换前提顺序
8. 前提数量 1 到 3 条，构成一条从 x0 出发能连到 x1 的路径

这些模板是**待检验的假设**，不是已知事实。系统会用图引擎逐个 ground 并检验，
不成立的会被驳回。因此宁可提出多样、可被证伪的假设，
也不要只提最保守的那一条。

只输出 JSON，不要任何解释文字，格式：
{{
  "templates": [
    {{
      "id": "t1",
      "vars": [{{"name": "x0", "type": "ORG"}}, {{"name": "x1", "type": "FIN_METRIC"}}],
      "antecedent": [
        {{"src": "x2", "dst": "x0", "rel": "has_stake_in", "negated": false}}
      ],
      "head": {{"src": "x0", "dst": "x1", "rel": "{goal}"}}
    }}
  ]
}}
"""


def call_llm(prompt: str, model: str, base_url: str, api_key: str,
             temperature: float) -> str:
    """OpenAI 兼容的 chat completions。用标准库，不引第三方依赖。"""
    url = base_url.rstrip("/") + "/chat/completions"
    body = json.dumps({
        "model": model,
        "messages": [{"role": "user", "content": prompt}],
        "temperature": temperature,
    }).encode("utf-8")
    req = urllib.request.Request(
        url, data=body,
        headers={"Content-Type": "application/json",
                 "Authorization": f"Bearer {api_key}"},
        method="POST")
    with urllib.request.urlopen(req, timeout=180) as resp:
        payload = json.load(resp)
    return payload["choices"][0]["message"]["content"]


def extract_json(text: str):
    """从模型输出里取出 JSON 对象。

    模型常在 JSON 前后加解释文字或包一层 ```json 代码块，
    直接 json.loads 会失败。取第一个 { 到最后一个 } 之间是最省事的稳健做法。
    """
    text = text.strip()
    if text.startswith("```"):
        text = text.split("```")[1]
        if text.startswith("json"):
            text = text[4:]
    begin = text.find("{")
    end = text.rfind("}")
    if begin < 0 or end <= begin:
        raise ValueError(f"输出里找不到 JSON 对象：{text[:200]!r}")
    return json.loads(text[begin:end + 1])


def offline_templates(goal: str, schema: dict | None = None,
                      top: int = 8) -> list:
    """手写基线模板。不调 LLM，用于打通链路与当对照臂。

    刻意写得朴素：结构都是「x2 与 x0 有某种关系，故 x0 {goal} x1」，
    即一跳前件。这是最弱的一类假设，因此如果 LLM 提议的模板打不过它，
    就说明提议通道没有贡献。

    为什么要有**多条**而不是一条：G1 的一个变体轴是「提议的选择与顺序」
    （Policy::max_templates），只有一条模板时 first_template /
    first3_templates / all 三个变体行为完全相同，而把行为一致的变体
    同时放进变体间方差 V_b 会凭空稀释它——它们对均值贡献相同、
    对离差贡献为 0，于是 V_b/V_w 的门槛被无谓地抬高。

    关系的选择依据是**频次排名**，只读 schema，不读 golden：
    这与真实 LLM 提议器拿到的信息完全一致（见 PROMPT_TEMPLATE），
    因此不构成标签泄漏。需要说明的是频次与 golden 用到的关系**相关**
    （实测 golden 的 8 种关系全在频次前 200），但相关不等于泄漏——
    「常用关系更可能出现在解释里」是先验，不是从答案反推的。

    类型一律留空（= 不受约束）。给 x2 硬编一个类型是拿猜测当约束：
    基线模板原本写死 x2:PERSON，而 golden 首跳是 regulates / depends_on
    的案里 x2 多半是 ORG，类型检查会把全部匹配刷掉，
    于是分数低得无法归因——分不清是「假设错了」还是「类型猜错了」。

    schema 为 None 时退回单条 has_stake_in 模板（保持旧调用点可用）。
    """
    if schema is None:
        return [{
            "id": "baseline_1",
            "vars": [{"name": "x0", "type": "ORG"},
                     {"name": "x1", "type": "FIN_METRIC"},
                     {"name": "x2", "type": "PERSON"}],
            "antecedent": [{"src": "x2", "dst": "x0", "rel": "has_stake_in",
                            "negated": False}],
            "head": {"src": "x0", "dst": "x1", "rel": goal},
        }]

    # goal 本身不进前件池：「用 {goal} 解释 {goal}」是循环的，
    # 而它恰好也是被掩掉的那条边，提出来只会被 Certify 拒掉、白耗预算。
    rels = [r for r, _ in schema.get("edge_types", []) if r != goal][:top]
    templates = []
    for rel in rels:
        # 两个方向都提：rel(x2, x0) 与 rel(x0, x2)。
        # 只提一个方向等于替 LLM 决定了关系的方向性，
        # 而这个信息 schema 里没有（频次表不区分主宾）。
        for i, (src, dst) in enumerate((("x2", "x0"), ("x0", "x2"))):
            templates.append({
                "id": f"baseline_{rel}_{i}",
                "vars": [{"name": "x0", "type": ""},
                         {"name": "x1", "type": ""},
                         {"name": "x2", "type": ""}],
                "antecedent": [{"src": src, "dst": dst, "rel": rel,
                                "negated": False}],
                "head": {"src": "x0", "dst": "x1", "rel": goal},
            })
    return templates


def to_cache_tsv(templates: list, goal: str, valid_types: set,
                 valid_rels: set) -> tuple:
    """把模板转成 guidance 缓存 TSV。返回 (文本, 被丢弃的模板及原因)。

    在写盘前就用 schema 过滤一遍，而不是等 C++ 加载器拒绝整个文件：
    加载器是**整文件拒绝**的，一条引用了不存在符号的模板会让全部模板作废。
    这里逐条过滤并记录原因，让提议器能从失败里学到东西。
    """
    lines = ["# guidance cache，由 tools/propose_templates.py 生成",
             "VERSION\t1"]
    dropped = []
    kept = 0
    for t in templates:
        tid = str(t.get("id") or f"t{kept}")
        variables = t.get("vars") or []
        antecedent = t.get("antecedent") or []
        head = t.get("head") or {}

        names = [v.get("name") for v in variables]
        if not names or names[0] != "x0":
            dropped.append((tid, "vars 为空或首个变量不是 x0（root 必须是 x0）"))
            continue
        if len(set(names)) != len(names):
            dropped.append((tid, "变量名重复"))
            continue
        # 空类型 = 不受约束（C++ 侧 kInvalidSymbol 的语义，见
        # guidance_cache.cc 的 VAR 分支与 match_query_cpu.cc 的 TypeOk）。
        # 这里必须放行空串，否则通配模板会在写盘前就被自己的过滤器丢掉。
        bad_type = [v.get("type") for v in variables
                    if v.get("type") and v.get("type") not in valid_types]
        if bad_type:
            dropped.append((tid, f"顶点类型不在 schema 里：{bad_type}"))
            continue
        if head.get("rel") != goal:
            dropped.append((tid, f"head 的关系不是 {goal}：{head.get('rel')}"))
            continue
        if head.get("src") != "x0" or head.get("dst") not in names:
            dropped.append((tid, "head 的 src 必须是 x0 且 dst 必须是已声明变量"))
            continue

        index_of = {n: i for i, n in enumerate(names)}
        atoms = []
        bad = None
        for a in antecedent:
            if a.get("src") not in index_of or a.get("dst") not in index_of:
                bad = f"前提引用了未声明的变量：{a}"
                break
            if a.get("rel") not in valid_rels:
                bad = f"前提的关系不在 schema 里：{a.get('rel')}"
                break
            atoms.append(a)
        if bad:
            dropped.append((tid, bad))
            continue
        if not atoms:
            dropped.append((tid, "没有前提的模板不构成解释"))
            continue

        lines.append(f"TEMPLATE\t{tid}\t{goal}\t0\tproposed")
        for i, v in enumerate(variables):
            lines.append(f"VAR\t{tid}\t{i}\t{v['name']}\t{v['type']}")
        for a in atoms:
            neg = 1 if a.get("negated") else 0
            # ATOM 列：negated kind var_x var_y name_a name_b constant op
            lines.append(
                f"ATOM\t{tid}\t{neg}\tedge\t{index_of[a['src']]}\t"
                f"{index_of[a['dst']]}\t{a['rel']}\t\t\t")
        lines.append(
            f"HEAD\t{tid}\tedge\t{index_of[head['src']]}\t"
            f"{index_of[head['dst']]}\t{head['rel']}")
        kept += 1

    return "\n".join(lines) + "\n", dropped, kept


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--graph-ir", required=True)
    ap.add_argument("--goal", required=True, help="goal condition 的关系名")
    ap.add_argument("--out", required=True)
    ap.add_argument("--count", type=int, default=12)
    ap.add_argument("--top-relations", type=int, default=200,
                    help="给 LLM 的关系数上限。实测 golden 的 8 种关系"
                         "有 7 种在频次前 60、8 种全在前 200，故默认 200")
    ap.add_argument("--model", default=os.environ.get("PROPOSER_MODEL",
                                                       DEFAULT_MODEL))
    ap.add_argument("--base-url",
                    default=os.environ.get("PROPOSER_BASE_URL", DEFAULT_BASE_URL))
    ap.add_argument("--temperature", type=float, default=0.7)
    ap.add_argument("--offline", action="store_true",
                    help="不调 LLM，产出手写基线模板")
    ap.add_argument("--offline-top", type=int, default=8,
                    help="离线模式用频次前 N 种关系各生成 2 个方向的模板，"
                         "共 2N 条。G1 的 max_templates 轴需要多于一条模板")
    ap.add_argument("--save-raw", default="",
                    help="把 LLM 原始输出存到此路径，供诊断")
    args = ap.parse_args()

    schema = load_schema(args.graph_ir, args.top_relations)
    valid_types = {t for t, _ in schema["vertex_types"]}
    valid_rels = {r for r, _ in schema["edge_types"]}
    if args.goal not in valid_rels:
        # goal 必须在**完整**关系集里，不只是 top-N。
        # 这里用 top-N 判会误拒低频但合法的 goal，所以单独全量查一次。
        all_rels = set()
        with open(os.path.join(args.graph_ir, "symbols.tsv"),
                  encoding="utf-8") as f:
            for line in f:
                parts = line.rstrip("\n").split("\t")
                if len(parts) >= 2:
                    all_rels.add(parts[1])
        if args.goal not in all_rels:
            print(f"goal condition {args.goal!r} 不在图的符号表里", file=sys.stderr)
            return 2
        valid_rels.add(args.goal)

    print(f"图：{schema['num_vertices']} 顶点 / {schema['num_edges']} 边")
    print(f"给 LLM 的 schema：{len(valid_types)} 种顶点类型、"
          f"{len(valid_rels)} 种关系（按频次取前 {args.top_relations}）")

    if args.offline:
        templates = offline_templates(args.goal, schema, args.offline_top)
        print(f"离线模式：{len(templates)} 条手写基线模板"
              f"（频次前 {args.offline_top} 种关系 × 2 个方向）")
    else:
        api_key = os.environ.get("DEEPSEEK_API_KEY") or os.environ.get(
            "DASHSCOPE_API_KEY")
        if not api_key:
            print("没有 DEEPSEEK_API_KEY 或 DASHSCOPE_API_KEY；"
                  "用 --offline 跑基线，或先设置 key", file=sys.stderr)
            return 2
        prompt = PROMPT_TEMPLATE.format(
            goal=args.goal, count=args.count,
            num_vertices=schema["num_vertices"], num_edges=schema["num_edges"],
            vertex_types="\n".join(f"  - {t}: {c}"
                                   for t, c in schema["vertex_types"]),
            edge_types="\n".join(f"  - {r}: {c}"
                                 for r, c in schema["edge_types"]),
        )
        print(f"调用 {args.model} @ {args.base_url} ...")
        try:
            raw = call_llm(prompt, args.model, args.base_url, api_key,
                           args.temperature)
        except urllib.error.HTTPError as exc:
            print(f"HTTP {exc.code}: {exc.read().decode('utf-8', 'replace')[:400]}",
                  file=sys.stderr)
            return 2
        except (urllib.error.URLError, TimeoutError) as exc:
            print(f"网络失败：{exc}", file=sys.stderr)
            return 2
        if args.save_raw:
            with open(args.save_raw, "w", encoding="utf-8") as f:
                f.write(raw)
            print(f"原始输出已存 {args.save_raw}")
        try:
            parsed = extract_json(raw)
        except (ValueError, json.JSONDecodeError) as exc:
            print(f"解析模型输出失败：{exc}", file=sys.stderr)
            return 1
        templates = parsed.get("templates") or []
        print(f"模型返回 {len(templates)} 条模板")

    text, dropped, kept = to_cache_tsv(templates, args.goal, valid_types,
                                       valid_rels)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(text)

    print(f"\n写入 {args.out}：保留 {kept} 条，丢弃 {len(dropped)} 条")
    for tid, reason in dropped:
        print(f"  丢弃 {tid}: {reason}")
    if kept == 0:
        print("没有任何模板通过 schema 过滤，缓存为空", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
