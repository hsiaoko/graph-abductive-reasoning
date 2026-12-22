// GraphIr 读取器的行为测试。
//
// 重点是**格式不符时必须明确失败**，而不是读出一堆看起来合法的垃圾数字。
// 二进制 IR 的危险正在于此：宽度或端序错位不会报错，只会让顶点标签、
// 边端点全部错位，而图照样能建起来、匹配照样能跑，结果全是错的。
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "rsi/kernel/graph_ir.h"

namespace {

namespace k = rsi::kernel;

int g_failures = 0;

void Expect(bool ok, const char* what) {
  if (ok) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s\n", what);
    ++g_failures;
  }
}

// must_contain 非空时还要求错误信息包含它。
// 只断言「被拒」不够：一个因为**别的原因**被拒的加载也会让断言通过，
// 那测的就不是想测的那条校验。
void ExpectRejected(const std::string& dir, const char* what,
                    const char* must_contain = nullptr) {
  k::GraphIr ir;
  std::string error;
  const bool ok = k::LoadGraphIr(dir, &ir, &error);
  bool good = !ok && !error.empty();
  if (good && must_contain != nullptr) {
    good = error.find(must_contain) != std::string::npos;
  }
  Expect(good, what);
  if (ok) {
    std::printf("        本应拒绝却加载成功了\n");
  } else {
    std::printf("        原因: %s\n", error.c_str());
  }
}

std::string g_dir;

void Write(const std::string& name, const std::string& content) {
  std::ofstream f(g_dir + "/" + name, std::ios::binary);
  f << content;
}

void WriteU32(const std::string& name, const std::vector<std::uint32_t>& values) {
  std::ofstream f(g_dir + "/" + name, std::ios::binary);
  for (const std::uint32_t v : values) {
    f.put(static_cast<char>(v & 0xFF));
    f.put(static_cast<char>((v >> 8) & 0xFF));
    f.put(static_cast<char>((v >> 16) & 0xFF));
    f.put(static_cast<char>((v >> 24) & 0xFF));
  }
}

const char* kGoodFormat =
    "ir_version 1\n"
    "vertex_label_width 4\n"
    "edge_record_width 12\n"
    "edge_field_order src dst label\n"
    "byte_order little\n"
    "edge_sort_order src dst label\n";

// 三个顶点（label 0, 0, 1）、两条边（0→1 label 2, 1→2 label 3）。
void WriteGoodIr() {
  Write("format.txt", kGoodFormat);
  Write("symbols.tsv", "0\tPERSON\n1\tORG\n2\tknows\n3\tworks_at\n");
  Write("entities.tsv", "0\talice\tPERSON\n1\tbob\tPERSON\n2\tacme\tORG\n");
  WriteU32("vertices.bin", {0, 0, 1});
  WriteU32("edges.bin", {0, 1, 2, 1, 2, 3});
}

}  // namespace

int main() {
  std::printf("GraphIr\n");

  g_dir = "/tmp/rsi_graph_ir_test";
  std::system(("rm -rf " + g_dir + " && mkdir -p " + g_dir).c_str());

  // --- 正常加载 ----------------------------------------------------------
  {
    WriteGoodIr();
    k::GraphIr ir;
    std::string error;
    const bool ok = k::LoadGraphIr(g_dir, &ir, &error);
    Expect(ok, "合法 IR 加载成功");
    if (!ok) std::printf("        %s\n", error.c_str());
    Expect(ir.graph.vertex_count() == 3, "顶点数 3");
    Expect(ir.graph.edge_count() == 2, "边数 2");
    Expect(ir.symbols.size() == 4, "符号数 4");
    Expect(ir.symbols.Name(0) == "PERSON", "符号 0 是 PERSON");
    Expect(ir.vertex_names[2] == "acme", "顶点名按 id 对齐");
    Expect(ir.vertex_type_names[2] == "ORG", "顶点类型名按 id 对齐");
    Expect(ir.graph.vertex_label(2) == 1, "顶点 2 的 label 是 1（ORG）");
    Expect(ir.graph.HasEdge(0, 1, 2), "边 0→1(label 2) 存在");
    Expect(ir.graph.HasEdge(1, 2, 3), "边 1→2(label 3) 存在");
    Expect(!ir.graph.HasEdge(0, 2, 2), "不存在的边返回 false");
    Expect(k::LookupVertexByName(ir, "bob") == 1, "按名字查到 bob → 1");
    Expect(k::LookupVertexByName(ir, "不存在") == k::kInvalidVertex,
           "查不到的名字返回 kInvalidVertex 而不是猜一个");
  }

  // --- 版本与格式声明 ----------------------------------------------------
  {
    WriteGoodIr();
    Write("format.txt", std::string(kGoodFormat).replace(
                            std::string(kGoodFormat).find("ir_version 1"), 12,
                            "ir_version 2"));
    ExpectRejected(g_dir, "IR 版本不符被拒");
  }
  {
    WriteGoodIr();
    // 删掉 byte_order 这一行
    std::string f = kGoodFormat;
    f.replace(f.find("byte_order little\n"), 18, "");
    Write("format.txt", f);
    ExpectRejected(g_dir, "缺少必需键被拒（不填默认值）");
  }
  {
    WriteGoodIr();
    Write("format.txt", std::string(kGoodFormat) + "some_new_key 42\n");
    ExpectRejected(g_dir, "含未知键被拒（防止 Python 侧加了字段而 C++ 没跟上）");
  }
  {
    WriteGoodIr();
    std::string f = kGoodFormat;
    f.replace(f.find("little"), 6, "big___");
    Write("format.txt", f);
    ExpectRejected(g_dir, "字节序不是 little 被拒");
  }
  {
    WriteGoodIr();
    std::string f = kGoodFormat;
    f.replace(f.find("src dst label\n"), 14, "dst src label\n");
    Write("format.txt", f);
    ExpectRejected(g_dir, "边字段顺序不符被拒");
  }

  // --- 二进制大小与内容 --------------------------------------------------
  {
    WriteGoodIr();
    WriteU32("vertices.bin", {0, 0});  // 少一个顶点
    ExpectRejected(g_dir, "vertices.bin 大小与顶点数不符被拒");
  }
  {
    WriteGoodIr();
    WriteU32("edges.bin", {0, 1, 2, 1, 2});  // 5 个 uint32，不是 3 的倍数
    ExpectRejected(g_dir, "edges.bin 大小不是 12 的倍数被拒");
  }
  {
    WriteGoodIr();
    WriteU32("vertices.bin", {0, 0, 99});  // label 99 不在符号表里
    ExpectRejected(g_dir, "顶点 label id 越界被拒");
  }
  {
    WriteGoodIr();
    WriteU32("edges.bin", {0, 99, 2, 1, 2, 3});  // 端点 99 越界
    ExpectRejected(g_dir, "边端点越界被拒");
  }
  {
    WriteGoodIr();
    // 边 label 99 不在符号表里（符号表只有 4 条）。
    // 此前只校验顶点 label，边 label 越界会静默产出一张标签错乱的图：
    // HasEdge 按 label 比较，越界 label 永远不等于任何合法 label，
    // 于是涉及该边的匹配全部静默失败，看起来像「假设质量差」。
    WriteU32("edges.bin", {0, 1, 99, 1, 2, 3});
    ExpectRejected(g_dir, "边 label id 越界被拒", "label id 越界");
  }

  // --- TSV 结构 ----------------------------------------------------------
  {
    WriteGoodIr();
    Write("symbols.tsv", "0\tPERSON\n2\tORG\n");  // id 不连续
    ExpectRejected(g_dir, "symbols.tsv 的 id 不连续被拒");
  }
  {
    WriteGoodIr();
    Write("entities.tsv", "0\talice\tPERSON\n1\talice\tPERSON\n2\tacme\tORG\n");
    ExpectRejected(g_dir, "重名实体被拒（名字反查会有歧义，取第一个会静默错）");
  }
  {
    WriteGoodIr();
    Write("entities.tsv", "0\talice\n1\tbob\n2\tacme\n");  // 缺类型列
    k::GraphIr ir;
    std::string error;
    Expect(k::LoadGraphIr(g_dir, &ir, &error),
           "缺类型列仍可加载（类型是可选的第三列）");
  }

  // --- 文件缺失 ----------------------------------------------------------
  {
    std::system(("rm -rf " + g_dir + " && mkdir -p " + g_dir).c_str());
    ExpectRejected(g_dir, "目录为空时明确报错而不是当成空图");
  }
  {
    WriteGoodIr();
    std::remove((g_dir + "/edges.bin").c_str());
    ExpectRejected(g_dir, "缺 edges.bin 被拒");
  }

  std::system(("rm -rf " + g_dir).c_str());
  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
