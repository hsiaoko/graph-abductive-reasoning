// CpuMatchQuery 的行为测试。
//
// 覆盖的重点是那些「算错也不会报错」的语义，因为它们会静默污染 fitness：
//   - 属性缺失时匹配被排除出 n_X，但枚举仍是穷尽的（三值逻辑）
//   - 不可求值的谓词必须报 kUnevaluable，不能当成 false
//   - 否定的边原子不能用来生成候选
//   - θ 部分绑定被尊重，root 参数覆盖 θ 里的 root 绑定
//   - 预算超限时 count 只是下界，status 必须标出来
#include <cstdio>
#include <string>
#include <vector>

#include "rsi/kernel/graph.h"
#include "rsi/kernel/match_query_cpu.h"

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

k::SymbolTable g_sym;

k::SymbolId S(const char* name) { return g_sym.Intern(name); }

// 固定测试图。
//
//   0(PERSON) --has_stake_in--> 1(ORG) --discloses--> 2(FIN_METRIC, amount=100)
//   3(PERSON) --has_stake_in--> 1(ORG) --discloses--> 5(FIN_METRIC, amount 缺失)
//   0(PERSON) --member_of-----> 4(ORG) --discloses--> 2(FIN_METRIC)
//   1 --self--> 1                                     （自环，测同态而非单射）
//
// 顶点 5 的 amount 刻意留空：它是「属性缺失 ≠ 值为 0」这条语义的测试点。
struct Fixture {
  k::Graph graph;
  std::vector<k::VertexId> controls;
  k::SymbolId person, org, fin, stake, discloses, member_of, self_;
  k::SymbolId amount, kind;

  Fixture() {
    person = S("PERSON");
    org = S("ORG");
    fin = S("FIN_METRIC");
    stake = S("has_stake_in");
    discloses = S("discloses");
    member_of = S("member_of");
    self_ = S("self");
    amount = S("amount");
    kind = S("kind");

    graph.AddVertex(person);  // 0
    graph.AddVertex(org);     // 1
    graph.AddVertex(fin);     // 2
    graph.AddVertex(person);  // 3
    graph.AddVertex(org);     // 4
    graph.AddVertex(fin);     // 5

    graph.AddEdge(0, 1, stake);
    graph.AddEdge(1, 2, discloses);
    graph.AddEdge(3, 1, stake);
    graph.AddEdge(1, 5, discloses);
    graph.AddEdge(0, 4, member_of);
    graph.AddEdge(4, 2, discloses);
    graph.AddEdge(1, 1, self_);

    graph.DeclareAttribute(amount, k::AttributeKind::kNumeric);
    graph.DeclareAttribute(kind, k::AttributeKind::kCategorical);
    graph.SetAttribute(2, amount, 100.0);
    // 顶点 5 的 amount 刻意不设。
    graph.SetAttribute(1, kind, 7.0);

    std::string err;
    Expect(graph.Finalize(&err), "Fixture 图 Finalize 成功");

    controls = {5};  // 顶点 5 是唯一的可见负控制
  }
};

// 三变量链式模式：x0 --stake--> x1 --discloses--> x2，根为 x0。
k::Motif ChainMotif(const Fixture& f) {
  k::Motif m;
  m.rule.pattern.query_vars = {S("x0"), S("x1"), S("x2")};
  m.rule.pattern.var_types = {f.person, f.org, f.fin};
  m.rule.pattern.root_var = 0;

  k::Atom a1;
  a1.body = k::EdgePredicate{0, 1, f.stake};
  k::Atom a2;
  a2.body = k::EdgePredicate{1, 2, f.discloses};
  m.rule.pattern.antecedent = {a1, a2};
  return m;
}

}  // namespace

int main() {
  std::printf("CpuMatchQuery\n");
  const Fixture f;
  const k::CpuMatchQuery q(f.graph, f.controls);

  // --- 基本 rooted 计数 --------------------------------------------------
  {
    const k::Motif m = ChainMotif(f);
    const auto r0 = q.CountRootedAndSatisfying(m, 0);
    Expect(r0.rooted.status == k::MatchStatus::kComplete, "root=0 枚举穷尽");
    Expect(r0.rooted.count == 2, "root=0 有 2 个匹配（x2 ∈ {2,5}）");
    Expect(r0.satisfying.count == 2, "无属性条件时 n_X == n_Q");

    const auto r3 = q.CountRootedAndSatisfying(m, 3);
    Expect(r3.rooted.count == 2, "root=3 同样 2 个匹配（共用 x1=1）");

    const auto r1 = q.CountRootedAndSatisfying(m, 1);
    Expect(r1.rooted.count == 0, "root=1 类型不符（ORG 不是 PERSON）→ 0 匹配");
    Expect(r1.rooted.status == k::MatchStatus::kComplete,
           "0 匹配仍是穷尽结果，不是 unknown");
  }

  // --- visible_controls --------------------------------------------------
  {
    Expect(q.visible_controls().size() == 1 && q.visible_controls()[0] == 5,
           "visible_controls 原样返回构造时给的 A⁻_vis");
  }

  // --- 三值语义：属性缺失排除出 n_X，但枚举仍穷尽 ------------------------
  {
    k::Motif m = ChainMotif(f);
    k::Atom cond;
    cond.body = k::AttributeCompare{2, f.amount, k::CompareOp::kGt, "50"};
    m.rule.pattern.antecedent.push_back(cond);

    const auto r = q.CountRootedAndSatisfying(m, 0);
    Expect(r.rooted.count == 2, "n_Q 不受属性条件影响（仍是 2）");
    Expect(r.satisfying.count == 1,
           "n_X = 1：顶点 2 的 amount=100 满足，顶点 5 属性缺失被排除");
    Expect(r.satisfying.status == k::MatchStatus::kComplete,
           "属性缺失不使枚举变成 unevaluable（三值逻辑，非能力缺失）");
  }

  // --- 不可求值必须报 kUnevaluable，不能当成 false ----------------------
  {
    // 未声明的属性列
    k::Motif m = ChainMotif(f);
    k::Atom cond;
    cond.body = k::AttributeCompare{2, S("nonexistent_attr"),
                                    k::CompareOp::kEq, "1"};
    m.rule.pattern.antecedent.push_back(cond);
    const auto r = q.CountRootedAndSatisfying(m, 0);
    Expect(r.rooted.status == k::MatchStatus::kUnevaluable,
           "引用未声明属性列 → kUnevaluable");
    Expect(!r.rooted.exhaustive(), "kUnevaluable 时 exhaustive() 为假");

    // ML 谓词：CPU 后端 v1 没有 MlModelRegistry
    k::Motif m2 = ChainMotif(f);
    k::Atom ml;
    ml.body = k::MlPredicate{0, 1, S("sim_model"), S("v1")};
    m2.rule.pattern.antecedent.push_back(ml);
    const auto r2 = q.CountRootedAndSatisfying(m2, 0);
    Expect(r2.rooted.status == k::MatchStatus::kUnevaluable,
           "ML 谓词 → kUnevaluable（不是当成 false）");

    // 类别属性上用序比较
    k::Motif m3 = ChainMotif(f);
    k::Atom cat;
    cat.body = k::AttributeCompare{1, f.kind, k::CompareOp::kLt, "9"};
    m3.rule.pattern.antecedent.push_back(cat);
    const auto r3 = q.CountRootedAndSatisfying(m3, 0);
    Expect(r3.rooted.status == k::MatchStatus::kUnevaluable,
           "类别属性上用 lt → kUnevaluable（编码序比较无意义）");

    // 类别属性上用 eq 是合法的
    k::Motif m4 = ChainMotif(f);
    k::Atom cateq;
    cateq.body = k::AttributeCompare{1, f.kind, k::CompareOp::kEq, "7"};
    m4.rule.pattern.antecedent.push_back(cateq);
    const auto r4 = q.CountRootedAndSatisfying(m4, 0);
    Expect(r4.rooted.status == k::MatchStatus::kComplete && r4.satisfying.count == 2,
           "类别属性上用 eq 合法，两个匹配都满足");

    // 常量不是数值
    k::Motif m5 = ChainMotif(f);
    k::Atom bad;
    bad.body = k::AttributeCompare{2, f.amount, k::CompareOp::kEq, "abc"};
    m5.rule.pattern.antecedent.push_back(bad);
    const auto r5 = q.CountRootedAndSatisfying(m5, 0);
    Expect(r5.rooted.status == k::MatchStatus::kUnevaluable,
           "常量无法解析为数值 → kUnevaluable");
  }

  // --- 非法模式 ----------------------------------------------------------
  {
    k::Motif m = ChainMotif(f);
    m.rule.pattern.var_types = {f.person};  // 长度与 query_vars 不符
    const auto r = q.CountRootedAndSatisfying(m, 0);
    Expect(r.rooted.status == k::MatchStatus::kUnevaluable,
           "var_types 长度不符 → kUnevaluable（半长会被静默当成无约束）");

    k::Motif m2 = ChainMotif(f);
    const auto r2 = q.CountRootedAndSatisfying(m2, 999);
    Expect(r2.rooted.status == k::MatchStatus::kUnevaluable,
           "root 越界 → kUnevaluable");

    k::Motif m3;  // query_vars 为空
    const auto r3 = q.CountRootedAndSatisfying(m3, 0);
    Expect(r3.rooted.status == k::MatchStatus::kUnevaluable,
           "空模式 → kUnevaluable");
  }

  // --- θ 部分绑定 --------------------------------------------------------
  {
    k::Motif m = ChainMotif(f);
    m.theta.entries.push_back({2, 2});  // 绑定 x2 = 顶点 2
    const auto r = q.CountRootedAndSatisfying(m, 0);
    Expect(r.rooted.count == 1, "θ 绑定 x2=2 后只剩 1 个匹配");

    // θ 与 root 冲突：θ 绑定 x0=3，但 root 参数给 0
    k::Motif m2 = ChainMotif(f);
    m2.theta.entries.push_back({0, 3});
    const auto r2 = q.CountRootedAndSatisfying(m2, 0);
    Expect(r2.rooted.status == k::MatchStatus::kUnevaluable,
           "θ 与 root 参数对同一变量给出不同顶点 → 矛盾输入，kUnevaluable");

    // root 覆盖 θ 对 root 变量的绑定：θ 里放的是同一个值，应当正常
    k::Motif m3 = ChainMotif(f);
    m3.theta.entries.push_back({0, 0});
    const auto r3 = q.CountRootedAndSatisfying(m3, 0);
    Expect(r3.rooted.status == k::MatchStatus::kComplete && r3.rooted.count == 2,
           "θ 与 root 一致时正常枚举");
  }

  // --- 否定的边原子 ------------------------------------------------------
  {
    // x0 --stake--> x1 --discloses--> x2，且 NOT x0 --member_of--> x1
    k::Motif m = ChainMotif(f);
    k::Atom neg;
    neg.body = k::EdgePredicate{0, 1, f.member_of};
    neg.negated = true;
    m.rule.pattern.antecedent.push_back(neg);

    // root=0：x1=1 时 member_of(0,1) 不存在 → 否定成立 → 保留
    //         x1=4 不满足 stake，所以只有 x1=1
    const auto r0 = q.CountRootedAndSatisfying(m, 0);
    Expect(r0.rooted.count == 2, "否定边原子成立时匹配保留");

    // 换成 NOT stake：所有匹配的 stake 边都存在 → 否定不成立 → 全排除
    k::Motif m2 = ChainMotif(f);
    k::Atom neg2;
    neg2.body = k::EdgePredicate{0, 1, f.stake};
    neg2.negated = true;
    m2.rule.pattern.antecedent.push_back(neg2);
    const auto r2 = q.CountRootedAndSatisfying(m2, 0);
    Expect(r2.rooted.status == k::MatchStatus::kComplete, "枚举仍穷尽");
    Expect(r2.satisfying.count == 0, "否定边原子不成立时 n_X = 0");
    Expect(r2.rooted.count > 0,
           "否定的边原子没有把候选生成整个剪掉（n_Q 仍 > 0）");
  }

  // --- 同态而非单射：自环 ------------------------------------------------
  {
    // x0 --self--> x0，根为 x0，类型 ORG
    k::Motif m;
    m.rule.pattern.query_vars = {S("y0")};
    m.rule.pattern.var_types = {f.org};
    m.rule.pattern.root_var = 0;
    k::Atom a;
    a.body = k::EdgePredicate{0, 0, f.self_};
    m.rule.pattern.antecedent = {a};

    const auto r1 = q.CountRootedAndSatisfying(m, 1);
    Expect(r1.rooted.count == 1, "自环匹配：同态允许 x0 == x1");
    const auto r4 = q.CountRootedAndSatisfying(m, 4);
    Expect(r4.rooted.count == 0, "顶点 4 无自环 → 0 匹配");
  }

  // --- 无边原子的模式：候选是全体同类型顶点 ------------------------------
  {
    k::Motif m;
    m.rule.pattern.query_vars = {S("z0")};
    m.rule.pattern.var_types = {f.fin};
    m.rule.pattern.root_var = 0;
    // antecedent 为空
    const auto r = q.CountRootedAndSatisfying(m, 2);
    Expect(r.rooted.count == 1, "无边原子时 root 自身就是唯一匹配");
    Expect(r.rooted.status == k::MatchStatus::kComplete, "穷尽");
  }

  // --- 预算截断 ----------------------------------------------------------
  {
    k::MatchOptions opt;
    opt.max_expansions = 1;
    const k::CpuMatchQuery tight(f.graph, f.controls, opt);
    const k::Motif m = ChainMotif(f);
    const auto r = tight.CountRootedAndSatisfying(m, 0);
    Expect(r.rooted.status == k::MatchStatus::kBudgetExceeded,
           "扩展预算耗尽 → kBudgetExceeded");
    Expect(!r.rooted.exhaustive(), "kBudgetExceeded 时 exhaustive() 为假");
    Expect(r.rooted.count <= 2, "count 是下界，不超过真实值");
  }

  // --- 成本计数供 Gate C 归因守恒 ---------------------------------------
  {
    const k::Motif m = ChainMotif(f);
    (void)q.CountRootedAndSatisfying(m, 0);
    Expect(q.last_expansions() > 0, "扩展次数被计数（kGraphOp 归因依据）");

    k::Motif m2 = ChainMotif(f);
    k::Atom cond;
    cond.body = k::AttributeCompare{2, f.amount, k::CompareOp::kGt, "50"};
    m2.rule.pattern.antecedent.push_back(cond);
    (void)q.CountRootedAndSatisfying(m2, 0);
    Expect(q.last_predicate_checks() > 0, "谓词检查次数被计数（kPredicateEval 归因依据）");
  }

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
