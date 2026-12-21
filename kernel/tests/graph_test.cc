// Graph 与 SymbolTable 的行为测试。
//
// 断言的是可观察契约，不是内部 CSR 布局。特别覆盖两条论文要求的语义：
//   1. 属性缺失必须与「值为 0」区分（附录 B：证据不可得 → unknown，不是 false）
//   2. 边按 (src, dst) 排序，且入边 span 按对端 id 有序
// 第 2 条是 HasEdge 二分查找与 MatrixGraph SetGraph 的共同前提。
#include <cstdio>
#include <string>

#include "rsi/kernel/graph.h"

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

// 构造一张固定的小图，供多个用例复用。
//
//   0 --discloses--> 1 --depends_on--> 2
//   0 --discloses--> 2            （平行路径，用于测多标签与 HasEdge）
//   3 孤立，带属性 riskTx = 0.0    （用于测「值为 0」与「缺失」的区分）
struct Fixture {
  k::SymbolTable symbols;
  k::Graph graph;
  k::SymbolId discloses = k::kInvalidSymbol;
  k::SymbolId depends_on = k::kInvalidSymbol;
  k::SymbolId org = k::kInvalidSymbol;
  k::SymbolId risk = k::kInvalidSymbol;
  std::string error;

  Fixture() {
    discloses = symbols.Intern("discloses");
    depends_on = symbols.Intern("depends_on");
    org = symbols.Intern("ORG");
    risk = symbols.Intern("riskTx");
    for (int i = 0; i < 4; ++i) graph.AddVertex(org);
    graph.DeclareAttribute(risk, k::AttributeKind::kNumeric);
    graph.SetAttribute(3, risk, 0.0);  // 显式的 0，与顶点 0 的缺失对照
    // 刻意乱序加入，验证 Finalize 真的排了序。
    graph.AddEdge(0, 2, discloses);
    graph.AddEdge(1, 2, depends_on);
    graph.AddEdge(0, 1, discloses);
    Expect(graph.Finalize(&error), "Fixture 图 Finalize 成功");
  }
};

}  // namespace

int main() {
  std::printf("Graph / SymbolTable\n");

  // --- SymbolTable -------------------------------------------------------
  {
    k::SymbolTable st;
    const k::SymbolId a = st.Intern("alpha");
    const k::SymbolId a2 = st.Intern("alpha");
    const k::SymbolId b = st.Intern("beta");
    Expect(a == a2, "Intern 幂等，同名返回同 id");
    Expect(a != b, "不同名返回不同 id");
    Expect(st.Name(a) == "alpha", "Name 往返一致");
    Expect(st.Lookup("beta") == b, "Lookup 往返一致");
    Expect(st.Lookup("gamma") == k::kInvalidSymbol, "未登记名字返回 kInvalidSymbol");
    Expect(st.Name(static_cast<k::SymbolId>(9999)).empty(),
           "越界 id 返回空串而非崩溃");
  }

  // --- 稠密 id 与构建期约束 ----------------------------------------------
  {
    k::Graph g;
    const k::SymbolId lbl = 7;
    Expect(g.AddVertex(lbl) == 0, "首个顶点 id 为 0");
    Expect(g.AddVertex(lbl) == 1, "顶点 id 稠密递增");
    Expect(!g.AddEdge(0, 5, lbl), "端点越界的边被拒");
    Expect(g.AddEdge(1, 0, lbl), "合法边被接受");
    Expect(g.vertex_count() == 2, "vertex_count 反映已加顶点数");
  }

  // --- Finalize 的边界行为 ----------------------------------------------
  {
    k::Graph g;
    g.AddVertex(1);
    std::string err;
    Expect(g.Finalize(&err), "空边图可 Finalize");
    Expect(!g.Finalize(&err) && !err.empty(), "重复 Finalize 被拒并给出说明");
    Expect(g.AddVertex(1) == k::kInvalidVertex, "Finalize 后不可再加顶点");
    Expect(!g.AddEdge(0, 0, 1), "Finalize 后不可再加边");
  }

  // --- 出边 / 入边排序与内容 --------------------------------------------
  {
    const Fixture f;
    const auto out0 = f.graph.OutEdges(0);
    Expect(out0.size() == 2, "顶点 0 有两条出边");
    Expect(out0.size() == 2 && out0[0].peer == 1 && out0[1].peer == 2,
           "出边按对端 id 升序（加入时是乱序）");

    const auto in2 = f.graph.InEdges(2);
    Expect(in2.size() == 2, "顶点 2 有两条入边");
    Expect(in2.size() == 2 && in2[0].peer == 0 && in2[1].peer == 1,
           "入边的 peer 字段是来源顶点且升序");

    Expect(f.graph.OutEdges(3).empty(), "孤立顶点出边为空");
    Expect(f.graph.InEdges(3).empty(), "孤立顶点入边为空");
    Expect(f.graph.OutEdges(99).empty(), "越界顶点返回空 span 而非崩溃");
    Expect(f.graph.edge_count() == 3, "edge_count 正确");
  }

  // --- HasEdge 与标签过滤 -----------------------------------------------
  {
    const Fixture f;
    Expect(f.graph.HasEdge(0, 1, f.discloses), "存在的带标签边被找到");
    Expect(f.graph.HasEdge(0, 1, k::kInvalidSymbol), "不指定标签时只问有无边");
    Expect(!f.graph.HasEdge(0, 1, f.depends_on), "标签不符时返回 false");
    Expect(!f.graph.HasEdge(1, 0, f.discloses), "方向反了返回 false");
    Expect(f.graph.HasEdge(1, 2, f.depends_on), "第二跳边被找到");
    Expect(!f.graph.HasEdge(3, 0, k::kInvalidSymbol), "孤立顶点无边");
  }

  // --- 属性：缺失 vs 值为 0（论文附录 B 的关键区分）----------------------
  {
    const Fixture f;
    double value = -1.0;
    Expect(f.graph.GetAttribute(3, f.risk, &value) && value == 0.0,
           "显式写入的 0.0 可读回，且返回 true");
    value = -1.0;
    Expect(!f.graph.GetAttribute(0, f.risk, &value),
           "未写入的顶点返回 false（证据不可得），不是返回 0");
    Expect(value == -1.0, "返回 false 时不写出参");
    Expect(!f.graph.GetAttribute(0, static_cast<k::SymbolId>(4242), &value),
           "未声明的属性列返回 false");
    Expect(f.graph.FindAttribute(f.risk) != nullptr, "已声明列可查到");
    Expect(f.graph.FindAttribute(4242) == nullptr, "未声明列查不到");
  }

  // --- 属性列在顶点后加入时补齐 -----------------------------------------
  {
    k::Graph g;
    const k::SymbolId attr = 3;
    g.AddVertex(1);
    g.DeclareAttribute(attr, k::AttributeKind::kCategorical);
    g.AddVertex(1);  // 声明列之后才加的顶点
    g.SetAttribute(1, attr, 5.0);
    std::string err;
    Expect(g.Finalize(&err), "先声明列后加顶点，Finalize 成功");
    double v = 0.0;
    Expect(g.GetAttribute(1, attr, &v) && v == 5.0, "后加顶点的属性可读回");
    Expect(!g.GetAttribute(0, attr, &v), "先加顶点的缺失属性仍为不可得");
    const auto* col = g.FindAttribute(attr);
    Expect(col != nullptr && col->kind == k::AttributeKind::kCategorical,
           "AttributeKind 被保留（用于拒绝类别属性上的序比较）");
  }

  // --- Finalize 的错误路径 ----------------------------------------------
  {
    k::Graph g;
    g.AddVertex(1);
    // 人为把列拉长到超过顶点数，模拟 loader 直接填内部数组的错误。
    auto& col = g.DeclareAttribute(9, k::AttributeKind::kNumeric);
    col.values.resize(5, 0.0);
    col.valid.resize(5, 1);
    std::string err;
    Expect(!g.Finalize(&err) && !err.empty(), "属性列长于顶点数时被拒并给出说明");
  }

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
