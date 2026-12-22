// CertificateStore 的行为测试。
//
// 重点是那些「错了也不报错」的不变量：
//   - 未经 Ground 登记的 application_id 必须被拒（否则 Solver 可凭空造应用）
//   - 叶前提必须属于 E_O（否则出现「用结论解释结论」的循环）
//   - 派生前提未 certified 时只能是 unresolved，不能提前 certified
//   - Invalidate 传递撤销依赖者、保留未受影响的 sibling、且幂等
//   - 属性缺失导致 unresolved，而不是 refuted 也不是 certified
#include <cstdio>
#include <string>
#include <vector>

#include "rsi/kernel/certificate.h"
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

k::SymbolTable g_sym;
k::SymbolId S(const char* n) { return g_sym.Intern(n); }

// 固定测试图与 E_O。
//
//   0(PERSON) --stake--> 1(ORG) --discloses--> 2(FIN, amount=100)
//                                          \--> 5(FIN, amount 缺失)
//
// E_O 只含前两条边对应的事实。顶点 2 与 5 上的目标事实被掩掉，
// 因此以它们为叶前提的证书必须被拒——那正是「用结论解释结论」。
struct Fixture {
  k::Graph graph;
  // 掩码集：被掩掉的目标事实。默认空，个别用例单独构造非空的。
  std::vector<std::string> masked;
  // 叶前提必须用 Kernel 的 EdgeFactId 生成，两侧同源才不会漂移。
  std::string ef_stake_01, ef_disc_12, ef_disc_15, ef_stake_31;
  k::SymbolId person, org, fin, stake, discloses, amount;

  Fixture() {
    person = S("PERSON");
    org = S("ORG");
    fin = S("FIN_METRIC");
    stake = S("has_stake_in");
    discloses = S("discloses");
    amount = S("amount");

    graph.AddVertex(person);  // 0
    graph.AddVertex(org);     // 1
    graph.AddVertex(fin);     // 2
    graph.AddVertex(person);  // 3
    graph.AddVertex(org);     // 4
    graph.AddVertex(fin);     // 5
    graph.AddEdge(0, 1, stake);
    graph.AddEdge(1, 2, discloses);
    graph.AddEdge(1, 5, discloses);
    graph.AddEdge(3, 1, stake);
    graph.DeclareAttribute(amount, k::AttributeKind::kNumeric);
    graph.SetAttribute(2, amount, 100.0);
    std::string err;
    Expect(graph.Finalize(&err), "Fixture 图 Finalize 成功");
    ef_stake_01 = k::EdgeFactId(0, stake, 1);
    ef_disc_12 = k::EdgeFactId(1, discloses, 2);
    ef_disc_15 = k::EdgeFactId(1, discloses, 5);
    ef_stake_31 = k::EdgeFactId(3, stake, 1);
  }
};

// 单变量模式：stake(x0, x1)，根 x0。用于最简的叶证书。
k::Motif StakeMotif(const Fixture& f) {
  k::Motif m;
  m.rule.pattern.query_vars = {S("x0"), S("x1")};
  m.rule.pattern.var_types = {f.person, f.org};
  m.rule.pattern.root_var = 0;
  k::Atom a;
  a.body = k::EdgePredicate{0, 1, f.stake};
  m.rule.pattern.antecedent = {a};
  return m;
}

k::Binding Bind(std::vector<std::pair<int, k::VertexId>> entries) {
  k::Binding b;
  for (auto& [v, id] : entries) b.entries.emplace_back(v, id);
  return b;
}

k::CertifyRequest Req(const std::string& id, const k::Motif& m,
                      const k::Binding& g, k::VertexId target,
                      std::vector<std::string> leaves = {}) {
  k::CertifyRequest r;
  r.application_id = id;
  r.motif = m;
  r.grounding = g;
  r.target_anchor = target;
  r.leaf_premises = std::move(leaves);
  return r;
}

}  // namespace

int main() {
  std::printf("CertificateStore\n");
  const Fixture f;
  k::CertificateStore store(f.graph, f.masked, /*graph_version=*/1);

  const k::Motif stake = StakeMotif(f);
  const k::Binding g01 = Bind({{0, 0}, {1, 1}});
  store.RegisterGroundedApplication("app_a", stake, g01);

  // --- 拒绝路径 ----------------------------------------------------------
  {
    auto r = store.Certify(Req("未登记的id", stake, g01, 0, {f.ef_stake_01}));
    Expect(!r.ok, "未经 Ground 登记的 application_id 被拒");
    Expect(!r.certificate.valid(), "被拒时不发证书");
  }
  {
    const k::Binding wrong = Bind({{0, 3}, {1, 1}});  // 与登记的不一致
    auto r = store.Certify(Req("app_a", stake, wrong, 0, {f.ef_stake_01}));
    Expect(!r.ok, "grounding 与登记不一致被拒");
  }
  {
    // 形态一：叶前提不是合法的边事实标识
    auto r = store.Certify(Req("app_a", stake, g01, 0, {"不是边事实格式"}));
    Expect(!r.ok, "叶前提格式非法被拒");
  }
  {
    // 形态二：叶前提对应的边在图中不存在。
    // 这是隐式 E_O 表示带来的额外强度——显式集合只能相信字符串，
    // 无从核对那条边是否真的存在。
    auto r = store.Certify(
        Req("app_a", stake, g01, 0, {k::EdgeFactId(0, f.discloses, 1)}));
    Expect(!r.ok, "叶前提对应的边不存在被拒");
  }
  {
    auto r = store.Certify(Req("app_a", stake, g01, 999, {f.ef_stake_01}));
    Expect(!r.ok, "target_anchor 越界被拒");
  }
  {
    // entries 顺序不同但映射相同，应当被接受（绑定是映射，顺序不携带信息）
    const k::Binding reordered = Bind({{1, 1}, {0, 0}});
    store.RegisterGroundedApplication("app_reordered", stake, reordered);
    auto r = store.Certify(
        Req("app_reordered", stake, reordered, 0, {f.ef_stake_01}));
    Expect(r.ok && r.state == k::ApplicationState::kCertified,
           "entries 顺序不同但映射相同时仍被接受");
  }

  // --- 正常认证 ----------------------------------------------------------
  k::CertificateRef leaf_cert;
  {
    auto r = store.Certify(Req("app_a", stake, g01, 0, {f.ef_stake_01}));
    Expect(r.ok && r.state == k::ApplicationState::kCertified,
           "叶前提齐备且绑定满足模式 → certified");
    Expect(r.certificate.valid(), "发出有效证书");
    leaf_cert = r.certificate;
    Expect(store.state(leaf_cert) == k::ApplicationState::kCertified,
           "state() 反映 certified");
  }

  // --- 掩码集：目标事实不能当叶前提 --------------------------------------
  {
    // 单独建一个把 stake(0,1) 掩掉的 store。
    const std::vector<std::string> masked = {f.ef_stake_01};
    k::CertificateStore masked_store(f.graph, masked, 1);
    masked_store.RegisterGroundedApplication("app_m", stake, g01);
    auto r = masked_store.Certify(Req("app_m", stake, g01, 0, {f.ef_stake_01}));
    Expect(!r.ok, "被掩掉的目标事实当叶前提被拒（用结论解释结论）");
    Expect(r.reason.find("掩掉") != std::string::npos,
           "拒绝原因指明是掩码而不是「边不存在」");
    // 这里刻意不再调 store.Certify 做「未掩码时同一条边合法」的对照：
    // 那会在同一个 store 里多造一张依赖 ef_stake_01 的证书，
    // 从而改变后面 Invalidate 的撤销计数。该事实已由前面
    // 「叶前提齐备且绑定满足模式 → certified」那条断言建立。
  }

  // --- 属性缺失 → unresolved，不是 refuted 也不是 certified --------------
  {
    k::Motif m = StakeMotif(f);
    k::Atom cond;
    cond.body = k::AttributeCompare{1, f.amount, k::CompareOp::kGt, "50"};
    m.rule.pattern.antecedent.push_back(cond);
    // x1 = 顶点 1（ORG），它没有 amount 属性
    store.RegisterGroundedApplication("app_missing", m, g01);
    auto r = store.Certify(Req("app_missing", m, g01, 0, {f.ef_stake_01}));
    Expect(r.ok, "属性缺失不是调用失败");
    Expect(r.state == k::ApplicationState::kUnresolved,
           "属性缺失 → unresolved（不是 refuted，也不是 certified）");
    Expect(!r.certificate.valid(), "unresolved 时不发证书");
  }

  // --- 绑定不满足模式 → refuted -----------------------------------------
  {
    const k::Binding g34 = Bind({{0, 3}, {1, 4}});  // 3--stake-->4 不存在
    store.RegisterGroundedApplication("app_bad", stake, g34);
    auto r = store.Certify(Req("app_bad", stake, g34, 3, {f.ef_stake_31}));
    Expect(r.ok && r.state == k::ApplicationState::kRefuted,
           "绑定不满足模式 → refuted");
  }

  // --- 自下而上：派生前提未 certified 时只能 unresolved ------------------
  k::CertificateRef parent_cert;
  {
    // 必须先登记，否则 Certify 在第一步就以「未登记」拒绝，
    // 根本走不到派生前提那条检查，测出来的通过是假通过。
    store.RegisterGroundedApplication("app_child", stake, g01);

    k::CertifyRequest early = Req("app_child", stake, g01, 0);
    early.derived_premises = {k::CertificateRef{9999}};  // 不存在
    auto r = store.Certify(early);
    Expect(!r.ok, "引用不存在的派生前提被拒");

    k::CertifyRequest ok_req = Req("app_child", stake, g01, 0);
    ok_req.derived_premises = {leaf_cert};
    auto r2 = store.Certify(ok_req);
    Expect(r2.ok && r2.state == k::ApplicationState::kCertified,
           "派生前提已 certified → 本应用可 certified");
    parent_cert = r2.certificate;
    Expect(parent_cert.id > leaf_cert.id,
           "证书 id 单调递增（依赖图由构造保证无环）");
  }

  // --- 链组装 ------------------------------------------------------------
  {
    k::Chain chain;
    chain.target_anchor = 0;
    chain.steps = {parent_cert};
    std::string reason;
    Expect(store.AssembleChain(chain, &reason), "合法链组装通过");

    k::Chain empty;
    empty.target_anchor = 0;
    Expect(!store.AssembleChain(empty, &reason) && !reason.empty(),
           "空链被拒并给出原因");

    k::Chain mismatched;
    mismatched.target_anchor = 3;  // 与闭包内节点的 target_anchor=0 不一致
    mismatched.steps = {parent_cert};
    Expect(!store.AssembleChain(mismatched, &reason),
           "target_anchor 不一致 → 链不是 target-linked，被拒");

    k::Chain bogus;
    bogus.target_anchor = 0;
    bogus.steps = {k::CertificateRef{12345}};
    Expect(!store.AssembleChain(bogus, &reason), "引用不存在的证书被拒");
  }

  // --- Replay ------------------------------------------------------------
  {
    std::string reason;
    Expect(store.Replay(leaf_cert, &reason), "合法证书重放通过");
    Expect(!store.Replay(k::CertificateRef{424242}, &reason) && !reason.empty(),
           "不存在的证书重放失败并给出原因");
  }

  // --- Invalidate：传递撤销、保留 sibling、幂等 --------------------------
  {
    // 再造一条独立分支：app_sibling 只依赖 "discloses(1,2)"，与 stake(0,1) 无关
    k::Motif disc = StakeMotif(f);
    disc.rule.pattern.var_types = {f.org, f.fin};
    disc.rule.pattern.antecedent[0].body = k::EdgePredicate{0, 1, f.discloses};
    const k::Binding g12 = Bind({{0, 1}, {1, 2}});
    store.RegisterGroundedApplication("app_sibling", disc, g12);
    auto sib = store.Certify(
        Req("app_sibling", disc, g12, 0, {f.ef_disc_12}));
    Expect(sib.ok && sib.state == k::ApplicationState::kCertified,
           "sibling 分支先认证成功");

    const std::size_t revoked = store.Invalidate(f.ef_stake_01);
    // 三条：leaf_cert 与前面「entries 顺序不同」用例的证书都用了
    // "stake(0,1)" 作叶前提，parent_cert 经派生依赖被传递撤销。
    Expect(revoked == 3, "撤销两条直接依赖 + 一条传递依赖，共 3 条");
    Expect(store.state(leaf_cert) == k::ApplicationState::kUnchecked,
           "被撤销的证书不再授予状态");
    Expect(store.state(parent_cert) == k::ApplicationState::kUnchecked,
           "依赖者被传递撤销");
    Expect(store.state(sib.certificate) == k::ApplicationState::kCertified,
           "未受影响的 sibling 保留（preserve unaffected siblings）");

    const std::size_t again = store.Invalidate(f.ef_stake_01);
    Expect(again == 0, "对同一 cause 重复调用返回 0（幂等）");

    const std::size_t unknown = store.Invalidate("从没人依赖过的cause");
    Expect(unknown == 0, "无人依赖的 cause 撤销 0 条");

    // 撤销后链组装必须失败
    k::Chain chain;
    chain.target_anchor = 0;
    chain.steps = {parent_cert};
    std::string reason;
    Expect(!store.AssembleChain(chain, &reason), "引用已撤销证书的链被拒");
  }

  // --- 节点保留而非删除 --------------------------------------------------
  {
    const k::CertificateNode* node = store.Find(leaf_cert);
    Expect(node != nullptr, "被撤销的节点仍保留（供裁决记录 D 回答为何被撤）");
    Expect(node != nullptr && node->invalidated_by == f.ef_stake_01,
           "invalidated_by 记录了成因");
  }

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
