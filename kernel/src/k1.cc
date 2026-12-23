#include "rsi/kernel/k1.h"

#include <algorithm>
#include <set>
#include <tuple>
#include <variant>

namespace rsi::kernel {
DerivedAnswer DeriveFromChains(const Solution& solution,
                               const CertificateStore& certificates) {
  std::set<VertexId> vertices;
  std::set<std::tuple<VertexId, SymbolId, VertexId>> triples;

  for (const Chain& chain : solution.certified_chains) {
    for (const CertificateRef ref : chain.steps) {
      const CertificateNode* node = certificates.Find(ref);
      // 已撤销的证书不再授予任何状态，因此也不贡献答案内容。
      // 漏掉这条会让一次 Invalidate 之后 K1 仍然按撤销前的链打分。
      if (node == nullptr || !node->invalidated_by.empty()) continue;

      for (const auto& [var, id] : node->grounding.entries) {
        (void)var;
        vertices.insert(id);
      }
      // 该证书断言的三元组 = head + 所有**正**边前件，都在 grounding 下求值。
      //
      // 只取 head 会丢掉机制，而机制正是溯因推理的答案。head 就是
      // Observation 交给 Solver 的目标事实本身（FinReflectKG 里它同时是
      // 被掩掉的那条边，实测 300/300），所以只比 head 等于在测
      // 「有没有把已知结论复述一遍」，那部分分数是白送的。
      //
      // 更要紧的是它给 path_recall 装了系统性天花板：h 跳 golden 路径下，
      // 单 motif 链最多贡献 1 个三元组，recall ≤ 1/h。实测 2-hop 184 案、
      // 3-hop 116 案，于是 mean path_f1 的上限由 hop 分布决定，
      // 而不是由 Solver 质量决定——两个变体的分数差可能只来自
      // 它们碰巧被分到了哪些案。
      //
      // 取正前件、不取负前件：negated 的边原子断言的是该边**不**成立，
      // 把它当派生三元组会凭空造出一条图里没有的边，反而抬高 precision。
      const auto add_edge = [&](const EdgePredicate& e) {
        const auto src = node->grounding.Lookup(e.var_src);
        const auto dst = node->grounding.Lookup(e.var_dst);
        if (src.has_value() && dst.has_value()) {
          triples.emplace(*src, e.label, *dst);
        }
      };
      if (const auto* e =
              std::get_if<EdgePredicate>(&node->motif.rule.head.body)) {
        add_edge(*e);
      }
      for (const Atom& atom : node->motif.rule.pattern.antecedent) {
        if (atom.negated) continue;
        if (const auto* e = std::get_if<EdgePredicate>(&atom.body)) {
          add_edge(*e);
        }
      }
    }
    // retained_motifs 的 θ 是部分绑定，也贡献顶点。
    for (const Motif& motif : chain.retained_motifs) {
      for (const auto& [var, id] : motif.theta.entries) {
        (void)var;
        vertices.insert(id);
      }
    }
    if (chain.target_anchor >= 0) vertices.insert(chain.target_anchor);
  }

  DerivedAnswer out;
  out.vertices.assign(vertices.begin(), vertices.end());
  out.triples.assign(triples.begin(), triples.end());
  return out;
}

K1Components ComputeK1(const K1Inputs& inputs) {
  K1Components k1;
  if (inputs.solution == nullptr || inputs.instance == nullptr ||
      inputs.certificates == nullptr) {
    return k1;  // 全 0；调用方据 has_golden 判断这一案是否可评分
  }
  const Instance& instance = *inputs.instance;
  if (instance.golden_path.entities.empty() &&
      instance.golden_path.nodes.empty()) {
    return k1;  // 被排除的案没有 golden，has_golden 保持 false
  }
  // 走到这里说明这一案可评分。has_golden 必须在**任何分量计算之前**置真：
  // 一个有 golden 但全错的 Solver 会得到全 0 的分量，
  // 与「没有 golden」的全 0 只能靠这个标志区分。
  k1.has_golden = true;

  const DerivedAnswer derived =
      DeriveFromChains(*inputs.solution, *inputs.certificates);
  const std::set<VertexId> derived_vertices(derived.vertices.begin(),
                                            derived.vertices.end());

  // --- entity_coverage ---
  // 集合成员判定而不是逐位置比对：链的长度与顺序不必与 golden 一致
  // （论文允许 valid target-linked alternatives），逐位置比对会把
  // 「路径不同但合法」的替代解释判成 0 分。
  // 结构是否正确由 path_f1 负责，两者在字典序里分工。
  const auto& gold_entities = instance.golden_path.entities;
  k1.entity_slots_total = gold_entities.size();
  k1.slot_matched.assign(gold_entities.size(), 0);
  for (std::size_t i = 0; i < gold_entities.size(); ++i) {
    const VertexId v = gold_entities[i].vertex;
    if (v >= 0 && derived_vertices.count(v) != 0) {
      k1.slot_matched[i] = 1;
      ++k1.entity_slots_matched;
    }
  }
  k1.entity_coverage =
      k1.entity_slots_total == 0
          ? 0.0
          : static_cast<double>(k1.entity_slots_matched) /
                static_cast<double>(k1.entity_slots_total);

  // --- path_f1 ---
  // golden 三元组由 nodes 与 relations 交错给出：
  //   nodes[i] --relations[i]--> nodes[i+1]
  const auto& gn = instance.golden_path.nodes;
  const auto& gr = instance.golden_path.relations;
  std::set<std::tuple<VertexId, SymbolId, VertexId>> gold_triples;
  for (std::size_t i = 0; i + 1 < gn.size() && i < gr.size(); ++i) {
    if (gn[i] >= 0 && gn[i + 1] >= 0 && gr[i] >= 0) {
      gold_triples.emplace(gn[i], gr[i], gn[i + 1]);
    }
  }
  const std::set<std::tuple<VertexId, SymbolId, VertexId>> derived_triples(
      derived.triples.begin(), derived.triples.end());

  std::vector<std::tuple<VertexId, SymbolId, VertexId>> common;
  std::set_intersection(derived_triples.begin(), derived_triples.end(),
                        gold_triples.begin(), gold_triples.end(),
                        std::back_inserter(common));
  const double inter = static_cast<double>(common.size());
  k1.path_precision =
      derived_triples.empty() ? 0.0 : inter / static_cast<double>(derived_triples.size());
  k1.path_recall =
      gold_triples.empty() ? 0.0 : inter / static_cast<double>(gold_triples.size());
  k1.path_f1 = (k1.path_precision + k1.path_recall) == 0.0
                   ? 0.0
                   : 2.0 * k1.path_precision * k1.path_recall /
                         (k1.path_precision + k1.path_recall);
  k1.matches_reference_path =
      !gold_triples.empty() && derived_triples == gold_triples;

  // valid_alternative_accepted 刻意不在这里定：它等价于「K2 通过且
  // target-linked 但路径与 reference 不同」，而 K1 拿不到 K2 的结果。
  // 由 harness 在同时持有两者时填写。

  // --- certified target coverage ---
  // cov(C,O) = |R_C| / |A|，R_C 是被认证链解释到的锚点集合。
  // 用「某条认证链的 target_anchor」判定，而不是「锚点出现在派生顶点里」：
  // 后者会把只是路过该顶点的链也算成解释了它。
  const auto& anchors = instance.observation.anchors;
  k1.anchors_total = anchors.size();
  std::set<VertexId> covered;
  for (const Chain& chain : inputs.solution->certified_chains) {
    bool all_certified = !chain.steps.empty();
    for (const CertificateRef ref : chain.steps) {
      if (inputs.certificates->state(ref) != ApplicationState::kCertified) {
        all_certified = false;
        break;
      }
    }
    if (all_certified && chain.target_anchor >= 0) {
      covered.insert(chain.target_anchor);
    }
  }
  for (const VertexId a : anchors) {
    if (covered.count(a) != 0) ++k1.anchors_certified;
  }
  k1.certified_target_coverage =
      k1.anchors_total == 0
          ? 0.0
          : static_cast<double>(k1.anchors_certified) /
                static_cast<double>(k1.anchors_total);

  // 叙述 token F1 不在此计算，见 k1.h 的说明与 eval/answer_metrics.py。
  return k1;
}

FitnessKey MakeFitnessKey(const K1Components& k1, double cost) noexcept {
  FitnessKey key;
  key.entity_coverage = k1.entity_coverage;
  key.path_f1 = k1.path_f1;
  key.cost = cost;
  return key;
}

int CompareFitness(const FitnessKey& a, const FitnessKey& b) noexcept {
  // 用精确相等而不是 epsilon：字典序要求严格全序，
  // 而带 epsilon 的比较不满足传递性（a≈b、b≈c 推不出 a≈c），
  // 会让排序结果依赖比较顺序。
  //
  // 顺序 path_f1 → entity_coverage → cost。理由与实测见 harness_api.h 的
  // FitnessKey 注释：entity_coverage 是只测 recall 的成员判定，对链数严格
  // 单调递增，放在第一键会让「全都吐出来」构造性地成为最优解
  // （G2 穷举 143 个格点，coverage 严格超过 naive 起点的候选数 = 0），
  // 而 path_f1 是内点最优的平衡指标。
  if (a.path_f1 != b.path_f1) return a.path_f1 > b.path_f1 ? -1 : 1;
  if (a.entity_coverage != b.entity_coverage) {
    return a.entity_coverage > b.entity_coverage ? -1 : 1;
  }
  if (a.cost != b.cost) return a.cost < b.cost ? -1 : 1;
  return 0;
}

}  // namespace rsi::kernel
