// K1 的行为测试。
//
// 重点覆盖三件事：
//   1. 结构分量确实从 certified_chains 派生，与 answer.text 无关
//      （这是「演化不能靠把答案写长来提分」那条保证的可执行形式）
//   2. 被撤销的证书不贡献答案内容
//   3. CompareFitness 是严格字典序，低位不能在高位接近时翻盘
#include <algorithm>
#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

#include "rsi/kernel/certificate.h"
#include "rsi/kernel/graph.h"
#include "rsi/kernel/k1.h"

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

void ExpectClose(double got, double want, const char* what) {
  const bool ok = (got - want) < 1e-9 && (want - got) < 1e-9;
  if (ok) {
    std::printf("  ok    %s（%.6f）\n", what, got);
  } else {
    std::printf("  FAIL  %s（得到 %.6f，期望 %.6f）\n", what, got, want);
    ++g_failures;
  }
}

k::SymbolTable g_sym;
k::SymbolId S(const char* n) { return g_sym.Intern(n); }

// 0(PERSON) --stake--> 1(ORG) --discloses--> 2(FIN)
//                          \--discloses--> 3(FIN)   （干扰项）
struct World {
  k::Graph graph;
  // CertificateStore 的第二个参数是**被掩掉的事实**，不是允许集。
  // E_O 现在隐式表示为「图里的边 − 掩码集」，本夹具不掩任何边。
  // 这里曾叫 evidence 并装着三条边的字面量，语义反转后等于把边全掩了，
  // 于是两跳都拿不到证书，K1 的每个分量都塌成 0——
  // 症状看起来像「K1 算错了」，真因在夹具。
  std::vector<std::string> masked;
  k::SymbolId person, org, fin, stake, discloses;
  // 叶前提与 Invalidate 的 cause 都用 Kernel 的 EdgeFactId 生成。
  // 手写字面量（"stake(0,1)"）不再是合法叶前提：LeafPremiseInEO 要先
  // ParseEdgeFactId、再查图里有没有这条边，字面量第一步就被拒。
  std::string ef_stake_01, ef_disc_12, ef_disc_13;

  World() {
    person = S("PERSON");
    org = S("ORG");
    fin = S("FIN_METRIC");
    stake = S("has_stake_in");
    discloses = S("discloses");
    // 必须在符号 intern 之后构造，故放构造函数体而不是成员初始化列表。
    masked = {};
    ef_stake_01 = k::EdgeFactId(0, stake, 1);
    ef_disc_12 = k::EdgeFactId(1, discloses, 2);
    ef_disc_13 = k::EdgeFactId(1, discloses, 3);
    graph.AddVertex(person);
    graph.AddVertex(org);
    graph.AddVertex(fin);
    graph.AddVertex(fin);
    graph.AddEdge(0, 1, stake);
    graph.AddEdge(1, 2, discloses);
    graph.AddEdge(1, 3, discloses);
    std::string err;
    Expect(graph.Finalize(&err), "World 图 Finalize 成功");
  }

  // 单条边规则的 motif，head 是该边。
  k::Motif EdgeMotif(k::SymbolId label, int src_var, int dst_var,
                     k::SymbolId src_type, k::SymbolId dst_type) const {
    k::Motif m;
    m.rule.pattern.query_vars = {S("u"), S("v")};
    m.rule.pattern.var_types = {src_type, dst_type};
    m.rule.pattern.root_var = 0;
    k::Atom a;
    a.body = k::EdgePredicate{src_var, dst_var, label};
    m.rule.pattern.antecedent = {a};
    m.rule.head.body = k::EdgePredicate{src_var, dst_var, label};
    m.rule.reading = k::Reading::kProposed;
    return m;
  }
};

// 登记并认证一条边应用，返回证书。
k::CertificateRef CertifyEdge(k::CertificateStore& store, const k::Motif& motif,
                              k::VertexId src, k::VertexId dst,
                              k::VertexId target, const std::string& leaf,
                              const std::string& app_id) {
  k::Binding grounding;
  grounding.entries = {{0, src}, {1, dst}};
  store.RegisterGroundedApplication(app_id, motif, grounding);
  k::CertifyRequest req;
  req.application_id = app_id;
  req.motif = motif;
  req.grounding = grounding;
  req.target_anchor = target;
  req.leaf_premises = {leaf};
  const auto result = store.Certify(req);
  return result.ok ? result.certificate : k::CertificateRef{};
}

}  // namespace

int main() {
  std::printf("K1\n");
  World w;
  k::CertificateStore store(w.graph, w.masked, w.graph.graph_version());

  const k::Motif stake_motif = w.EdgeMotif(w.stake, 0, 1, w.person, w.org);
  const k::Motif disc_motif = w.EdgeMotif(w.discloses, 0, 1, w.org, w.fin);

  const k::CertificateRef hop1 =
      CertifyEdge(store, stake_motif, 0, 1, 0, w.ef_stake_01, "a1");
  const k::CertificateRef hop2 =
      CertifyEdge(store, disc_motif, 1, 2, 0, w.ef_disc_12, "a2");
  Expect(hop1.valid() && hop2.valid(), "两跳都拿到证书");

  k::Chain chain;
  chain.target_anchor = 0;
  chain.steps = {hop1, hop2};
  chain.retained_motifs = {stake_motif, disc_motif};

  k::Solution solution;
  solution.certified_chains = {chain};
  // answer.text 刻意写成很长且与推理无关的文本。
  // 若 K1 的任何结构分量受它影响，下面关于「文本长度不影响分数」的断言就会红。
  solution.answer.text =
      "this is a very long answer text that mentions charles csco and apjc "
      "revenue many many many times, plus a lot of padding words that have "
      "nothing to do with the certified chains, repeated again and again and "
      "again to make the text deliberately longer than the golden answer so "
      "that any length-sensitive metric would show a difference here";

  k::Instance instance;
  instance.golden_path.nodes = {0, 1, 2};
  instance.golden_path.relations = {w.stake, w.discloses};
  instance.golden_path.entities = {
      {0, "charles", "Charles", 0, "PERSON"},
      {1, "csco", "CSCO", 1, "ORG"},
      {2, "apjc revenue", "APJC Revenue", 2, "FIN_METRIC"},
  };
  instance.observation.anchors = {0};

  k::K1Inputs inputs;
  inputs.solution = &solution;
  inputs.instance = &instance;
  inputs.certificates = &store;

  const k::K1Components k1 = k::ComputeK1(inputs);

  // --- 结构分量 ----------------------------------------------------------
  Expect(k1.entity_slots_total == 3, "golden 有 3 个实体槽");
  ExpectClose(k1.entity_coverage, 1.0, "三个 golden 实体都在派生顶点集里");
  Expect(k1.entity_slots_matched == 3, "命中 3 槽");

  ExpectClose(k1.path_precision, 1.0, "派生的 2 个三元组都在 golden 里");
  ExpectClose(k1.path_recall, 1.0, "golden 的 2 个三元组都被派生覆盖");
  ExpectClose(k1.path_f1, 1.0, "path F1 = 1.0");
  Expect(k1.matches_reference_path, "派生路径与参考路径完全相同");

  ExpectClose(k1.certified_target_coverage, 1.0,
              "唯一的 anchor 被认证链解释");
  Expect(k1.anchors_total == 1 && k1.anchors_certified == 1,
         "anchor 计数正确");

  // --- 文本长度不影响结构分量 --------------------------------------------
  //
  // 这是「K1 从认证链派生而不是比对 answer.text」那条设计决定的可执行形式。
  // 实测 corr(答案长度, 叙述 token F1) = +0.818，若结构分量也随文本长度变化，
  // 演化就会走向「把答案写长」而不是「把推理做对」。
  {
    k::Solution short_answer = solution;
    short_answer.answer.text = "csco";
    k::K1Inputs in_short = inputs;
    in_short.solution = &short_answer;
    const k::K1Components with_short = k::ComputeK1(in_short);
    Expect(with_short.entity_coverage == k1.entity_coverage &&
               with_short.path_f1 == k1.path_f1 &&
               with_short.certified_target_coverage ==
                   k1.certified_target_coverage,
           "答案从 60 词换成 1 词，三个结构分量完全不变");
  }

  // --- 部分匹配 ----------------------------------------------------------
  {
    k::Instance partial = instance;
    partial.golden_path.entities = {
        {0, "charles", "Charles", 0, "PERSON"},
        {1, "csco", "CSCO", 1, "ORG"},
        {2, "emea revenue", "EMEA Revenue", 999, "FIN_METRIC"},  // 不在链里
    };
    k::K1Inputs in2 = inputs;
    in2.instance = &partial;
    const k::K1Components r = k::ComputeK1(in2);
    ExpectClose(r.entity_coverage, 2.0 / 3.0, "两个槽命中 → 2/3");
    Expect(r.slot_matched.size() == 3 && r.slot_matched[0] == 1 &&
               r.slot_matched[1] == 1 && r.slot_matched[2] == 0,
           "逐槽命中标记正确");
  }

  // --- 派生多出一个三元组时 precision 下降 -------------------------------
  {
    const k::CertificateRef extra =
        CertifyEdge(store, disc_motif, 1, 3, 0, w.ef_disc_13, "a3");
    k::Solution wider = solution;
    k::Chain wide_chain = chain;
    wide_chain.steps = {hop1, hop2, extra};
    wider.certified_chains = {wide_chain};
    k::K1Inputs in3 = inputs;
    in3.solution = &wider;
    const k::K1Components r = k::ComputeK1(in3);
    ExpectClose(r.path_precision, 2.0 / 3.0, "多出 1 个三元组 → precision 2/3");
    ExpectClose(r.path_recall, 1.0, "recall 不受影响");
    Expect(!r.matches_reference_path, "不再等于参考路径");
    ExpectClose(r.entity_coverage, 1.0,
                "entity_coverage 是集合成员判定，多出的顶点不影响已命中的槽");
  }

  // --- 被撤销的证书不贡献答案内容 ---------------------------------------
  {
    store.Invalidate(w.ef_disc_12);
    const k::K1Components after = k::ComputeK1(inputs);
    Expect(after.entity_coverage < 1.0,
           "撤销 hop2 后 entity_coverage 下降（被撤销的证书不贡献顶点）");
    Expect(after.certified_target_coverage == 0.0,
           "链里有一步不再 certified → 该 anchor 不算被解释");
  }

  // --- 多原子 motif：派生三元组必须含前件，不能只含 head ----------------
  //
  // 上面所有用例的 motif 都是「单原子且 head 与前件是同一条边」，
  // 于是「只取 head」与「取 head + 全部正前件」两种实现给出相同结果，
  // 缺陷测不出来。本用例用一个 head ≠ 前件的 motif 把两者分开。
  //
  // 只取 head 的后果不是抽象的：head 就是 Observation 白送给 Solver 的
  // 目标事实（FinReflectKG 里它同时是被掩掉的那条边），
  // 于是 path_recall 被钉在 1/h（h = golden 跳数），
  // 实测真实数据上每案都是 precision=1.000 / recall=0.500，
  // 分数上限由 hop 分布决定而不是由 Solver 质量决定。
  {
    k::CertificateStore store2(w.graph, w.masked, w.graph.graph_version());

    // discloses(x0,x1) ← has_stake_in(x2,x0)
    k::Motif m;
    m.rule.pattern.query_vars = {S("x0"), S("x1"), S("x2")};
    m.rule.pattern.var_types = {w.org, w.fin, w.person};
    m.rule.pattern.root_var = 0;
    k::Atom prem;
    prem.body = k::EdgePredicate{2, 0, w.stake};  // has_stake_in(x2, x0)
    m.rule.pattern.antecedent = {prem};
    m.rule.head.body = k::EdgePredicate{0, 1, w.discloses};
    m.rule.reading = k::Reading::kProposed;
    m.rule.template_id = "stake_explains_discloses";

    k::Binding grounding;
    grounding.entries = {{0, 1}, {1, 2}, {2, 0}};  // x0=ORG1, x1=FIN2, x2=PERSON0
    store2.RegisterGroundedApplication("b1", m, grounding);
    k::CertifyRequest req;
    req.application_id = "b1";
    req.motif = m;
    req.grounding = grounding;
    req.target_anchor = 0;
    req.leaf_premises = {w.ef_stake_01};
    const auto cert = store2.Certify(req);
    Expect(cert.ok && cert.state == k::ApplicationState::kCertified,
           "多原子 motif 拿到证书");

    k::Chain c2;
    c2.target_anchor = 0;
    c2.steps = {cert.certificate};
    c2.retained_motifs = {m};
    k::Solution s2;
    s2.certified_chains = {c2};

    k::K1Inputs in5;
    in5.solution = &s2;
    in5.instance = &instance;  // golden = 0 --stake--> 1 --discloses--> 2
    in5.certificates = &store2;
    const k::K1Components r = k::ComputeK1(in5);

    // 只取 head 时这里是 precision 1.0 / recall 0.5 / f1 0.667。
    ExpectClose(r.path_precision, 1.0, "单条链的 2 个派生三元组都在 golden 里");
    ExpectClose(r.path_recall, 1.0,
                "前件三元组也被计入，故 golden 的 2 个三元组全覆盖"
                "（只取 head 会停在 0.5）");
    ExpectClose(r.path_f1, 1.0, "path F1 = 1.0");
    Expect(r.matches_reference_path, "单条多原子链即可复现参考路径");
    ExpectClose(r.entity_coverage, 1.0, "三个槽全命中");

    const k::DerivedAnswer d = k::DeriveFromChains(s2, store2);
    Expect(d.triples.size() == 2, "派生出 2 个三元组（head + 前件），不是 1 个");
    Expect(std::find(d.triples.begin(), d.triples.end(),
                     std::make_tuple(k::VertexId{0}, w.stake, k::VertexId{1})) !=
               d.triples.end(),
           "派生集含**前件**三元组 (0, has_stake_in, 1)");
  }

  // --- 负前件不得计入派生三元组 -----------------------------------------
  //
  // negated 的边原子断言该边**不**成立。把它当派生三元组会凭空造出
  // 一条图里没有的边，而那条边若恰好在 golden 里，precision 与 recall
  // 会一起虚高——凭空造的边居然加分。
  {
    k::CertificateStore store3(w.graph, w.masked, w.graph.graph_version());
    k::Motif m;
    m.rule.pattern.query_vars = {S("x0"), S("x1")};
    m.rule.pattern.var_types = {w.org, w.fin};
    m.rule.pattern.root_var = 0;
    k::Atom neg;
    neg.negated = true;
    neg.body = k::EdgePredicate{0, 1, w.stake};  // ¬has_stake_in(x0,x1)
    m.rule.pattern.antecedent = {neg};
    m.rule.head.body = k::EdgePredicate{0, 1, w.discloses};
    m.rule.reading = k::Reading::kProposed;

    k::Binding grounding;
    grounding.entries = {{0, 1}, {1, 2}};
    store3.RegisterGroundedApplication("c1", m, grounding);
    k::CertifyRequest req;
    req.application_id = "c1";
    req.motif = m;
    req.grounding = grounding;
    req.target_anchor = 0;
    // 无正前件 → 无叶前提。
    const auto cert = store3.Certify(req);
    if (cert.ok && cert.state == k::ApplicationState::kCertified) {
      k::Chain c3;
      c3.target_anchor = 0;
      c3.steps = {cert.certificate};
      c3.retained_motifs = {m};
      k::Solution s3;
      s3.certified_chains = {c3};
      const k::DerivedAnswer d = k::DeriveFromChains(s3, store3);
      Expect(d.triples.size() == 1,
             "只有 head 计入；负前件不产生派生三元组");
      Expect(std::find(d.triples.begin(), d.triples.end(),
                       std::make_tuple(k::VertexId{1}, w.stake,
                                       k::VertexId{2})) == d.triples.end(),
             "被否定的那条边没有出现在派生集里");
    } else {
      Expect(false, "无正前件的 motif 应当可以认证（本用例的前提不成立）");
    }
  }

  // --- 空输入 ------------------------------------------------------------
  {
    const k::K1Components none = k::ComputeK1(k::K1Inputs{});
    Expect(none.entity_coverage == 0.0 && none.path_f1 == 0.0,
           "空输入返回全 0 而不是崩溃");
    Expect(!none.has_golden, "空输入的 has_golden 为假");

    k::Instance no_golden;
    no_golden.observation.anchors = {0};
    k::K1Inputs in4;
    in4.solution = &solution;
    in4.instance = &no_golden;
    in4.certificates = &store;
    const k::K1Components r = k::ComputeK1(in4);
    Expect(r.entity_slots_total == 0 && r.entity_coverage == 0.0,
           "无 golden 的案返回 0（调用方据此判断不可评分）");
    // has_golden 是「全 0」与「有 golden 但一分未得」的唯一区分依据：
    // 只看分量是否全 0 推断不出来，因为一个全错的 Solver 同样全 0。
    Expect(!r.has_golden, "无 golden 时 has_golden 为假");
    Expect(inputs.instance != nullptr && k::ComputeK1(inputs).has_golden,
           "有 golden 时 has_golden 为真");
  }

  // --- CompareFitness 的严格字典序 --------------------------------------
  //
  // 一律用**具名字段**初始化，不用位置初始化 FitnessKey{a, b, c}。
  // 位置初始化在字段改序时会静默换义：2026-12-23 把第一键从
  // entity_coverage 换成 path_f1 时同时调换了字段声明顺序，
  // 若这里写的是 {0.80, 0.10, 100.0}，改序后它表达的就是另一个键，
  // 而断言可能照样通过——那正是改序最该被测出来的地方。
  {
    auto Key = [](double f1, double cov, double cost) {
      k::FitnessKey k;
      k.path_f1 = f1;
      k.entity_coverage = cov;
      k.cost = cost;
      return k;
    };

    // 第一键：path_f1
    const k::FitnessKey a = Key(/*f1=*/0.99, /*cov=*/0.10, /*cost=*/100.0);
    const k::FitnessKey b = Key(/*f1=*/0.10, /*cov=*/0.99, /*cost=*/1.0);
    Expect(k::CompareFitness(a, b) < 0,
           "path_f1 高者胜，即使 entity_coverage 与 cost 都更差");
    Expect(k::CompareFitness(b, a) > 0, "反向比较一致");

    // 这条正是 2026-12-23 改序要修的情形：naive「全吐」策略 coverage 最高
    // （实测 0.6322）但 f1 最低（0.1922），改序前它恒胜，
    // 于是 143 个格点里 0 个能超过起点，主键没有梯度。
    const k::FitnessKey greedy = Key(/*f1=*/0.1922, /*cov=*/0.6322, 258.0);
    const k::FitnessKey dedup = Key(/*f1=*/0.3879, /*cov=*/0.5230, 189.0);
    Expect(k::CompareFitness(dedup, greedy) < 0,
           "「广泛探索 + 每个目标留一条解释」胜过「全都吐出来」"
           "（改序前这条会红：coverage 0.5230 < 0.6322）");

    // 第二键：entity_coverage
    const k::FitnessKey c = Key(0.50, 0.80, 100.0);
    const k::FitnessKey d = Key(0.50, 0.40, 1.0);
    Expect(k::CompareFitness(c, d) < 0,
           "path_f1 相同时 entity_coverage 高者胜，即使 cost 更差");

    // 第三键：cost
    const k::FitnessKey e = Key(0.50, 0.80, 10.0);
    const k::FitnessKey f = Key(0.50, 0.80, 20.0);
    Expect(k::CompareFitness(e, f) < 0, "前两位相同时 cost 低者胜");
    Expect(k::CompareFitness(e, e) == 0, "完全相同的键等价");

    // 权重合成会翻盘的情形：0.9*a + 0.1*b 下 b 的 coverage 优势能盖过
    // a 的 path_f1 优势。字典序不会。
    const k::FitnessKey g = Key(1.00, 0.50, 0.0);
    const k::FitnessKey h = Key(0.00, 0.51, 0.0);
    Expect(k::CompareFitness(g, h) < 0,
           "path_f1 的优势不能被 entity_coverage 的任意优势翻盘");
  }

  // --- MakeFitnessKey ----------------------------------------------------
  {
    k::K1Components c;
    c.entity_coverage = 0.75;
    c.path_f1 = 0.25;
    const k::FitnessKey key = k::MakeFitnessKey(c, 42.0);
    Expect(key.entity_coverage == 0.75 && key.path_f1 == 0.25 &&
               key.cost == 42.0,
           "MakeFitnessKey 把三个分量装到**对应名字**的字段上"
           "（字段声明顺序改了也不会串位）");
  }

  std::printf("\n%s（失败 %d 项）\n", g_failures == 0 ? "全部通过" : "存在失败",
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
