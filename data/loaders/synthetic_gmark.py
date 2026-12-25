#!/usr/bin/env python3
"""合成 gMark 风味图生成器：planted GARs + validated controls + gaps。

## 为什么需要它（architecture.md §9.1 / 后果二）

FinReflectKG-MultiHop **没有任何 validated negative controls**（它的 loader 里
`controls_visible = controls_test = []` 是写死的，cases.tsv 里一条 `CTRL_VIS`
记录都没有）。于是 `d_ctrl` 恒为 unknown → `Q_s` 恒为 unknown → 论文的质量机制
在这个数据集上**空转**：`ValidateInstance` 直接拒绝「`use_quality` 为真且
controls 为空」的组合，所以 9 代演化全程 `use_quality = false`，内部度量轴
一次都没被算过。

本模块补上这条轴。它是**演化期主战场**（§9.1）：合成图能 plant GAR 与对照，
于是内部度量可算、信号稠密、规模与难度可控、可无限生成；FinReflectKG 退回到
它该在的位置——留出与最终验收。

## 不是 gMark 的复刻

gMark（Bagan et al., TKDE 2017）是 schema 驱动的图与查询生成器，完整复刻是
研究级工作量，而本项目只需要它的一个子集：**schema 驱动 + 可控度数分布 +
可 plant 规则与对照**。论文 Table 2 里合成图那行的规模全是 `XX` 占位符
（匿名投稿草稿），所以规模与难度分布由 `config.json` 显式声明——那份配置
属于 **Instance 声明**，Improver 与 Solver 都不可写（architecture.md §3：
让 Improver 写它等于让考生出考卷）。

## 论文规格（§Controlled explanation workloads，逐条对应）

> We plant trusted and statistical GARs in synthetic graphs and execute them to
> obtain reference chains and terminal observations.

本项目 Σ_tr = ∅（architecture.md §9），故只 plant **statistical** GARs。
「execute them」= 按 plant 时选定的顶点链直接读出 reference chain，不需要跑
chase：链是构造出来的，真值已知。

> We also remove leaf facts to create gaps and plant non-derivable observations.

gap = 掩掉 reference chain 依赖的某个叶事实，但**保留一条不依赖它的替代链**，
于是这一案仍可解、只是必须换路（这正是 `accept_valid_alternatives` 与 repair
要测的）。non-derivable = 掩掉**所有**链依赖的叶事实，此时正确行为是「不产出
认证链」。后者当前**不进可评分集**（`golden_path` 置空 → 被排除），因为
「正确弃答」还没有对应的评分语义；这批案照生成、照落盘、用 stratum 标出，
但不参与打分——把这件事写明，好过伪造一个分数。

> For each observation, we construct six kinds of candidates: (a)–(f)

六类候选池（component labels + pairwise preferences）是**质量度量的评测靶**，
不是图生成的一部分：它需要「对同一个 observation 给出六个候选解释并标注偏好」。
那属于第二批（连同 `kControl`/`kRival` objection）。本批只做到 d_ctrl 可算。

## 对照（A⁻）的构造：为什么这样才算 validated

`d_ctrl = 1 − m_N`，m_N = 「以 u 为根重算时 antecedent 至少有一个满足匹配」的
负控制占比（metric.h）。论文强调 **“A missing target label alone does not make
an object a negative control”**——光缺目标标签不算。合成图上我们能给出比
「缺标签」强得多的保证：GAR 是我们 plant 的，因此**哪些顶点是目标可派生的
完全已知**。这里取

    control(u) ⟺ u 的类型与 anchor 相同，且不存在任何以 u 为终点、
                  标签等于该案 goal_condition 的**已 plant 目标事实**

并在生成结束时**逐案逐控制重新验证一遍**（`_verify_controls`），不通过就抛错。
同时为了让 d_ctrl **有区分度**（不是恒等于 1），对照取自背景图里结构正常的
顶点——它们有各种标签的出入边，所以泛化规则的 antecedent 会在其中一部分上
匹配到，d_ctrl 才测得出「这条规则是不是太泛」。

## 确定性

全部随机性走**同一个** `random.Random(seed)`，且生成顺序固定。同 seed 必须产出
逐字节相同的图与案例（`test_loaders.py` 有断言）。这不是洁癖：本项目的全部
结论都建立在「同一份代码重跑得到同一个数」上，一个不确定的基准会让所有
代际比较失去意义。
"""

from __future__ import annotations

import json
import os
import random
import struct
from dataclasses import dataclass, field, fields
from typing import Dict, List, Optional, Sequence, Set, Tuple

from .base import (
    IR_VERSION,
    CaseInstance,
    GoldenEntity,
    GoldenPath,
    InstanceLoader,
    Stratum,
)

FORMAT_NAME = "synthetic-gmark"


# ---------------------------------------------------------------------------
# 配置
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class VertexTypeSpec:
    name: str
    weight: float  # 顶点类型的占比权重


@dataclass(frozen=True)
class EdgeLabelSpec:
    name: str
    src_type: str
    dst_type: str
    mean_degree: float  # 每个 src 顶点平均出边数


@dataclass(frozen=True)
class SyntheticConfig:
    """合成工作负载的 Instance 声明。

    这份配置由人写、入库、**Improver 与 Solver 都不可写**：它决定 plant 什么
    规则、什么算对照、难度多大，等价于「考卷」，让演化侧能写它就等于让它
    自己出卷（architecture.md §3 对 Σ_tr / validators 的同一论证）。
    """

    seed: int = 20261225
    n_vertices: int = 4000
    vertex_types: Tuple[VertexTypeSpec, ...] = (
        VertexTypeSpec("entity", 0.55),
        VertexTypeSpec("event", 0.25),
        VertexTypeSpec("document", 0.20),
    )
    edge_labels: Tuple[EdgeLabelSpec, ...] = (
        EdgeLabelSpec("mentions", "document", "entity", 3.0),
        EdgeLabelSpec("involves", "event", "entity", 2.5),
        EdgeLabelSpec("causes", "event", "event", 1.5),
        EdgeLabelSpec("part_of", "entity", "entity", 2.0),
        EdgeLabelSpec("records", "document", "event", 2.0),
        EdgeLabelSpec("discloses", "entity", "event", 1.2),
    )
    # 重尾指数：0 = 均匀，越大越集中（产生 hub）。
    # **刻意不为 0**：hub 是真实图的特征，也正是第 8 代延伸 Ground 爆预算的
    # 成因（单个顶点 10 万条出边）。一个没有 hub 的合成图会把那类失败模式
    # 整个藏起来，于是「在合成图上通过」失去意义。
    hub_exponent: float = 1.6

    n_rules: int = 12  # plant 多少条 statistical GAR
    depths: Tuple[int, ...] = (1, 2)  # 每条规则的 antecedent 数（1 → 2 跳路径）
    n_cases: int = 120
    alternatives: int = 2  # 每案 plant 几条等价链（含 reference 本身）
    gap_fraction: float = 0.25  # 多少比例的案掩掉 reference 依赖的叶事实
    non_derivable_fraction: float = 0.10  # 多少比例掩掉全部链的叶事实

    controls_visible: int = 24  # A⁻_vis
    controls_test: int = 24  # A⁻_test，与 vis 不相交

    @staticmethod
    def from_json(path: str) -> "SyntheticConfig":
        with open(path, encoding="utf-8") as f:
            raw = json.load(f)
        vt = tuple(VertexTypeSpec(**d) for d in raw.get("vertex_types", []))
        el = tuple(EdgeLabelSpec(**d) for d in raw.get("edge_labels", []))
        # 下划线开头的键是注释（JSON 没有注释语法）。
        known = {f.name for f in fields(SyntheticConfig)}
        kw = {k: v for k, v in raw.items()
              if not k.startswith("_") and k not in ("vertex_types", "edge_labels")}
        # 未知键**必须报错**，不能忽略：拼错的旋钮会静默用默认值，
        # 于是「以为改了难度」而实际没改，两批数据的分数变得不可比却无人察觉。
        unknown = sorted(set(kw) - (known - {"vertex_types", "edge_labels"}))
        if unknown:
            raise ValueError(
                f"{path} 含未知配置键 {unknown}；已知键：{sorted(known)}。"
                "拼错的旋钮会静默退回默认值，所以这里拒绝而不是忽略。")
        if raw.get("vertex_types"):
            kw["vertex_types"] = vt
        if raw.get("edge_labels"):
            kw["edge_labels"] = el
        return SyntheticConfig(**kw)


# ---------------------------------------------------------------------------
# 生成器
# ---------------------------------------------------------------------------


@dataclass
class _PlantedChain:
    """一条 plant 出来的链：顶点序列 + 标签序列。

    nodes 有 len(relations)+1 个。head（目标事实）是最后一条边，
    antecedents 是前面的边——与 FinReflectKG 的口径一致
    （anchor = 路径末点，goal_condition = 末跳标签）。
    """

    nodes: List[int] = field(default_factory=list)
    relations: List[int] = field(default_factory=list)  # symbol id
    rule_id: str = ""

    @property
    def head_fact(self) -> str:
        return f"e({self.nodes[-2]},{self.relations[-1]},{self.nodes[-1]})"

    @property
    def leaf_facts(self) -> List[str]:
        """antecedent 边的事实标识（reference chain 依赖的叶前提）。"""
        return [f"e({self.nodes[i]},{self.relations[i]},{self.nodes[i + 1]})"
                for i in range(len(self.relations) - 1)]


class SyntheticGMarkLoader(InstanceLoader):
    """合成 gMark 工作负载。format_name = ``synthetic-gmark``。"""

    def __init__(self, cfg: Optional[SyntheticConfig] = None) -> None:
        self.cfg = cfg or SyntheticConfig()
        # symbol 表：名字 → id。顶点类型与边标签共用一张表（IR 就是这样）。
        self._sym: Dict[str, int] = {}
        self._vertex_type: List[int] = []  # 下标 = VertexId，值 = 类型 symbol id
        self._vertex_type_name: List[str] = []
        self._edges: Set[Tuple[int, int, int]] = set()
        # 案 id → (chains, gap 信息)。build_graph 时一次算完，load_case 只读。
        self._cases: Dict[str, dict] = {}
        self._built = False
        # plant 出来的目标事实：(goal_label, 终点顶点) 集合，用于对照校验。
        self._planted_goals: Set[Tuple[int, int]] = set()

    # --- InstanceLoader 接口 -------------------------------------------

    @property
    def format_name(self) -> str:
        return FORMAT_NAME

    def build_graph(self, root: str, out_dir: str) -> dict:
        """生成图 + 案例，写出图 IR。root 是含 config.json 的目录（可空）。"""
        cfg_path = os.path.join(root, "config.json") if root else ""
        if cfg_path and os.path.exists(cfg_path):
            self.cfg = SyntheticConfig.from_json(cfg_path)
        self._generate()
        os.makedirs(out_dir, exist_ok=True)
        self._write_graph_ir(out_dir)
        return self.meta()

    def list_cases(self, root: str) -> List[str]:
        if not self._built:
            self._generate()
        return sorted(self._cases, key=lambda c: (len(c), c))

    def strata_of(self, case_id: str) -> List[Stratum]:
        info = self._cases.get(case_id)
        if info is None:
            return []
        return list(info["strata"])

    def load_case(self, root: str, case_id: str) -> CaseInstance:
        if not self._built:
            return CaseInstance(case_id=case_id,
                                excluded_reason="尚未调用 build_graph")
        info = self._cases.get(case_id)
        if info is None:
            return CaseInstance(case_id=case_id,
                                excluded_reason=f"case_id {case_id} 不存在")
        return info["instance"]

    # --- 生成 -----------------------------------------------------------

    def _sid(self, name: str) -> int:
        if name not in self._sym:
            self._sym[name] = len(self._sym)
        return self._sym[name]

    def _generate(self) -> None:
        cfg = self.cfg
        rng = random.Random(cfg.seed)
        self._sym = {}
        self._edges = set()
        self._planted_goals = set()
        self._cases = {}

        # 符号表：先顶点类型再边标签，顺序固定（决定 symbol id，故必须固定）。
        for vt in cfg.vertex_types:
            self._sid(vt.name)
        for el in cfg.edge_labels:
            self._sid(el.name)
        type_of = {vt.name: self._sid(vt.name) for vt in cfg.vertex_types}

        # 顶点：按权重分配类型。
        names = [vt.name for vt in cfg.vertex_types]
        weights = [vt.weight for vt in cfg.vertex_types]
        self._vertex_type = []
        self._vertex_type_name = []
        for _ in range(cfg.n_vertices):
            t = rng.choices(names, weights=weights, k=1)[0]
            self._vertex_type.append(type_of[t])
            self._vertex_type_name.append(t)
        by_type: Dict[str, List[int]] = {n: [] for n in names}
        for v, t in enumerate(self._vertex_type_name):
            by_type[t].append(v)

        # 背景边：重尾。用「按已有度数的偏好附加」造 hub——
        # 直接对 Zipf 权重采样也可以，但偏好附加更贴近真实图的度分布成因，
        # 且不需要预先算权重表。
        for el in cfg.edge_labels:
            srcs, dsts = by_type[el.src_type], by_type[el.dst_type]
            if not srcs or not dsts:
                continue
            n_edges = int(len(srcs) * el.mean_degree)
            deg: Dict[int, int] = {v: 0 for v in srcs}
            for _ in range(n_edges):
                # 权重 = (度数+1)^hub_exponent：指数 0 退化成均匀采样。
                w = [(deg[v] + 1) ** cfg.hub_exponent for v in srcs]
                s = rng.choices(srcs, weights=w, k=1)[0]
                d = rng.choice(dsts)
                self._edges.add((s, self._sid(el.name), d))
                deg[s] += 1

        self._plant_rules(rng, by_type)
        self._build_cases(rng)
        self._verify()
        self._built = True

    def _plant_rules(self, rng: random.Random,
                     by_type: Dict[str, List[int]]) -> None:
        """plant statistical GARs：选顶点链、补齐所需边、记录目标事实。

        标签链必须**类型自洽**：相邻两条边要满足
        ``前一条.dst_type == 后一条.src_type``，因为中间那个顶点同时是
        前一条的终点与后一条的起点。不自洽的链在 Kernel 的 TypeOk 下
        永远匹配不上，于是 plant 的规则认证不出来——而图上边确实加了、
        golden 路径也确实存在，看起来一切正常，只有分数会莫名其妙地低。
        所以这里从 head **反向**按相容性构造，而不是随机凑标签。
        """
        cfg = self.cfg
        labels = list(cfg.edge_labels)
        # prev[l] = 可以紧接在 l 之前的标签（其 dst_type 等于 l 的 src_type）
        prev: Dict[str, List[EdgeLabelSpec]] = {
            l.name: [p for p in labels if p.dst_type == l.src_type]
            for l in labels
        }
        self._rules = []
        # 被跳过的 head 要**记下来并报出去**：配置写了 n_rules=12 而实际只
        # plant 出 6 条，若静默发生，难度旋钮就等于没拧，而没有任何一处报错。
        self._rules_skipped: List[str] = []
        for ri in range(cfg.n_rules):
            depth = cfg.depths[ri % len(cfg.depths)]
            head = labels[ri % len(labels)]
            # 反向走 depth 步取 antecedent；走不通就逐步缩短，
            # 缩到 0 仍不行则跳过这个 head（宁少一条规则，不要一条假规则）。
            chain: List[EdgeLabelSpec] = [head]
            cur = head
            ok = True
            for _ in range(depth):
                cands = prev[cur.name]
                if not cands:
                    ok = False
                    break
                nxt = rng.choice(cands)
                chain.append(nxt)
                cur = nxt
            if not ok:
                self._rules_skipped.append(
                    f"gar_{ri}(head={head.name}): 没有 dst_type=="
                    f"{head.src_type} 的标签可作前驱")
                continue
            chain.reverse()  # 变成 antecedent... + head 的正向顺序
            nodes = self._pick_typed_chain(rng, by_type, chain)
            if nodes is None:
                self._rules_skipped.append(
                    f"gar_{ri}(head={head.name}): 选不出类型相容且不重复的顶点链")
                continue
            for i, lab in enumerate(chain):
                self._edges.add((nodes[i], self._sid(lab.name), nodes[i + 1]))
            self._planted_goals.add((self._sid(head.name), nodes[-1]))
            self._rules.append({
                "rule_id": f"gar_{ri}",
                "head": head.name,
                "antecedents": [c.name for c in chain[:-1]],
                "chain_labels": [c.name for c in chain],
                "nodes": nodes,
            })

    def _pick_typed_chain(
            self, rng: random.Random, by_type: Dict[str, List[int]],
            chain_labels: Sequence[EdgeLabelSpec]) -> Optional[List[int]]:
        """按标签序列选一条类型相容、顶点不重复的链。"""
        for _ in range(60):
            nodes: List[int] = []
            ok = True
            cur_type = chain_labels[0].src_type
            pool = by_type.get(cur_type) or []
            if not pool:
                return None
            v = rng.choice(pool)
            nodes.append(v)
            for lab in chain_labels:
                nxt_pool = by_type.get(lab.dst_type) or []
                if not nxt_pool:
                    ok = False
                    break
                for _try in range(12):
                    cand = rng.choice(nxt_pool)
                    if cand not in nodes:
                        nodes.append(cand)
                        break
                else:
                    ok = False
                    break
            if ok and len(nodes) == len(chain_labels) + 1:
                return nodes
        return None

    def _build_cases(self, rng: random.Random) -> None:
        """把 plant 出的链组装成案例：目标事实、anchor、对照、gap。"""
        cfg = self.cfg
        if not self._rules:
            raise RuntimeError("没有 plant 出任何规则：schema 类型不相容？")

        # 对照候选池：与 anchor 同类型、且不是任何 plant 目标的终点。
        for ci in range(cfg.n_cases):
            rule = self._rules[ci % len(self._rules)]
            goal_sym = self._sid(rule["head"])
            ref = _PlantedChain(nodes=list(rule["nodes"]),
                               relations=[self._sid(x)
                                          for x in rule["chain_labels"]],
                               rule_id=rule["rule_id"])
            anchor = ref.nodes[-1]
            anchor_type = self._vertex_type_name[anchor]

            # 替代链：同 (goal, anchor)、不同中间实体。
            alts = [ref]
            for _k in range(max(0, cfg.alternatives - 1)):
                alt_nodes = self._alternative_chain(rng, rule, anchor)
                if alt_nodes is None:
                    continue
                for i, lab in enumerate(rule["chain_labels"]):
                    self._edges.add((alt_nodes[i], self._sid(lab),
                                     alt_nodes[i + 1]))
                alts.append(_PlantedChain(
                    nodes=alt_nodes,
                    relations=[self._sid(x) for x in rule["chain_labels"]],
                    rule_id=rule["rule_id"]))

            controls = self._pick_controls(rng, anchor_type, goal_sym, anchor)
            inst, strata, gap_kind = self._assemble_case(
                f"c{ci:04d}", ref, alts, anchor, goal_sym, controls, rng)
            self._cases[inst.case_id] = {
                "instance": inst, "strata": strata, "gap": gap_kind,
                "reference": ref, "alternatives": alts,
            }

    def _alternative_chain(self, rng: random.Random, rule: dict,
                           anchor: int) -> Optional[List[int]]:
        """为同一 (goal, anchor) 造一条中间实体不同的链。"""
        labels = rule["chain_labels"]
        by_type: Dict[str, List[int]] = {}
        for v, t in enumerate(self._vertex_type_name):
            by_type.setdefault(t, []).append(v)
        for _ in range(40):
            nodes: Optional[List[int]] = self._pick_typed_chain(
                rng, by_type, [self._label_spec(n) for n in labels])
            if nodes is None:
                return None
            # 终点必须是同一个 anchor，否则就不是「同一 (goal, anchor) 的替代解释」
            # 而是另一案。anchor 的类型必须与 head 的 dst 类型相容，否则换终点
            # 会让 TypeOk 判不过、这条替代链在 Kernel 眼里根本不存在。
            if self._vertex_type_name[anchor] != self._dst_type_of(labels[-1]):
                return None
            nodes[-1] = anchor
            if len(set(nodes)) != len(nodes):
                continue
            return nodes
        return None

    def _label_spec(self, name: str) -> EdgeLabelSpec:
        for el in self.cfg.edge_labels:
            if el.name == name:
                return el
        raise KeyError(name)

    def _dst_type_of(self, label_name: str) -> str:
        return self._label_spec(label_name).dst_type

    def _pick_controls(self, rng: random.Random, anchor_type: str,
                       goal_sym: int, anchor: int) -> Tuple[List[int], List[int]]:
        """选两组不相交的 validated 负控制。

        判据（比「缺目标标签」强）：与 anchor 同类型，且不存在任何以它为终点、
        标签为 goal_sym 的**已 plant 目标事实**。生成结束时 _verify_controls
        会逐案重查一遍。
        """
        need = self.cfg.controls_visible + self.cfg.controls_test
        pool = [v for v, t in enumerate(self._vertex_type_name)
                if t == anchor_type and v != anchor
                and (goal_sym, v) not in self._planted_goals]
        if len(pool) < need:
            # 不够就有多少给多少，但**必须两组都非空**：
            # use_quality 为真而 controls_visible 为空会被 ValidateInstance 拒。
            rng.shuffle(pool)
        else:
            pool = rng.sample(pool, need)
        half = max(1, len(pool) // 2)
        return pool[:half], pool[half:]

    def _assemble_case(self, case_id: str, ref: _PlantedChain,
                       alts: List[_PlantedChain], anchor: int, goal_sym: int,
                       controls: Tuple[List[int], List[int]],
                       rng: random.Random
                       ) -> Tuple[CaseInstance, List[Stratum], str]:
        cfg = self.cfg
        vis, test = controls
        goal_fact = ref.head_fact
        masked = [goal_fact]  # 目标事实必须掩掉，否则「用结论解释结论」
        gap_kind = "none"

        # gap：掩掉 reference 依赖的叶事实，但保留一条不依赖它的替代链。
        # non-derivable：掩掉所有链依赖的叶事实。
        roll = rng.random()
        if roll < cfg.non_derivable_fraction:
            gap_kind = "non_derivable"
            for ch in alts:
                masked.extend(ch.leaf_facts)
        elif roll < cfg.non_derivable_fraction + cfg.gap_fraction:
            if ref.leaf_facts and len(alts) > 1:
                blocked = ref.leaf_facts[0]
                # 只掩那些「reference 需要、且至少一条替代链不需要」的叶事实，
                # 否则这一案会变成不可解而不是有 gap。
                if any(blocked not in a.leaf_facts for a in alts[1:]):
                    masked.append(blocked)
                    gap_kind = "gap"

        masked = sorted(set(masked))
        gp = GoldenPath(
            nodes=list(ref.nodes),
            relations=list(ref.relations),
            entities=[
                GoldenEntity(position=i,
                             graph_name=f"v{v}",
                             display_name=f"v{v}",
                             vertex=v,
                             entity_type=self._vertex_type_name[v])
                for i, v in enumerate(ref.nodes)
            ],
            provenance=[f"planted:{ref.rule_id}"],
        )
        inst = CaseInstance(
            case_id=case_id,
            observation_anchors=[anchor],
            observation_facts=[goal_fact],
            goal_condition=goal_sym,
            question_text=(f"为什么 {self._sym_name(goal_sym)} 对 v{anchor} 成立？"),
            trusted_rules=[],  # Σ_tr = ∅（architecture.md §9）
            statistical_rules=[{"rule_id": ref.rule_id}],
            validated_facts=[goal_fact],
            controls_visible=list(vis),
            controls_test=list(test),
            masked_facts=masked,
            golden_path=None if gap_kind == "non_derivable" else gp,
            golden_answer_text=("" if gap_kind == "non_derivable"
                                else f"{ref.rule_id}: "
                                     + " -> ".join(f"v{v}" for v in ref.nodes)),
            strata=[
                Stratum("depth", str(len(ref.relations))),
                Stratum("alternatives", str(len(alts))),
                Stratum("gap", gap_kind),
                Stratum("goal", self._sym_name(goal_sym)),
            ],
            excluded_reason=("non-derivable：所有链的叶事实都被掩掉，正确行为是"
                             "不产出认证链；当前无「正确弃答」的评分语义，故不进"
                             "可评分集" if gap_kind == "non_derivable" else ""),
        )
        return inst, list(inst.strata), gap_kind

    def _sym_name(self, sid: int) -> str:
        for name, i in self._sym.items():
            if i == sid:
                return name
        return f"#{sid}"

    # --- 自校验：一个静默错误的基准比没有基准更糟 ------------------------

    def _verify(self) -> None:
        """生成结束时逐条核对不变量，任何一条不成立就抛错。

        为什么在这里抛错而不是打个警告：这份数据要当**演化期的评分依据**，
        一个静默错误的基准会让之后每一代的分数都不可比，而没有任何一处报错。
        """
        cfg = self.cfg
        if not self._edges:
            raise RuntimeError("生成了 0 条边")
        if not self._rules:
            raise RuntimeError("没有 plant 出任何规则：schema 里没有任何"
                               "类型相容的标签链？检查 edge_labels 的 "
                               "src_type/dst_type 是否能首尾相接")
        # 0) plant 的规则必须类型自洽，且链上每个顶点的类型与标签要求一致。
        #    不自洽的链在 Kernel 的 TypeOk 下永远匹配不上，而图上边确实加了、
        #    golden 路径确实存在——一切看起来正常，只有分数莫名其妙地低。
        for rule in self._rules:
            specs = [self._label_spec(x) for x in rule["chain_labels"]]
            for a, b in zip(specs, specs[1:]):
                if a.dst_type != b.src_type:
                    raise RuntimeError(
                        f"{rule['rule_id']}: 标签链类型不自洽 "
                        f"{a.name}(→{a.dst_type}) 接 {b.name}({b.src_type}→)")
            nodes = rule["nodes"]
            if self._vertex_type_name[nodes[0]] != specs[0].src_type:
                raise RuntimeError(f"{rule['rule_id']}: 起点类型不符")
            for i, sp in enumerate(specs):
                if self._vertex_type_name[nodes[i + 1]] != sp.dst_type:
                    raise RuntimeError(
                        f"{rule['rule_id']}: 第 {i} 条边 {sp.name} 的终点 "
                        f"v{nodes[i + 1]} 类型不符")
        for cid, info in self._cases.items():
            inst: CaseInstance = info["instance"]
            ref: _PlantedChain = info["reference"]
            # 1) 两组对照不相交（ValidateInstance 也会查，但那里是运行期，
            #    这里要在数据落盘前就拦住）
            overlap = set(inst.controls_visible) & set(inst.controls_test)
            if overlap:
                raise RuntimeError(f"{cid}: controls 相交 {sorted(overlap)[:5]}")
            # 2) use_quality 要能用 → 可见对照必须非空（除非该案被排除）
            if not inst.excluded_reason and not inst.controls_visible:
                raise RuntimeError(f"{cid}: controls_visible 为空，"
                                   "use_quality 无法打开")
            # 3) 对照确实不是 plant 出来的目标终点
            goal = inst.goal_condition
            for u in list(inst.controls_visible) + list(inst.controls_test):
                if (goal, u) in self._planted_goals:
                    raise RuntimeError(f"{cid}: 控制 {u} 其实是目标终点")
                if self._vertex_type_name[u] != \
                        self._vertex_type_name[inst.observation_anchors[0]]:
                    raise RuntimeError(f"{cid}: 控制 {u} 与 anchor 类型不同")
            # 4) golden 路径的每条边都真的在图里
            if inst.golden_path is not None:
                gp = inst.golden_path
                for i, rel in enumerate(gp.relations):
                    e = (gp.nodes[i], rel, gp.nodes[i + 1])
                    if e not in self._edges:
                        raise RuntimeError(f"{cid}: golden 边 {e} 不在图里")
                # 路径长度自洽：nodes = relations + 1
                if len(gp.nodes) != len(gp.relations) + 1:
                    raise RuntimeError(f"{cid}: golden 路径节点/边数不自洽")
            # 5) 掩掉的事实必须真的存在，否则「造 gap」是静默空操作
            for f in inst.masked_facts:
                s, lab, d = _parse_fact(f)
                if (s, lab, d) not in self._edges:
                    raise RuntimeError(f"{cid}: 掩掉的事实 {f} 不在图里")
            # 6) gap 案必须仍可解：至少一条替代链的叶事实没被掩掉
            if info["gap"] == "gap":
                m = set(inst.masked_facts)
                if not any(set(a.leaf_facts) - m for a in info["alternatives"]):
                    raise RuntimeError(f"{cid}: gap 案没有任何可用替代链")
            # 7) 目标事实必须被掩掉（否则「用结论解释结论」）
            if ref.head_fact not in inst.masked_facts:
                raise RuntimeError(f"{cid}: 目标事实未被掩掉")
        # 8) 全案级：至少要有 gap 案与非可派生案，否则难度旋钮没生效
        kinds = {info["gap"] for info in self._cases.values()}
        if cfg.gap_fraction > 0 and "gap" not in kinds:
            raise RuntimeError("配置要求 gap 案但一个都没生成")
        if cfg.non_derivable_fraction > 0 and "non_derivable" not in kinds:
            raise RuntimeError("配置要求 non-derivable 案但一个都没生成")

    # --- 落盘 -----------------------------------------------------------

    def meta(self) -> dict:
        n_ctrl_vis = sum(len(i["instance"].controls_visible)
                         for i in self._cases.values())
        planted = len(getattr(self, "_rules", []))
        skipped = list(getattr(self, "_rules_skipped", []))
        return {
            "ir_version": IR_VERSION,
            "format": FORMAT_NAME,
            "seed": self.cfg.seed,
            "num_vertices": len(self._vertex_type),
            "num_edges": len(self._edges),
            "num_symbols": len(self._sym),
            # 请求数与实际数**都要报**：配置写 n_rules=12 而只 plant 出 6 条时，
            # 难度旋钮等于没拧，静默发生就不会有人发现。
            "num_rules_requested": self.cfg.n_rules,
            "num_rules_planted": planted,
            "num_rules_skipped": len(skipped),
            "rules_skipped": skipped,
            "num_cases": len(self._cases),
            "num_cases_scorable": sum(
                1 for i in self._cases.values()
                if not i["instance"].excluded_reason),
            "controls_visible_total": n_ctrl_vis,
            "hub_exponent": self.cfg.hub_exponent,
        }

    def _write_graph_ir(self, out_dir: str) -> None:
        """写出与 FinReflectKG **逐字段同格式**的图 IR。

        格式必须一致，否则 C++ 侧 LoadGraphIr 要么拒绝、要么读出一堆看起来
        合法的垃圾数字（宽度和端序不匹配时正是后者）。
        """
        with open(os.path.join(out_dir, "symbols.tsv"), "w",
                  encoding="utf-8") as f:
            for name, i in sorted(self._sym.items(), key=lambda kv: kv[1]):
                f.write(f"{i}\t{name}\n")

        with open(os.path.join(out_dir, "entities.tsv"), "w",
                  encoding="utf-8") as f:
            for v, t in enumerate(self._vertex_type_name):
                f.write(f"{v}\tv{v}\t{t}\n")

        n = len(self._vertex_type)
        with open(os.path.join(out_dir, "vertices.bin"), "wb") as f:
            f.write(struct.pack(f"<{n}I", *self._vertex_type))

        # edges.bin 必须按 (src,dst,label) 排序——format.txt 声明了这一点，
        # C++ 侧的二分/归并依赖它。
        ordered = sorted((s, d, l) for (s, l, d) in self._edges)
        with open(os.path.join(out_dir, "edges.bin"), "wb") as f:
            for s, d, l in ordered:
                f.write(struct.pack("<3I", s, d, l))

        with open(os.path.join(out_dir, "format.txt"), "w",
                  encoding="utf-8") as f:
            f.write(f"ir_version {IR_VERSION}\n")
            f.write("vertex_label_width 4\n")
            f.write("edge_record_width 12\n")
            f.write("edge_field_order src dst label\n")
            f.write("byte_order little\n")
            f.write("edge_sort_order src dst label\n")

        with open(os.path.join(out_dir, "meta.json"), "w",
                  encoding="utf-8") as f:
            json.dump(self.meta(), f, ensure_ascii=False, indent=2)

    # --- guidance 缓存：planted GARs 是 Solver 拿到规则的通道 -------------

    def write_guidance(self, path: str) -> int:
        """把 plant 的 GAR 写成 guidance 缓存 TSV，返回模板数。

        为什么规则走 guidance 而不是 cases.tsv：`CaseInstance.statistical_rules`
        字段存在但 `write_case_ir_tsv` **不写它**（案例 IR 的记录类型里没有
        RULE），而 Solver 取规则的唯一通道是 `RequestGuidance`。把 planted GAR
        写进案例 IR 会变成一份永远读不到的死数据。

        变量类型**照实填**（不像离线基线那样留空当通配）：合成图的 schema 是
        我们定的，类型精确已知。留空会让 TypeOk 恒真，于是「类型过滤」这条
        能力在合成图上永远测不到——而它在 FinReflectKG 上也一直是空的
        （探针 template_var_types_unconstrained）。
        """
        lines = ["# guidance cache，由 data/loaders/synthetic_gmark.py 生成",
                 # 必须用 TAB 分隔：C++ 侧按 '\t' 切列，写成空格的 "VERSION 1"
                 # 会被当成单个字段、匹配不上 "VERSION"，于是报
                 # 「VERSION 必须是第一条数据行」——错误信息指向行号而不指向
                 # 分隔符，很难看出真因（实测踩过）。
                 "VERSION\t1"]
        n = 0
        for rule in getattr(self, "_rules", []):
            tid = rule["rule_id"]
            chain = [self._label_spec(x) for x in rule["chain_labels"]]
            nvars = len(chain) + 1
            last = len(chain) - 1
            # TEMPLATE 第 4 列是 root_var，约定为 **head 的 src 变量下标**
            # （FinReflectKG 的离线基线里 head 是 (x0,x1)、root_var=0 即此意）。
            # 这里 head 是 (x_last, x_{last+1})，所以 root_var = last。
            # 填错会让 Solver 把根绑到错误变量上：Ground 仍能跑（不报错），
            # 但枚举不到任何与观测一致的 grounding，于是每案 chains=0、
            # 分数全 0——看起来像「基准无解」，实际是模板写错了。
            lines.append(f"TEMPLATE\t{tid}\t{rule['head']}\t{last}\tproposed")
            for i in range(nvars):
                # 第 i 个变量的类型：i=0 取首条边的 src_type，
                # 其余取第 i-1 条边的 dst_type。
                t = chain[0].src_type if i == 0 else chain[i - 1].dst_type
                lines.append(f"VAR\t{tid}\t{i}\tx{i}\t{t}")
            for k in range(len(chain) - 1):
                # ATOM 是固定 10 列：type, tid, negated, kind, var_x, var_y,
                # name_a, name_b, constant, op。边原子只用 name_a（标签），
                # 后三列留空——但**空列的 tab 必须写出来**，少一个就报
                # 「ATOM 需要 10 列，实得 7」，而错误信息不会告诉你是哪几列缺。
                lines.append(f"ATOM\t{tid}\t0\tedge\t{k}\t{k + 1}\t"
                             f"{chain[k].name}\t\t\t")
            lines.append(f"HEAD\t{tid}\tedge\t{last}\t{last + 1}\t"
                         f"{rule['head']}")
            n += 1
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        return n


def _parse_fact(text: str) -> Tuple[int, int, int]:
    """解析 ``e(src,label,dst)``。与 language.h 的 EdgeFactId 成对。"""
    body = text[2:-1]
    a, b, c = body.split(",")
    return int(a), int(b), int(c)
