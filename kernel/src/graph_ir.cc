#include "rsi/kernel/graph_ir.h"

#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace rsi::kernel {
namespace {

std::string Dir(const std::string& dir, const std::string& name) {
  if (dir.empty()) return name;
  if (dir.back() == '/') return dir + name;
  return dir + "/" + name;
}

bool ReadLines(const std::string& path, std::vector<std::string>* lines,
               std::string* error) {
  std::ifstream in(path);
  if (!in) {
    *error = "无法打开 " + path;
    return false;
  }
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines->push_back(line);
  }
  return true;
}

bool ReadBinary(const std::string& path, std::vector<unsigned char>* bytes,
                std::string* error) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) {
    *error = "无法打开 " + path;
    return false;
  }
  const auto size = in.tellg();
  if (size < 0) {
    *error = "无法取得 " + path + " 的大小";
    return false;
  }
  in.seekg(0);
  bytes->resize(static_cast<std::size_t>(size));
  if (size > 0 &&
      !in.read(reinterpret_cast<char*>(bytes->data()),
               static_cast<std::streamsize>(size))) {
    *error = "读取 " + path + " 失败";
    return false;
  }
  return true;
}

// 从字节缓冲按小端读一个 uint32。
// 不用 reinterpret_cast 直接指过去：那要求 4 字节对齐，
// 而 vector<unsigned char> 的 data() 只保证 1 字节对齐。
std::uint32_t ReadU32LE(const unsigned char* p) {
  std::uint32_t v;
  std::memcpy(&v, p, sizeof(v));
  // 主机若不是小端，需要翻转。format.txt 声明的是文件字节序，
  // 这里把它归一到主机序。
  if constexpr (std::endian::native == std::endian::big) {
    v = ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) | ((v & 0xFF0000u) >> 8) |
        (v >> 24);
  }
  return v;
}

}  // namespace

bool ReadGraphIrFormat(const std::string& dir, GraphIrFormat* format,
                       std::string* error) {
  if (format == nullptr || error == nullptr) return false;

  std::vector<std::string> lines;
  if (!ReadLines(Dir(dir, "format.txt"), &lines, error)) return false;

  std::unordered_set<std::string> seen;
  for (const std::string& line : lines) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream ss(line);
    std::string key;
    if (!(ss >> key)) continue;
    std::string value;
    std::getline(ss, value);
    if (!value.empty() && value.front() == ' ') value.erase(0, 1);

    if (!seen.insert(key).second) {
      *error = "format.txt 中键重复：" + key;
      return false;
    }
    if (key == "ir_version") {
      format->ir_version = std::atoi(value.c_str());
    } else if (key == "vertex_label_width") {
      format->vertex_label_width = std::atoi(value.c_str());
    } else if (key == "edge_record_width") {
      format->edge_record_width = std::atoi(value.c_str());
    } else if (key == "edge_field_order") {
      format->edge_field_order = value;
    } else if (key == "byte_order") {
      format->byte_order = value;
    } else if (key == "edge_sort_order") {
      format->edge_sort_order = value;
    } else {
      // 未知键直接拒绝。忽略它会让「Python 侧新增了字段而 C++ 侧没跟上」
      // 表现成一切正常，那正是版本核对要防的情形。
      *error = "format.txt 含未知键：" + key;
      return false;
    }
  }

  // 必需的键一个都不能少。不给缺失键填默认值：默认值会让「文件被截断」
  // 与「旧版本格式」表现成同一种样子。
  const char* required[] = {"ir_version",       "vertex_label_width",
                            "edge_record_width", "edge_field_order",
                            "byte_order",       "edge_sort_order"};
  for (const char* key : required) {
    if (seen.count(key) == 0) {
      *error = std::string("format.txt 缺少必需的键：") + key;
      return false;
    }
  }
  return true;
}

bool LoadGraphIr(const std::string& dir, GraphIr* out, std::string* error) {
  if (out == nullptr || error == nullptr) return false;
  // 在任何可能失败的路径之前记下出处，失败时调用方也能说出读的是哪个目录。
  out->source_dir = dir;
  auto fail = [error](const std::string& msg) {
    *error = msg;
    return false;
  };

  GraphIrFormat format;
  if (!ReadGraphIrFormat(dir, &format, error)) return false;

  if (format.ir_version != kGraphIrVersion) {
    return fail("IR 版本不符：文件为 " + std::to_string(format.ir_version) +
                "，本 Kernel 期望 " + std::to_string(kGraphIrVersion));
  }
  if (format.byte_order != "little") {
    return fail("只支持小端 IR，文件声明为 " + format.byte_order);
  }
  if (format.vertex_label_width != 4 || format.edge_record_width != 12) {
    return fail("字段宽度不符：期望 4/12，文件声明 " +
                std::to_string(format.vertex_label_width) + "/" +
                std::to_string(format.edge_record_width));
  }
  if (format.edge_field_order != "src dst label") {
    return fail("边字段顺序不符：期望 'src dst label'，文件声明 '" +
                format.edge_field_order + "'");
  }
  if (format.edge_sort_order != "src dst label") {
    // Graph::Finalize 会自己排序，所以这条不是正确性要求。
    // 但 loader 声称已排序而实际没有，说明产出方有 bug，
    // 早报错比让它悄悄多排一次好。
    return fail("边排序声明不符：期望 'src dst label'，文件声明 '" +
                format.edge_sort_order + "'");
  }

  // --- symbols.tsv ---
  std::vector<std::string> lines;
  if (!ReadLines(Dir(dir, "symbols.tsv"), &lines, error)) return false;
  for (const std::string& line : lines) {
    if (line.empty()) continue;
    const auto tab = line.find('\t');
    if (tab == std::string::npos) return fail("symbols.tsv 有不含制表符的行");
    const int id = std::atoi(line.substr(0, tab).c_str());
    const std::string name = line.substr(tab + 1);
    // id 必须等于插入顺序，否则 SymbolTable 的 Intern 会分配出不同的 id，
    // 而二进制文件里存的是文件侧的 id。
    if (id != static_cast<int>(out->symbols.size())) {
      return fail("symbols.tsv 的 id 不连续：期望 " +
                  std::to_string(out->symbols.size()) + " 实得 " +
                  std::to_string(id));
    }
    out->symbols.Intern(name);
  }

  // --- entities.tsv ---
  // 必须清空 lines：复用同一个 vector 而不清空，会让 symbols.tsv 的行
  // 被当成实体行处理，表现为「vertex id 不连续」，而真正的原因是读了两遍。
  lines.clear();
  if (!ReadLines(Dir(dir, "entities.tsv"), &lines, error)) return false;
  out->vertex_names.reserve(lines.size());
  out->vertex_type_names.reserve(lines.size());
  for (const std::string& line : lines) {
    if (line.empty()) continue;
    const auto t1 = line.find('\t');
    if (t1 == std::string::npos) return fail("entities.tsv 有不含制表符的行");
    const auto t2 = line.find('\t', t1 + 1);
    const int id = std::atoi(line.substr(0, t1).c_str());
    if (id != static_cast<int>(out->vertex_names.size())) {
      return fail("entities.tsv 的 vertex id 不连续");
    }
    const std::string name =
        (t2 == std::string::npos) ? line.substr(t1 + 1)
                                  : line.substr(t1 + 1, t2 - t1 - 1);
    const std::string type =
        (t2 == std::string::npos) ? std::string() : line.substr(t2 + 1);
    out->vertex_names.push_back(name);
    out->vertex_type_names.push_back(type);
    const auto inserted = out->vertex_index.emplace(name, id);
    if (!inserted.second) {
      // 重名实体意味着两个不同顶点有同一个名字，golden 的名字反查会有歧义。
      // 这必须报错而不是取第一个：取第一个会让一部分案的 golden 静默指向
      // 错误的顶点。
      return fail("entities.tsv 存在重名实体：" + name);
    }
  }
  const std::size_t num_vertices = out->vertex_names.size();

  // --- vertices.bin ---
  std::vector<unsigned char> bytes;
  if (!ReadBinary(Dir(dir, "vertices.bin"), &bytes, error)) return false;
  if (bytes.size() != num_vertices * 4) {
    return fail("vertices.bin 大小 " + std::to_string(bytes.size()) +
                " 与顶点数 " + std::to_string(num_vertices) + " × 4 不符");
  }
  for (std::size_t i = 0; i < num_vertices; ++i) {
    const auto label = static_cast<SymbolId>(ReadU32LE(bytes.data() + i * 4));
    if (label < 0 || static_cast<std::size_t>(label) >= out->symbols.size()) {
      return fail("顶点 " + std::to_string(i) + " 的 label id 越界");
    }
    out->graph.AddVertex(label);
  }

  // --- edges.bin ---
  if (!ReadBinary(Dir(dir, "edges.bin"), &bytes, error)) return false;
  if (bytes.size() % 12 != 0) {
    return fail("edges.bin 大小 " + std::to_string(bytes.size()) +
                " 不是 12 的整数倍");
  }
  const std::size_t num_edges = bytes.size() / 12;
  for (std::size_t i = 0; i < num_edges; ++i) {
    const unsigned char* p = bytes.data() + i * 12;
    const auto src = static_cast<VertexId>(ReadU32LE(p));
    const auto dst = static_cast<VertexId>(ReadU32LE(p + 4));
    const auto label = static_cast<SymbolId>(ReadU32LE(p + 8));
    // 顶点 label 与边 label 都要查越界。此前只查了顶点，
    // 而边 label 越界同样会静默产出一张标签错乱的图：
    // HasEdge 按 label 比较，越界 label 永远不等于任何合法 label，
    // 于是所有涉及该边的匹配都静默失败，看起来像「假设质量差」。
    if (label < 0 || static_cast<std::size_t>(label) >= out->symbols.size()) {
      return fail("边 " + std::to_string(i) + " 的 label id 越界：" +
                  std::to_string(label));
    }
    if (!out->graph.AddEdge(src, dst, label)) {
      return fail("边 " + std::to_string(i) + " 的端点越界");
    }
  }

  if (!out->graph.Finalize(error)) return false;
  return true;
}

VertexId LookupVertexByName(const GraphIr& ir, const std::string& name) {
  const auto it = ir.vertex_index.find(name);
  if (it == ir.vertex_index.end()) return kInvalidVertex;
  return it->second;
}

}  // namespace rsi::kernel
