// 版本化图 G≤t₀ 的 CPU 存储与查询。
//
// 对应论文 §2 的 G = (V, E, L, FA)：V 顶点、E 有向边、L 标签映射、
// FA 属性映射。本类是 Kernel 的一部分（frozen），Solver 只能通过
// MatchQuery 间接使用它，拿不到 Graph 句柄。
//
// 为什么属性用列式而不是每个顶点挂一个 map：
//   1. MatrixGraph 的 GARAttrColumnSet 要的就是 double 列加 valid 掩码，
//      列式让 GPU 后端能零转换地填进去
//   2. 谓词求值 x.A ⊕ c 在列式上是顺序扫描，在 map 上是随机跳转
//   3. 论文附录 B 要求对匹配扩展与谓词检查计费，列式让「检查了多少个值」
//      成为可直接计数的量
//
// 构建期可变，Finalize() 之后只读。这个两阶段是刻意的：CSR 要求边按
// (src, dst) 排序（MatrixGraph 的 SetGraph 同样要求，因为边谓词求值对它
// 做二分查找），排序必须等所有边都加完才能做。
#ifndef RSI_KERNEL_GRAPH_H_
#define RSI_KERNEL_GRAPH_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "rsi/kernel/types.h"

namespace rsi::kernel {

// 名字与 SymbolId 的双向映射。
//
// 用 SymbolId 而不是字符串参与匹配，是因为匹配热路径上的比较会是
// 整数比较。 GARAgent 的 architecture.md 把这列为设计不变量之一
// （「Immutable inputs are shared」），此处沿用同一理由。
class SymbolTable {
 public:
  // 已存在则返回既有 id，否则追加。幂等。
  SymbolId Intern(std::string_view name);

  // 未登记的 id 返回空串而不是崩溃：诊断输出会碰到越界 id。
  std::string_view Name(SymbolId id) const noexcept;

  // 未登记返回 kInvalidSymbol。
  SymbolId Lookup(std::string_view name) const noexcept;

  std::size_t size() const noexcept { return names_.size(); }

 private:
  std::vector<std::string> names_;
  std::unordered_map<std::string, SymbolId> index_;
};

// 属性列的语义类别。
//
// 这个区分必须存在，否则会产生一类静默的错误结果：类别属性被字典编码成
// 整数后，lt/le/gt/ge 会按编码顺序比较，得出「CEO < CFO」这种无意义但
// 不报错的判定。声明类别后，谓词校验可以在 search 前拒绝这类比较。
enum class AttributeKind : std::uint8_t {
  kNumeric,      // 连续量，六种比较算子都合法
  kCategorical,  // 字典编码，只有 eq / ne 合法
};

// 一列属性。values 与 valid 等长，下标即顶点稠密 id。
//
// valid[i] == 0 表示该顶点没有这个属性。论文附录 B 与
// GARAttrColumnSet 的约定一致：「A nullptr entry in valid means the column
// is dense」。此处不用 nullptr 表达 dense，而是显式填满 1，
// 因为 Kernel 侧要按值计数谓词检查次数，dense 优化留给 GPU 后端。
struct AttributeColumn {
  SymbolId name = kInvalidSymbol;
  AttributeKind kind = AttributeKind::kNumeric;
  std::vector<double> values;
  std::vector<std::uint8_t> valid;
};

// CSR 展开后的一条边。
//
// 字段叫 peer 而不是 dst：OutEdges 里它是对端目标，InEdges 里它是对端来源。
// 用一个叫 dst 的字段承载两种含义是静默 bug 的温床（方向搞反不会报错，
// 只会匹配到错误的子图），所以按「对端」这个统一语义命名。
struct EdgeRef {
  VertexId peer = kInvalidVertex;
  SymbolId label = kInvalidSymbol;
};

class Graph {
 public:
  Graph() = default;
  Graph(const Graph&) = delete;
  Graph& operator=(const Graph&) = delete;
  Graph(Graph&&) = default;
  Graph& operator=(Graph&&) = default;

  // --- 构建期（Finalize 之前）-------------------------------------------

  // 返回新顶点的稠密 id，即 vertex_count() 的当前值。
  // 外部 id 到稠密 id 的映射是 loader 的职责，不在这里做：
  // 让 Graph 同时维护两套 id 会让每个查询都要过一层翻译。
  VertexId AddVertex(SymbolId label);

  bool AddEdge(VertexId src, VertexId dst, SymbolId label);

  // 声明一列属性。重复声明同名列返回既有列，不重置数据。
  AttributeColumn& DeclareAttribute(SymbolId name, AttributeKind kind);

  // 写入一个属性值。返回 false 表示顶点或列不存在。
  bool SetAttribute(VertexId v, SymbolId attribute, double value);

  // 排序 CSR、建立反向边索引、校验列长与顶点数一致。
  // 之后所有 Add*/Set* 调用返回失败。
  bool Finalize(std::string* error);

  // --- 只读查询（Finalize 之后）-----------------------------------------

  bool finalized() const noexcept { return finalized_; }
  std::size_t vertex_count() const noexcept { return vertex_labels_.size(); }
  std::size_t edge_count() const noexcept { return edge_dst_.size(); }

  SymbolId vertex_label(VertexId v) const noexcept;

  // 出边与入边，均按对端 id 升序（CSR 排序的保证）。
  std::span<const EdgeRef> OutEdges(VertexId v) const noexcept;
  std::span<const EdgeRef> InEdges(VertexId v) const noexcept;

  // 边存在性。edge_label == kInvalidSymbol 时只问「有没有边」，
  // 否则问「有没有这个标签的边」。二分查找，依赖 CSR 的排序保证。
  bool HasEdge(VertexId src, VertexId dst, SymbolId edge_label) const noexcept;

  // 属性读取。返回 false 表示列不存在、顶点越界或该处 valid == 0。
  // 第三种情况必须与「值为 0」区分开：论文附录 B 要求
  // 证据不可得时结论是 unknown，而不是 false。
  bool GetAttribute(VertexId v, SymbolId attribute, double* out) const noexcept;

  const AttributeColumn* FindAttribute(SymbolId attribute) const noexcept;

  // Finalize 时收集的**实际出现过**的标签集合，供 SchemaView 暴露给
  // LLM_reason 做 metadata-guided proposal（论文 §5.1：「the LLM reads the
  // vertex types, edge types, and attributes in S」）。
  //
  // 只收出现过的，不收声明过的：一个从未被任何顶点使用的类型出现在 schema
  // 里会诱导 LLM 提出永远匹配不到的模板，白白消耗提议预算。
  const std::vector<SymbolId>& vertex_labels() const noexcept {
    return vertex_label_set_;
  }
  const std::vector<SymbolId>& edge_labels() const noexcept {
    return edge_label_set_;
  }

  // 全部属性列。Graph 目前是全局列而非按顶点类型分列，因此
  // SchemaView::attributes_of 无法按类型过滤，见该方法的注释。
  const std::vector<AttributeColumn>& attributes() const noexcept {
    return attributes_;
  }

  // 该图实例的版本标识，写入裁决记录的 versions 字段（论文 §4 的
  // ⟨id, object, kind, state, witness, versions, order⟩）。
  SymbolId graph_version() const noexcept { return graph_version_; }
  void set_graph_version(SymbolId v) noexcept { graph_version_ = v; }

 private:
  // 出边 CSR。edge_dst_ 按 (src, dst) 排序，out_offset_ 长度 vertex_count+1。
  // edge_src_ 只在构建期使用：Finalize 需要 (src, dst, label) 三元组才能排序，
  // 排完即展开成 CSR，此后 edge_src_ 不再被读取（保留以备诊断）。
  std::vector<VertexId> edge_src_;
  std::vector<VertexId> edge_dst_;
  std::vector<SymbolId> edge_label_;
  std::vector<std::size_t> out_offset_;

  // 入边 CSR，Finalize 时由出边反转得到。
  std::vector<VertexId> in_src_;
  std::vector<SymbolId> in_label_;
  std::vector<std::size_t> in_offset_;

  // EdgeRef 需要连续存储才能返回 span，因此 CSR 展开后物化一份。
  // 这是空间换接口：匹配热路径上省掉逐条构造。
  std::vector<EdgeRef> out_refs_;
  std::vector<EdgeRef> in_refs_;

  std::vector<SymbolId> vertex_labels_;
  std::vector<AttributeColumn> attributes_;
  std::unordered_map<SymbolId, std::size_t> attribute_index_;

  // Finalize 时从上面两个集合去重收集，只含实际出现过的标签。
  std::vector<SymbolId> vertex_label_set_;
  std::vector<SymbolId> edge_label_set_;

  bool finalized_ = false;
  SymbolId graph_version_ = kInvalidSymbol;
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_GRAPH_H_
