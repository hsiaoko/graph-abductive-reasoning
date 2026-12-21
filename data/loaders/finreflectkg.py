"""FinReflectKG-MultiHopQA 的加载器。

关键设计决定：golden path 由 **provenance join** 得到，不由实体名匹配得到。

按名字匹配的实测天花板（555 案、808 个不同展示名、全量图 2,477,375 实体）：
原样小写命中 60.4%，加去标点 61.4%，再加单复数归一后 end 槽上限 67.1%。
更糟的是子串匹配会产生**语义反转**的错误绑定，例如
'Accrued Balance' → 'non-accrued balance'，且不报错。
116 个 end 名在图里连子串都不存在，因为它们是 '$1.25 Billion Revenue'、
'0.4%'、'91+ Still Accruing' 这类**给人看的量**，不是图实体。

provenance join 走 path_data.hop_N_rel 的 (source_file, page_id, chunk_id)
回原始 parquet 三元组。全量验证 826 个 key 中 814 个命中（98.5%）。

构图按 555 案涉及的 ticker 做子图抽取（68 个 ticker，2022–2024）。
抽取的是这些公司的**全部**三元组，不只是 golden 路径上的，
否则子图里没有干扰结构，任务会退化成照抄答案。
"""

from __future__ import annotations

import collections
import glob
import json
import os
import struct
from typing import Dict, List, Optional, Tuple

from .base import (
    IR_VERSION,
    CaseInstance,
    GoldenEntity,
    GoldenPath,
    InstanceLoader,
    Stratum,
)

QA_SUBDIR = "FinReflectKG-MultiHopQA"
QA_FILE = "final_master_dataset.json"


def parse_pattern(pattern: str) -> Tuple[List[str], List[str]]:
    """把 'PERSON -> Has_Stake_In -> ORG -> Discloses -> FIN_METRIC' 拆开。

    返回 (顶点类型序列, 关系序列)。类型在偶数位、关系在奇数位。
    2-hop 得到 3 类型 2 关系，3-hop 得到 4 类型 3 关系——这正是实体槽
    变长的来源，用固定三槽模型会丢掉 3-hop 案的 node_2/node_3。
    """
    parts = [p.strip() for p in pattern.split("->")]
    return parts[0::2], parts[1::2]


def ordered_entity_slots(entities: dict) -> List[Tuple[str, str]]:
    """把 QA 的 entities 字段归一化成有序 (槽名, 展示名) 列表。

    字段命名在两档之间不一致：2-hop 用 'intermediate'，3-hop 用
    'node_2'/'node_3'。按固定字段名读会丢掉全部 3-hop 案的中间实体。
    这里把 start 放首位、end 放末位、其余按键名排序（node_2 < node_3）。
    """
    if not entities:
        return []
    out: List[Tuple[str, str]] = []
    if entities.get("start"):
        out.append(("start", entities["start"]))
    mid = sorted(k for k in entities if k not in ("start", "end") and entities[k])
    for k in mid:
        out.append((k, entities[k]))
    if entities.get("end"):
        out.append(("end", entities["end"]))
    return out


class FinReflectKgLoader(InstanceLoader):
    """format_name = 'finreflectkg-multihop'"""

    @property
    def format_name(self) -> str:
        return "finreflectkg-multihop"

    # --- 内部状态 ---------------------------------------------------------
    # build_graph 填，load_case 用。两者分开是为了让构图只跑一次
    # （全量扫描 1.6 GB parquet 约十分钟），之后反复加载实例。
    def __init__(self) -> None:
        self._entity_id: Dict[str, int] = {}
        self._entity_type: Dict[str, str] = {}
        self._type_conflicts: Dict[str, collections.Counter] = {}
        self._symbol_id: Dict[str, int] = {}
        self._edges: List[Tuple[int, int, int]] = []
        self._provenance: Dict[Tuple[str, str, str], List[tuple]] = {}
        self._questions: Dict[str, dict] = {}
        self._graph_built = False

    # --- 符号表 -----------------------------------------------------------
    def _sym(self, name: str) -> int:
        if name not in self._symbol_id:
            self._symbol_id[name] = len(self._symbol_id)
        return self._symbol_id[name]

    def _entity(self, name: str, entity_type: str) -> int:
        if name not in self._entity_id:
            self._entity_id[name] = len(self._entity_id)
            self._entity_type[name] = entity_type
        else:
            # 同一实体在不同行可能有不同类型标注。记录冲突但不覆盖：
            # 覆盖会让顶点标签取决于扫描顺序，从而不可复现。
            if entity_type and self._entity_type[name] != entity_type:
                self._type_conflicts.setdefault(name, collections.Counter())[
                    entity_type
                ] += 1
        return self._entity_id[name]

    # --- 构图 -------------------------------------------------------------
    def _read_questions(self, root: str) -> List[dict]:
        path = os.path.join(root, QA_SUBDIR, QA_FILE)
        with open(path, encoding="utf-8") as f:
            return json.load(f)["questions"]

    def _wanted_tickers(self, questions: List[dict]) -> set:
        tickers = set()
        for q in questions:
            for i in (1, 2, 3):
                rel = (q.get("path_data") or {}).get(f"hop_{i}_rel")
                if isinstance(rel, dict) and rel.get("source_file"):
                    tickers.add(rel["source_file"].split("_10k_")[0])
        return tickers

    def _needed_provenance(self, questions: List[dict]) -> set:
        need = set()
        for q in questions:
            for i in (1, 2, 3):
                rel = (q.get("path_data") or {}).get(f"hop_{i}_rel")
                if isinstance(rel, dict) and rel.get("source_file"):
                    need.add(
                        (rel["source_file"], rel.get("page_id"), rel.get("chunk_id"))
                    )
        return need

    def build_graph(self, root: str, out_dir: str, parquet_dir: str) -> dict:
        """扫描 parquet 建子图，同时建 provenance 索引。一次遍历产出两者。

        parquet_dir 是 FinReflectKG 的 data/ 目录（103 个分片）。
        与 root 分开传，因为 QA 数据集与原始 KG 是两个独立仓库。
        """
        try:
            import pyarrow.parquet as pq
        except ImportError as exc:  # pragma: no cover
            raise RuntimeError("需要 pyarrow 读取 parquet") from exc

        questions = self._read_questions(root)
        self._questions = {str(q["question_id"]): q for q in questions}
        wanted = self._wanted_tickers(questions)
        needed = self._needed_provenance(questions)

        cols = [
            "entity", "entity_type", "relationship", "target", "target_type",
            "source_file", "page_id", "chunk_id", "ticker", "year",
        ]
        shards = sorted(glob.glob(os.path.join(parquet_dir, "train-*.parquet")))
        if not shards:
            raise FileNotFoundError(f"{parquet_dir} 下没有 train-*.parquet")

        kept_rows = 0
        for shard in shards:
            t = pq.read_table(shard, columns=cols)
            d = t.to_pydict()
            n = len(d["entity"])
            for i in range(n):
                key = (d["source_file"][i], d["page_id"][i], d["chunk_id"][i])
                if key in needed:
                    # provenance 索引存原始字符串，稍后 load_case 再映射成 id。
                    # 这样构图与 golden 解析可以独立重跑。
                    self._provenance.setdefault(key, []).append(
                        (
                            d["entity"][i], d["entity_type"][i],
                            d["relationship"][i], d["target"][i],
                            d["target_type"][i], d["year"][i],
                        )
                    )
                if d["ticker"][i] in wanted:
                    s = self._entity(d["entity"][i], d["entity_type"][i])
                    o = self._entity(d["target"][i], d["target_type"][i])
                    r = self._sym(d["relationship"][i])
                    self._edges.append((s, o, r))
                    kept_rows += 1
            del t

        # 顶点类型也要进符号表
        for name, ty in self._entity_type.items():
            if ty:
                self._sym(ty)

        # 边去重后排序。排序键必须与 C++ Graph::Finalize 一致：
        # (src, dst, label)。两边不一致会让 HasEdge 的二分查找失效。
        self._edges = sorted(set(self._edges))

        os.makedirs(out_dir, exist_ok=True)
        self._write_graph_ir(out_dir)

        self._graph_built = True
        meta = {
            "ir_version": IR_VERSION,
            "format": self.format_name,
            "num_vertices": len(self._entity_id),
            "num_edges": len(self._edges),
            "num_symbols": len(self._symbol_id),
            "num_tickers": len(wanted),
            "rows_kept": kept_rows,
            "provenance_keys_needed": len(needed),
            "provenance_keys_found": len(self._provenance),
            "entity_type_conflicts": len(self._type_conflicts),
        }
        with open(os.path.join(out_dir, "meta.json"), "w", encoding="utf-8") as f:
            json.dump(meta, f, ensure_ascii=False, indent=2)
        return meta

    def _write_graph_ir(self, out_dir: str) -> None:
        with open(os.path.join(out_dir, "symbols.tsv"), "w", encoding="utf-8") as f:
            for name, i in sorted(self._symbol_id.items(), key=lambda kv: kv[1]):
                f.write(f"{i}\t{name}\n")

        with open(os.path.join(out_dir, "entities.tsv"), "w", encoding="utf-8") as f:
            for name, i in sorted(self._entity_id.items(), key=lambda kv: kv[1]):
                f.write(f"{i}\t{name}\t{self._entity_type.get(name, '')}\n")

        # 顶点标签写成 id → label symbol 的定长数组。
        # 先建数组再一次性 pack，避免逐顶点反查名字（那是 O(n) 次字典查找
        # 加字符串比较，在百万级顶点上明显更慢）。
        n = len(self._entity_id)
        id_to_type: List[int] = [0] * n
        for name, i in self._entity_id.items():
            ty = self._entity_type.get(name, "")
            id_to_type[i] = self._symbol_id.get(ty, 0)
        with open(os.path.join(out_dir, "vertices.bin"), "wb") as f:
            f.write(struct.pack(f"<{n}I", *id_to_type))

        m = len(self._edges)
        with open(os.path.join(out_dir, "edges.bin"), "wb") as f:
            for s, d, r in self._edges:
                f.write(struct.pack("<3I", s, d, r))

    # --- 逐案加载 ---------------------------------------------------------
    def list_cases(self, root: str) -> List[str]:
        if not self._questions:
            qs = self._read_questions(root)
            self._questions = {str(q["question_id"]): q for q in qs}
        return sorted(self._questions, key=lambda x: int(x))

    def strata_of(self, case_id: str) -> List[Stratum]:
        q = self._questions.get(case_id)
        if q is None:
            return []
        out = [Stratum("pattern", q.get("pattern", ""))]
        out.append(Stratum("hop_count", str(q.get("hop_count", ""))))
        out.append(Stratum("document_relationship",
                           q.get("document_relationship", "")))
        return out

    def load_case(self, root: str, case_id: str) -> CaseInstance:
        inst = CaseInstance(case_id=case_id)
        q = self._questions.get(case_id)
        if q is None:
            inst.excluded_reason = f"case_id {case_id} 不在数据集中"
            return inst

        inst.question_text = q.get("question", "")
        inst.golden_answer_text = q.get("answer", "")
        inst.strata = self.strata_of(case_id)

        if not self._graph_built:
            inst.excluded_reason = "尚未调用 build_graph，实体无法映射到顶点 id"
            return inst

        types, rels = parse_pattern(q.get("pattern", ""))
        slots = ordered_entity_slots(q.get("entities") or {})

        resolved, reason = self._resolve_golden_path(q, types, rels, slots)
        if resolved is None:
            inst.excluded_reason = reason
            return inst

        inst.golden_path = resolved

        # 目标事实与锚点。论文的 observation O = (A, F)：
        # A 是待解释的锚点，F 是已验证的目标事实。
        # 对 FinReflectKG，每案一个目标事实，因此 |A| = 1，
        # coverage 是二值——这正是它不适合当演化期 fitness 的原因。
        end_vertex = resolved.entities[-1].vertex if resolved.entities else -1
        if end_vertex >= 0:
            inst.observation_anchors = [end_vertex]
            last_rel = resolved.relations[-1] if resolved.relations else -1
            if last_rel >= 0 and len(resolved.nodes) >= 2:
                inst.observation_facts = [
                    f"e({resolved.nodes[-2]},{last_rel},{resolved.nodes[-1]})"
                ]
                inst.validated_facts = list(inst.observation_facts)
                inst.goal_condition = last_rel

        # 被掩掉的就是目标事实本身。E_O = 全部已验证事实 − masked_facts，
        # 由 C++ 侧计算。这里不展开 E_O，否则 IR 会重复整张图的边。
        inst.masked_facts = list(inst.observation_facts)
        # FinReflectKG 没有 validated negative controls（architecture.md §5.1），
        # 因此两个控制集都为空，d_ctrl 恒为 unknown，Instance 的 use_quality
        # 必须设为 false。这不是缺陷而是该数据集的既成事实，
        # 也是合成 gMark 图成为演化期主战场的原因。
        inst.controls_visible = []
        inst.controls_test = []
        return inst

    def _resolve_golden_path(
        self, q: dict, types: List[str], rels: List[str],
        slots: List[Tuple[str, str]],
    ) -> Tuple[Optional[GoldenPath], str]:
        """按 provenance join 复原 golden 路径。

        消歧规则（同一 chunk 常有多条三元组，实测 4 到 7 条）：
          1. 关系名必须等于该跳 pattern 的关系（小写化后比较）
          2. 链连续性：上一跳的 target 必须是下一跳的 source
          3. 仍有多个候选时用 QA 的展示名做校验

        任何一跳解析不出唯一结果就整案排除。**不做模糊兜底**：
        模糊匹配会把 golden 目标绑到语义相反的实体上且不报错，
        那比排除一整案危险得多。
        """
        path_data = q.get("path_data") or {}
        hops: List[List[tuple]] = []
        for i, rel in enumerate(rels):
            key_rel = path_data.get(f"hop_{i + 1}_rel")
            if not isinstance(key_rel, dict) or not key_rel.get("source_file"):
                return None, f"hop_{i + 1} 缺 provenance"
            key = (
                key_rel["source_file"],
                key_rel.get("page_id"),
                key_rel.get("chunk_id"),
            )
            candidates = self._provenance.get(key)
            if not candidates:
                return None, (
                    f"hop_{i + 1} 的 provenance {key} 在 parquet 中找不到对应三元组"
                )
            want = rel.lower()
            matched = [c for c in candidates if (c[2] or "").lower() == want]
            if not matched:
                return None, (
                    f"hop_{i + 1} 的 provenance 下无关系 {rel} 的三元组"
                    f"（该 chunk 有 {len(candidates)} 条，关系为 "
                    f"{sorted({c[2] for c in candidates})}）"
                )
            hops.append(matched)

        # 链式消歧：从第一跳开始，逐跳要求 source 等于上一跳的 target
        chain: List[tuple] = []
        current_target: Optional[str] = None
        for i, matched in enumerate(hops):
            picks = matched
            if current_target is not None:
                narrowed = [c for c in picks if c[0] == current_target]
                if not narrowed:
                    return None, (
                        f"hop_{i + 1} 无法与上一跳衔接：期望 source="
                        f"{current_target!r}，实际候选 source="
                        f"{sorted({c[0] for c in picks})}"
                    )
                picks = narrowed
            elif slots:
                # 第一跳用 QA 的 start 展示名校验
                want_start = slots[0][1].lower()
                narrowed = [c for c in picks if c[0].lower() == want_start]
                if len(narrowed) == 1:
                    picks = narrowed
            if len(picks) != 1:
                return None, (
                    f"hop_{i + 1} 消歧后仍有 {len(picks)} 个候选，"
                    f"拒绝猜测：{[(c[0], c[2], c[3]) for c in picks][:5]}"
                )
            chain.append(picks[0])
            current_target = picks[0][3]

        # 组装 GoldenPath
        gp = GoldenPath()
        node_names = [chain[0][0]] + [c[3] for c in chain]
        for name in node_names:
            gp.nodes.append(self._entity_id.get(name, -1))
        for c in chain:
            gp.relations.append(self._symbol_id.get(c[2], -1))

        # 实体槽：用链上的真实图名，QA 展示名另存一栏。
        # 两者不可混：展示名可能是 '$1.25 Billion Revenue' 这类图里没有的量。
        type_of = {}
        type_of[chain[0][0]] = chain[0][1]
        for c in chain:
            type_of[c[3]] = c[4]
        for pos, name in enumerate(node_names):
            display = slots[pos][1] if pos < len(slots) else ""
            gp.entities.append(
                GoldenEntity(
                    position=pos,
                    graph_name=name,
                    display_name=display,
                    vertex=self._entity_id.get(name, -1),
                    entity_type=type_of.get(name, ""),
                )
            )

        for i, rel in enumerate(rels):
            key_rel = path_data.get(f"hop_{i + 1}_rel") or {}
            gp.provenance.append(
                f"{key_rel.get('source_file')}|{key_rel.get('page_id')}|"
                f"{key_rel.get('chunk_id')}"
            )

        # 槽数必须与 pattern 的顶点类型数一致，否则说明解析出了错的链
        if len(gp.entities) != len(types):
            return None, (
                f"解析出 {len(gp.entities)} 个实体但 pattern 有 {len(types)} 个类型"
            )
        for ent, want_type in zip(gp.entities, types):
            if ent.entity_type and ent.entity_type != want_type:
                return None, (
                    f"位置 {ent.position} 的类型 {ent.entity_type} "
                    f"与 pattern 要求的 {want_type} 不符"
                )
        if any(e.vertex < 0 for e in gp.entities):
            return None, "有实体未能映射到顶点 id"

        return gp, ""
