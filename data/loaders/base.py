"""实例加载的共享接口与注册表。

设计约定（与用户既有偏好一致）：多种数据格式统一到一个模块，定义共享接口，
每种格式实现为衍生类并注册到注册表，核心层通过注册表分派，不写散落的
格式 if/else。各变体产出**同一份 IR**，下游（C++ Kernel）对格式无感知。

为什么 loader 在 Python 侧而不在 C++ 侧：
  1. 数据集特有的脏活（parquet 读取、provenance join、名字归一化、
     槽位变长）用 pyarrow/pandas 几行就能写，C++ 要引 Arrow C++
  2. 加一个新数据集只需新增一个衍生类并注册，C++ 一行不改。
     这直接支撑「换数据集时 Improver 能否写出新引擎」那条要求——
     引擎读的是 IR，不是数据集
  3. IR 是 schema-agnostic 的（全部用 symbol id），因此 C++ 侧永远不会
     学到某个数据集的特例

IR 分两份产物：
  图（全数据集共享，二进制，因为顶点数可达百万级）
    symbols.tsv     id \\t name            所有符号：顶点类型、边标签、属性名
    vertices.bin    <I 每顶点一个 label symbol id
    edges.bin       <3I (src, dst, label_symbol_id)，按 (src,dst,label) 排序
    meta.json       计数、ir_version、graph_version、构建时间与来源

  实例（每案一份 JSON）
    见 Instance IR 的字段说明

两份都带 ir_version，C++ 侧读到不认识的版本必须拒绝而不是猜。
"""

from __future__ import annotations

import abc
from dataclasses import dataclass, field
from typing import Dict, List, Optional

IR_VERSION = 1


@dataclass(frozen=True)
class Stratum:
    """一个分层标签，用于按层切 train/val/test。

    按整层留出比按案随机切更强：held-out 的是从未见过的路径形状，
    而不是同一形状的另一批样本。
    """

    key: str
    value: str


@dataclass
class GoldenEntity:
    """golden 答案里的一个实体槽。

    槽数是**变长**的：2-hop 案 3 槽，3-hop 案 4 槽。position 从 0 开始，
    0 是 start，最后一个是 end。用固定枚举会装不下 3-hop 的 node_2/node_3。
    """

    position: int
    graph_name: str  # 图里的真实实体名（provenance join 得到）
    display_name: str  # QA 的展示名，可能与图名不同，仅供报告
    vertex: int  # 稠密顶点 id；-1 表示未能映射
    entity_type: str


@dataclass
class GoldenPath:
    nodes: List[int] = field(default_factory=list)
    relations: List[int] = field(default_factory=list)
    entities: List[GoldenEntity] = field(default_factory=list)
    provenance: List[str] = field(default_factory=list)


@dataclass
class CaseInstance:
    """一个评测实例的 IR，对应论文 §2 的 I = (G≤t₀, Γ₀, Σ_tr, q, B)。

    golden 与 strata 不属于 I，但随实例一起产出，因为它们由同一次
    loader 运行确定，分开存会让两者的对应关系依赖文件名约定。
    """

    case_id: str

    # --- I 的组成 ---
    observation_anchors: List[int] = field(default_factory=list)
    observation_facts: List[str] = field(default_factory=list)
    goal_condition: int = -1  # symbol id
    question_text: str = ""
    trusted_rules: List[dict] = field(default_factory=list)  # Σ_tr，本版为空
    statistical_rules: List[dict] = field(default_factory=list)
    validated_facts: List[str] = field(default_factory=list)  # Γ₀
    controls_visible: List[int] = field(default_factory=list)
    controls_test: List[int] = field(default_factory=list)
    # 被掩掉的事实标识（论文 §3.3 的 F 及其 provenance 依赖项）。
    # 注意这**不是** E_O 本身：E_O = 全部已验证事实 − masked_facts，
    # 由 C++ 侧计算。命名成 masked_evidence 会被读成「掩码后的证据」，
    # 即 E_O 本身，那正好是反的。
    masked_facts: List[str] = field(default_factory=list)

    # --- golden（仅 harness 侧可见）---
    golden_path: Optional[GoldenPath] = None
    golden_answer_text: str = ""

    # --- 分层 ---
    strata: List[Stratum] = field(default_factory=list)

    # --- 诊断 ---
    # 非空表示这一案被排除，内容说明原因。
    # 排除必须显式计数并落盘：「哪些案被排除」直接影响所有分数的口径，
    # 静默丢弃会让不同实验的数字不可比而无人察觉。
    excluded_reason: str = ""

    def to_json(self) -> dict:
        gp = None
        if self.golden_path is not None:
            gp = {
                "nodes": self.golden_path.nodes,
                "relations": self.golden_path.relations,
                "entities": [
                    {
                        "position": e.position,
                        "graph_name": e.graph_name,
                        "display_name": e.display_name,
                        "vertex": e.vertex,
                        "entity_type": e.entity_type,
                    }
                    for e in self.golden_path.entities
                ],
                "provenance": self.golden_path.provenance,
            }
        return {
            "ir_version": IR_VERSION,
            "case_id": self.case_id,
            "observation": {
                "anchors": self.observation_anchors,
                "facts": self.observation_facts,
                "goal_condition": self.goal_condition,
            },
            "question_text": self.question_text,
            "trusted_rules": self.trusted_rules,
            "statistical_rules": self.statistical_rules,
            "validated_facts": self.validated_facts,
            "controls_visible": self.controls_visible,
            "controls_test": self.controls_test,
            "masked_facts": self.masked_facts,
            "golden_path": gp,
            "golden_answer_text": self.golden_answer_text,
            "strata": [{"key": s.key, "value": s.value} for s in self.strata],
            "excluded_reason": self.excluded_reason,
        }


class InstanceLoader(abc.ABC):
    """一种数据格式的加载器。每个变体衍生本类并注册一次。"""

    @property
    @abc.abstractmethod
    def format_name(self) -> str:
        """注册表用的格式名。"""

    @abc.abstractmethod
    def build_graph(self, root: str, out_dir: str) -> dict:
        """构图并写出图 IR，返回 meta 字典。

        这一步可能很重（全量扫描），因此与逐案加载分开，
        让调用方能只跑一次构图、之后反复加载实例。
        """

    @abc.abstractmethod
    def list_cases(self, root: str) -> List[str]:
        """枚举全部 case id，供 split 划分使用。"""

    @abc.abstractmethod
    def load_case(self, root: str, case_id: str) -> CaseInstance:
        """加载单个实例。失败时返回 excluded_reason 非空的实例，
        而不是抛异常：排除是可预期的正常结果，必须被计数而不是中断整批。"""

    @abc.abstractmethod
    def strata_of(self, case_id: str) -> List[Stratum]:
        """该 case 的分层标签。"""


class LoaderRegistry:
    """格式名 → loader 实例。

    找不到时返回 None 而不做猜测式 fallback：猜错格式会让 golden 与实例
    错配，产生无法归因的假 fitness。
    """

    def __init__(self) -> None:
        self._loaders: Dict[str, InstanceLoader] = {}

    def register(self, loader: InstanceLoader) -> None:
        name = loader.format_name
        if name in self._loaders:
            raise ValueError(f"格式 {name} 已注册，重复注册会静默覆盖")
        self._loaders[name] = loader

    def find(self, name: str) -> Optional[InstanceLoader]:
        return self._loaders.get(name)

    def format_names(self) -> List[str]:
        return sorted(self._loaders)


# 全局注册表。加新数据格式只需衍生 InstanceLoader 并 register 一次，
# 核心层（C++ Kernel 与本模块的调用方）都不需要改。
REGISTRY = LoaderRegistry()
