// 读取 data/loaders 产出的图 IR，构造 Graph。
//
// IR 由 Python 侧的 loader 写出（A′ 分工：数据集特有的脏活在 Python，
// C++ 只认 IR）。加一个新数据集只需在 Python 侧新增一个 InstanceLoader
// 衍生类，本文件与 Kernel 其余部分一行不改。
//
// 为什么要有 format.txt 而不是直接读二进制：宽度和字节序不匹配时，
// 二进制文件读出来是一堆**看起来合法的垃圾数字**，不报错。
// 声明出来并在加载时逐项核对，才能把这类错误变成一条明确的失败信息。
#ifndef RSI_KERNEL_GRAPH_IR_H_
#define RSI_KERNEL_GRAPH_IR_H_

#include <string>
#include <unordered_map>
#include <vector>

#include "rsi/kernel/graph.h"
#include "rsi/kernel/types.h"

namespace rsi::kernel {

// 当前 IR 版本。必须与 data/loaders/base.py 的 IR_VERSION 一致。
//
// 两处常量是刻意冗余的：跨语言没有单一来源可用，而版本不一致时
// 读到的是错位的数据。加载时核对，不一致直接拒绝。
inline constexpr int kGraphIrVersion = 1;

struct GraphIrFormat {
  int ir_version = 0;
  int vertex_label_width = 0;
  int edge_record_width = 0;
  std::string edge_field_order;
  std::string byte_order;
  std::string edge_sort_order;
};

// 解析 format.txt（每行「键 值」）。
//
// 缺失必需的键、出现未知的键、或值不可解析，都返回 false。
// 不给缺失的键填默认值：默认值会让「文件被截断」与「旧版本格式」
// 表现成同一种样子，而两者的处置完全不同。
bool ReadGraphIrFormat(const std::string& dir, GraphIrFormat* format,
                       std::string* error);

// 加载后的完整图。
struct GraphIr {
  Graph graph;
  SymbolTable symbols;
  // 本 IR 是从哪个目录加载的。LoadGraphIr 无条件填上，失败时也填，
  // 这样错误信息能说出「试图读的是哪个目录」。
  //
  // 也是 Instance::graph_path / metadata_path 的唯一来源：
  // harness 拿到的只有 GraphIr 对象，若它不记自己的出处，
  // 这两个 provenance 字段就只能由调用方另传一遍路径，
  // 而两遍路径可以不一致——那正是「golden 与图错配」的入口。
  std::string source_dir;
  // 下标即 VertexId。golden 的实体解析要用名字反查 id，
  // 而 Graph 本身只存 label 不存名字（名字不是推理需要的信息）。
  std::vector<std::string> vertex_names;
  std::vector<std::string> vertex_type_names;
  // 名字 → id 的索引。全量图有 2.47M 顶点，线性扫描不可接受。
  std::unordered_map<std::string, VertexId> vertex_index;
};

// 读取整个 IR 目录。目录内需要：
//   format.txt    格式声明
//   symbols.tsv   id \t name
//   entities.tsv  vertex_id \t name \t type_name
//   vertices.bin  每顶点一个 uint32 label symbol id
//   edges.bin     每条边 3 个 uint32：src, dst, label
//
// 失败时 *error 说明原因。所有校验都在构造 Graph 之前完成，
// 因此失败不会留下一个半构造的对象。
bool LoadGraphIr(const std::string& dir, GraphIr* out, std::string* error);

// 按名字查顶点 id。IR 加载时建好的索引，避免调用方线性扫描。
// 找不到返回 kInvalidVertex。
//
// 这是 golden 实体映射的唯一入口。loader 已经用 provenance join 得到了
// 图里的真实实体名，这里只做名字 → id 的查表，**不做任何模糊匹配**：
// 子串或编辑距离匹配会把目标绑到语义相反的实体上且不报错。
VertexId LookupVertexByName(const GraphIr& ir, const std::string& name);

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_GRAPH_IR_H_
