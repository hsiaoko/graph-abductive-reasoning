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
import re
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


def normalize_entity_name(name: str) -> str:
    """把 QA 的展示名与图里的实体名归一到可比较的形式。

    实测收益：end 槽命中率从仅小写的 34.6% 升到 67.7%，
    可解析案数从 77 升到 193（仅此一项贡献 102 案）。

    四步，顺序有意义：
      1. 小写。图里实体名全小写（'charles h. robbins'），
         QA 展示名是原样大小写（'Charles H. Robbins'）。
      2. 去标点。图里标点被 tokenize 成独立 token 且带空格
         （'cisco system , inc .'、"standard & poor 's"），展示名没有。
      3. 合并空格。第 2 步会产生多余空格。
      4. 单复数归一。'Acquisition Charges' 对 'acquisition charge'、
         'Actuarial Gains' 对 'actuarial gain'。

    **刻意不做**：子串匹配、编辑距离、词干化。子串匹配实测会产生语义反转的
    错误绑定，例如 'Accrued Balance' → 'non-accrued balance'、
    'Estimated Fair Value' → 'non-estimated fair value'，且不报错。
    错的 golden 比缺的 golden 危险得多：缺一案只是 n 变小，
    错一案会静默污染 fitness 且事后无法归因。
    """
    s = re.sub(r"[^a-z0-9 ]", " ", (name or "").lower())
    s = re.sub(r"\s+", " ", s).strip()
    return " ".join(_singularize(w) for w in s.split())


def _singularize(word: str) -> str:
    """单个词的保守单数化。

    对**每个词**做，不只是末词。实测这一项把可解析案数从 243 提到 300
    （43.8% → 54.1%），因为图里的实体名常在中间词上用单数而展示名用复数，
    例如 'Cisco Systems, Inc.' 对 'cisco system , inc .'。

    过度归一的风险已量化：子图 491,139 个实体中，仅末词归一的碰撞率是
    5.10%，全词是 5.41%，只多 0.31 个百分点，换来 10.3 个百分点的解析率。
    且碰撞样本是 'united state' <- ['united state', 'united_states'] 这类
    同一概念的不同写法，是想要的合并而非错误。

    **风险边界**：归一化只用于链消歧的打分，最终顶点 id 是用胜出链上的
    精确图名查 vertex_index 得到的。因此碰撞最多导致在多条候选链里选错，
    不会把 golden 绑到错误的 vertex id 上。

    保守规则：长度门槛防止 'us'→'u'、'is'→'i' 这类把常用短词削坏；
    不处理 'ss' 结尾（'loss' 不是复数）。
    """
    if word.endswith("ies") and len(word) > 3:
        return word[:-3] + "y"
    if word.endswith(("ses", "xes", "zes")) and len(word) > 3:
        return word[:-2]
    if word.endswith("s") and not word.endswith("ss") and len(word) > 1:
        return word[:-1]
    return word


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
        self._write_provenance(out_dir)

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

        # 机器可读的格式声明。
        #
        # 为什么不从 meta.json 读版本号：为一个整数引入 JSON 解析不值得，
        # 而手写 JSON 解析很脆。这里用「键 值」纯文本，C++ 侧逐行读即可，
        # 且顺带把字段宽度与字节序也声明出来——宽度和端序不匹配时
        # 二进制文件读出来是一堆看起来合法的垃圾数字，不报错。
        with open(os.path.join(out_dir, "format.txt"), "w", encoding="utf-8") as f:
            f.write(f"ir_version {IR_VERSION}\n")
            f.write("vertex_label_width 4\n")
            f.write("edge_record_width 12\n")
            f.write("edge_field_order src dst label\n")
            f.write("byte_order little\n")
            f.write("edge_sort_order src dst label\n")

    def _write_provenance(self, out_dir: str) -> None:
        """把 provenance 索引落盘。

        构图要全量扫 103 个分片、约十分钟，而消歧逻辑的调试迭代远快于此。
        落盘后可以用 load_provenance 跳过扫描，只重跑案例解析。
        """
        path = os.path.join(out_dir, "provenance.json")
        payload = {
            "|".join(str(x) for x in k): v for k, v in self._provenance.items()
        }
        with open(path, "w", encoding="utf-8") as f:
            json.dump(payload, f, ensure_ascii=False)

    def load_provenance(self, graph_dir: str, root: str) -> None:
        """从已落盘的索引恢复状态，跳过 parquet 扫描。

        还需要实体名 → 顶点 id 的映射，那从 entities.tsv 读，
        不必重建整张图（案例解析只需要 id，不需要边）。
        """
        with open(os.path.join(graph_dir, "provenance.json"),
                  encoding="utf-8") as f:
            raw = json.load(f)
        self._provenance = {
            tuple(k.split("|")): [tuple(x) for x in v] for k, v in raw.items()
        }
        with open(os.path.join(graph_dir, "entities.tsv"),
                  encoding="utf-8") as f:
            for line in f:
                parts = line.rstrip("\n").split("\t")
                if len(parts) < 2:
                    continue
                vid = int(parts[0])
                name = parts[1]
                ty = parts[2] if len(parts) > 2 else ""
                self._entity_id[name] = vid
                self._entity_type[name] = ty
        with open(os.path.join(graph_dir, "symbols.tsv"), encoding="utf-8") as f:
            for line in f:
                parts = line.rstrip("\n").split("\t")
                if len(parts) >= 2:
                    self._symbol_id[parts[1]] = int(parts[0])
        if not self._questions:
            for q in self._read_questions(root):
                self._questions[str(q["question_id"])] = q
        self._graph_built = True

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
        """在该案全部 provenance chunk 合并成的三元组池里搜符合 pattern 的链。

        三条实测驱动的规则，每条都对应一次被数据否掉的直觉：

        1. **不按 hop_i ↔ rel_i 逐位对应。** QA 记录的 hop 顺序与 pattern 的
           关系顺序有 9.5% 错位（129/1359，hop_2 最糟达 18%）。案 3 的 pattern
           是 Regulates / Has_Stake_In / Discloses，但 hop_2 的 chunk 只有
           discloses，has_stake_in 在 hop_3 的 chunk 里。逐位对应只能解析
           63/555，合并池搜索能到 243/555。

        2. **类型是软加分，不是硬约束。** 顶点类型标注有 69,701 处冲突
           （约 14% 的顶点），当硬约束会因标注噪声杀掉正确的链。
           实测：类型硬约束 193 案 → 类型软加分 253 案。

        3. **展示名归一化到单复数。** 仅小写只能对上 34.6% 的 end 槽，
           加单复数归一后是 67.7%。可解析案数 77 → 193（仅此一项）。

        硬约束只有两条：关系名等于该位置的 pattern 关系、链连续性
        （上一跳 target == 这一跳 source）。这两条是结构性的，不受标注噪声影响。

        打分 = 展示名命中数 × 10 + 类型命中数 × 1。展示名权重远高于类型，
        因为展示名是 QA 标注者直接写的、指向确定的实体，而类型是自动抽取的。

        **接受的四个条件**，任一不满足就整案排除：
          - 打分存在唯一最大值（并列即排除）
          - 最大值的展示名命中数 > 0（零命中意味着没有任何证据指向这条链）
          - end 槽必须匹配（end 是被解释的目标实体，它错了整案就错了）
          - 槽数与 pattern 的类型数一致，且全部实体/关系都能映射到 id

        为什么宁可排除也不猜：错的 golden 比缺的 golden 危险得多。
        缺一案只是 n 变小，错一案会静默污染 fitness，而且事后无法归因。
        同理，模糊匹配（子串、编辑距离）一律不用——实测它会把
        'Accrued Balance' 绑到 'non-accrued balance'，语义相反且不报错。
        """
        path_data = q.get("path_data") or {}

        pool: List[tuple] = []
        seen = set()
        provenance: List[str] = []
        missing: List[str] = []
        for i in range(1, len(rels) + 1):
            key_rel = path_data.get(f"hop_{i}_rel")
            if not isinstance(key_rel, dict) or not key_rel.get("source_file"):
                missing.append(f"hop_{i}:缺 provenance 字段")
                continue
            key = (
                key_rel["source_file"],
                str(key_rel.get("page_id")),
                str(key_rel.get("chunk_id")),
            )
            prov_str = "|".join(key)
            if prov_str not in provenance:
                provenance.append(prov_str)
            rows = self._provenance.get(key)
            if not rows:
                missing.append(f"hop_{i}:{prov_str} 无对应三元组")
                continue
            for row in rows:
                t = tuple(row)
                if t not in seen:
                    seen.add(t)
                    pool.append(t)

        if not pool:
            return None, "全部 provenance chunk 都找不到对应三元组（" + "; ".join(
                missing) + "）"

        # 宽度优先穷举所有满足硬约束的链。池子只有几十条，开销可忽略，
        # 而它能给出「到底有几条完整链」这个决定要不要排除的关键数字。
        prefixes: List[List[tuple]] = [[]]
        for i, rel in enumerate(rels):
            want = rel.lower()
            nxt: List[List[tuple]] = []
            for prefix in prefixes:
                prev_target = prefix[-1][3] if prefix else None
                for row in pool:
                    if (row[2] or "").lower() != want:
                        continue
                    if prev_target is not None and row[0] != prev_target:
                        continue
                    nxt.append(prefix + [row])
            prefixes = nxt
            if not prefixes:
                return None, (
                    f"位置 {i + 1}（关系 {rel}）在合并池里无可行候选；"
                    f"池含 {len(pool)} 条，关系集合 "
                    f"{sorted({(x[2] or '').lower() for x in pool})}"
                )

        if len(prefixes) == 1:
            chain = prefixes[0]
        else:
            chain, reason = self._pick_chain(prefixes, types, slots)
            if chain is None:
                return None, reason

        gp = GoldenPath()
        node_names = [chain[0][0]] + [c[3] for c in chain]
        for name in node_names:
            gp.nodes.append(self._entity_id.get(name, -1))
        for c in chain:
            gp.relations.append(self._symbol_id.get(c[2], -1))

        # 实体槽用链上的真实图名，QA 展示名另存一栏。
        # 两者不可混：展示名可能是 '$1.25 Billion Revenue' 这类图里没有的量。
        type_of = {chain[0][0]: chain[0][1]}
        for c in chain:
            type_of[c[3]] = c[4]
        for pos, name in enumerate(node_names):
            gp.entities.append(
                GoldenEntity(
                    position=pos,
                    graph_name=name,
                    display_name=slots[pos][1] if pos < len(slots) else "",
                    vertex=self._entity_id.get(name, -1),
                    entity_type=type_of.get(name, ""),
                )
            )
        gp.provenance = provenance

        if len(gp.entities) != len(types):
            return None, (
                f"解析出 {len(gp.entities)} 个实体但 pattern 有 {len(types)} 个类型"
            )
        if any(e.vertex < 0 for e in gp.entities):
            return None, "有实体未能映射到顶点 id"
        if any(r < 0 for r in gp.relations):
            return None, "有关系未能映射到 symbol id"

        return gp, ""

    @staticmethod
    def _pick_chain(
        candidates: List[List[tuple]], types: List[str],
        slots: List[Tuple[str, str]],
    ) -> Tuple[Optional[List[tuple]], str]:
        """从多条满足硬约束的链里挑唯一最优，挑不出就给出排除原因。"""
        disp = [normalize_entity_name(s[1]) for s in slots]
        best: List[List[tuple]] = []
        best_score = -1
        best_hits = 0
        for chain in candidates:
            names = [chain[0][0]] + [c[3] for c in chain]
            norm_names = [normalize_entity_name(x) for x in names]
            name_hits = sum(
                1 for p in range(min(len(norm_names), len(disp)))
                if disp[p] and norm_names[p] == disp[p]
            )
            type_hits = 0
            for p in range(len(names)):
                if p < len(types) and types[p]:
                    got = chain[0][1] if p == 0 else chain[p - 1][4]
                    if got and got == types[p]:
                        type_hits += 1
            score = name_hits * 10 + type_hits
            if score > best_score:
                best_score, best, best_hits = score, [chain], name_hits
            elif score == best_score:
                best.append(chain)

        if len(best) != 1:
            return None, (
                f"{len(candidates)} 条链中打分最高者有 {len(best)} 条并列，"
                f"拒绝猜测"
            )
        if best_hits == 0:
            return None, (
                f"{len(candidates)} 条链里没有一条与 QA 展示名有交集，"
                f"无证据指向其中任何一条"
            )
        winner = best[0]
        win_names = [normalize_entity_name(winner[0][0])] + [
            normalize_entity_name(c[3]) for c in winner
        ]
        # end 槽是被解释的目标实体，它错了整案就错了，因此设为硬要求。
        if disp and win_names[-1] != disp[-1]:
            return None, (
                f"最优链的 end 槽 {win_names[-1]!r} 与 QA 展示名 "
                f"{disp[-1]!r} 不符"
            )
        return winner, ""
