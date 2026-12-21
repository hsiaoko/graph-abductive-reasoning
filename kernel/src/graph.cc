#include "rsi/kernel/graph.h"

#include <algorithm>
#include <numeric>

namespace rsi::kernel {

// ---------------------------------------------------------------------------
// SymbolTable
// ---------------------------------------------------------------------------

SymbolId SymbolTable::Intern(std::string_view name) {
  const std::string key(name);
  auto it = index_.find(key);
  if (it != index_.end()) return it->second;
  const auto id = static_cast<SymbolId>(names_.size());
  names_.push_back(key);
  index_.emplace(std::move(key), id);
  return id;
}

std::string_view SymbolTable::Name(SymbolId id) const noexcept {
  if (id < 0 || static_cast<std::size_t>(id) >= names_.size()) return {};
  return names_[static_cast<std::size_t>(id)];
}

SymbolId SymbolTable::Lookup(std::string_view name) const noexcept {
  const auto it = index_.find(std::string(name));
  if (it == index_.end()) return kInvalidSymbol;
  return it->second;
}

// ---------------------------------------------------------------------------
// Graph 构建期
// ---------------------------------------------------------------------------

VertexId Graph::AddVertex(SymbolId label) {
  if (finalized_) return kInvalidVertex;
  vertex_labels_.push_back(label);
  return static_cast<VertexId>(vertex_labels_.size() - 1);
}

bool Graph::AddEdge(VertexId src, VertexId dst, SymbolId label) {
  if (finalized_) return false;
  const auto n = static_cast<VertexId>(vertex_labels_.size());
  if (src < 0 || dst < 0 || src >= n || dst >= n) return false;
  edge_src_.push_back(src);
  edge_dst_.push_back(dst);
  edge_label_.push_back(label);
  return true;
}

AttributeColumn& Graph::DeclareAttribute(SymbolId name, AttributeKind kind) {
  const auto it = attribute_index_.find(name);
  if (it != attribute_index_.end()) return attributes_[it->second];
  AttributeColumn col;
  col.name = name;
  col.kind = kind;
  col.values.resize(vertex_labels_.size(), 0.0);
  col.valid.resize(vertex_labels_.size(), 0);
  const std::size_t idx = attributes_.size();
  attributes_.push_back(std::move(col));
  attribute_index_.emplace(name, idx);
  return attributes_[idx];
}

bool Graph::SetAttribute(VertexId v, SymbolId attribute, double value) {
  if (finalized_) return false;
  if (v < 0 || static_cast<std::size_t>(v) >= vertex_labels_.size()) return false;
  const auto it = attribute_index_.find(attribute);
  if (it == attribute_index_.end()) return false;
  AttributeColumn& col = attributes_[it->second];
  // 列可能在部分顶点加入前就声明过，此处补齐到当前顶点数。
  const std::size_t n = vertex_labels_.size();
  if (col.values.size() < n) {
    col.values.resize(n, 0.0);
    col.valid.resize(n, 0);
  }
  col.values[static_cast<std::size_t>(v)] = value;
  col.valid[static_cast<std::size_t>(v)] = 1;
  return true;
}

bool Graph::Finalize(std::string* error) {
  auto fail = [error](const char* msg) {
    if (error != nullptr) *error = msg;
    return false;
  };
  if (finalized_) return fail("Finalize 已被调用过");

  const std::size_t n = vertex_labels_.size();
  const std::size_t m = edge_src_.size();

  // 端点越界在 AddEdge 里已挡，这里复查一次是因为 Finalize 是边界：
  // 允许 move 进来的图未经 AddEdge（例如由 loader 直接填内部数组）。
  for (std::size_t i = 0; i < m; ++i) {
    if (edge_src_[i] < 0 || edge_dst_[i] < 0 ||
        static_cast<std::size_t>(edge_src_[i]) >= n ||
        static_cast<std::size_t>(edge_dst_[i]) >= n) {
      return fail("存在端点越界的边");
    }
  }

  // 按 (src, dst, label) 排序。label 参与排序是为了让同一 (src,dst) 上的
  // 多条平行边在 CSR 里相邻且有序，HasEdge 的二分查找才能只按 dst 定位。
  std::vector<std::size_t> order(m);
  std::iota(order.begin(), order.end(), std::size_t{0});
  std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    if (edge_src_[a] != edge_src_[b]) return edge_src_[a] < edge_src_[b];
    if (edge_dst_[a] != edge_dst_[b]) return edge_dst_[a] < edge_dst_[b];
    return edge_label_[a] < edge_label_[b];
  });

  std::vector<VertexId> sorted_src(m);
  std::vector<VertexId> sorted_dst(m);
  std::vector<SymbolId> sorted_label(m);
  for (std::size_t i = 0; i < m; ++i) {
    sorted_src[i] = edge_src_[order[i]];
    sorted_dst[i] = edge_dst_[order[i]];
    sorted_label[i] = edge_label_[order[i]];
  }
  edge_src_ = std::move(sorted_src);
  edge_dst_ = std::move(sorted_dst);
  edge_label_ = std::move(sorted_label);

  // 出边 CSR。
  out_offset_.assign(n + 1, 0);
  for (std::size_t i = 0; i < m; ++i) {
    out_offset_[static_cast<std::size_t>(edge_src_[i]) + 1]++;
  }
  for (std::size_t v = 0; v < n; ++v) out_offset_[v + 1] += out_offset_[v];
  out_refs_.resize(m);
  for (std::size_t i = 0; i < m; ++i) {
    out_refs_[i] = EdgeRef{edge_dst_[i], edge_label_[i]};
  }

  // 入边 CSR。按 dst 分桶后，桶内 src 已经升序（因为整体先按 src 排过），
  // 所以 InEdges 的 span 天然按对端 id 有序，无需二次排序。
  in_offset_.assign(n + 1, 0);
  for (std::size_t i = 0; i < m; ++i) {
    in_offset_[static_cast<std::size_t>(edge_dst_[i]) + 1]++;
  }
  for (std::size_t v = 0; v < n; ++v) in_offset_[v + 1] += in_offset_[v];
  in_refs_.resize(m);
  std::vector<std::size_t> cursor = in_offset_;
  cursor.pop_back();
  for (std::size_t i = 0; i < m; ++i) {
    const std::size_t pos = cursor[static_cast<std::size_t>(edge_dst_[i])]++;
    in_refs_[pos] = EdgeRef{edge_src_[i], edge_label_[i]};
  }

  // 属性列补齐到顶点数。缺失处 valid == 0，即「证据不可得」，
  // 与「值为 0」必须区分（论文附录 B）。
  for (AttributeColumn& col : attributes_) {
    if (col.values.size() > n) return fail("属性列长于顶点数");
    col.values.resize(n, 0.0);
    col.valid.resize(n, 0);
  }

  // 收集实际出现过的标签。去重后排序，使 schema 暴露给 LLM 的顺序稳定——
  // 顺序不稳定会让同一份图在不同轮次产出不同的 prompt，
  // 从而让 guidance 缓存 key 失去意义。
  vertex_label_set_.assign(vertex_labels_.begin(), vertex_labels_.end());
  std::sort(vertex_label_set_.begin(), vertex_label_set_.end());
  vertex_label_set_.erase(
      std::unique(vertex_label_set_.begin(), vertex_label_set_.end()),
      vertex_label_set_.end());

  edge_label_set_.assign(edge_label_.begin(), edge_label_.end());
  std::sort(edge_label_set_.begin(), edge_label_set_.end());
  edge_label_set_.erase(
      std::unique(edge_label_set_.begin(), edge_label_set_.end()),
      edge_label_set_.end());

  finalized_ = true;
  return true;
}

// ---------------------------------------------------------------------------
// Graph 只读查询
// ---------------------------------------------------------------------------

SymbolId Graph::vertex_label(VertexId v) const noexcept {
  if (v < 0 || static_cast<std::size_t>(v) >= vertex_labels_.size()) {
    return kInvalidSymbol;
  }
  return vertex_labels_[static_cast<std::size_t>(v)];
}

std::span<const EdgeRef> Graph::OutEdges(VertexId v) const noexcept {
  if (!finalized_ || v < 0 ||
      static_cast<std::size_t>(v) + 1 >= out_offset_.size()) {
    return {};
  }
  const std::size_t begin = out_offset_[static_cast<std::size_t>(v)];
  const std::size_t end = out_offset_[static_cast<std::size_t>(v) + 1];
  return {out_refs_.data() + begin, end - begin};
}

std::span<const EdgeRef> Graph::InEdges(VertexId v) const noexcept {
  if (!finalized_ || v < 0 ||
      static_cast<std::size_t>(v) + 1 >= in_offset_.size()) {
    return {};
  }
  const std::size_t begin = in_offset_[static_cast<std::size_t>(v)];
  const std::size_t end = in_offset_[static_cast<std::size_t>(v) + 1];
  return {in_refs_.data() + begin, end - begin};
}

bool Graph::HasEdge(VertexId src, VertexId dst, SymbolId edge_label) const
    noexcept {
  for (const EdgeRef& e : OutEdges(src)) {
    // CSR 按 dst 升序，越过目标即可停止。
    if (e.peer > dst) return false;
    if (e.peer == dst &&
        (edge_label == kInvalidSymbol || e.label == edge_label)) {
      return true;
    }
  }
  return false;
}

bool Graph::GetAttribute(VertexId v, SymbolId attribute,
                         double* out) const noexcept {
  const AttributeColumn* col = FindAttribute(attribute);
  if (col == nullptr || out == nullptr) return false;
  if (v < 0 || static_cast<std::size_t>(v) >= col->values.size()) return false;
  if (col->valid[static_cast<std::size_t>(v)] == 0) return false;
  *out = col->values[static_cast<std::size_t>(v)];
  return true;
}

const AttributeColumn* Graph::FindAttribute(SymbolId attribute) const noexcept {
  const auto it = attribute_index_.find(attribute);
  if (it == attribute_index_.end()) return nullptr;
  return &attributes_[it->second];
}

}  // namespace rsi::kernel
