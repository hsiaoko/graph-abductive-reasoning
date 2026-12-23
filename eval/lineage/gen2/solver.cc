#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "rsi/kernel/solver_api.h"

namespace {

constexpr const char* kSolverVersion = "gen2-v1";

namespace k = rsi::kernel;

// 从 observation.facts 里把 head 的 src/dst 变量绑定到事实的端点。
// 契约 §4.1：anchor 是 goal condition 的宾语，不是主语；不要把 root 绑到 anchor
// 来当作 head 绑定。
void BindHeadFromFacts(const k::Rule& rule, const k::Observation& observation,
                       k::Motif* motif) {
  const auto* head = std::get_if<k::EdgePredicate>(&rule.head.body);
  if (head == nullptr) return;
  for (const std::string& fact : observation.facts) {
    k::VertexId src = k::kInvalidVertex;
    k::SymbolId label = k::kInvalidSymbol;
    k::VertexId dst = k::kInvalidVertex;
    if (!k::ParseEdgeFactId(fact, &src, &label, &dst)) continue;
    if (label != head->label) continue;
    if (!motif->theta.Binds(head->var_src)) {
      motif->theta.entries.emplace_back(head->var_src, src);
    }
    if (!motif->theta.Binds(head->var_dst)) {
      motif->theta.entries.emplace_back(head->var_dst, dst);
    }
  }
}

// 收集 grounding 下所有正边原子作为叶前提（契约 §4.2）。
void CollectLeafPremises(const k::Motif& motif, const k::Binding& grounding,
                         std::vector<std::string>* out) {
  for (const k::Atom& atom : motif.rule.pattern.antecedent) {
    if (atom.negated) continue;
    const auto* edge = std::get_if<k::EdgePredicate>(&atom.body);
    if (edge == nullptr) continue;
    const auto src = grounding.Lookup(edge->var_src);
    const auto dst = grounding.Lookup(edge->var_dst);
    if (!src.has_value() || !dst.has_value()) continue;
    out->push_back(k::EdgeFactId(*src, edge->label, *dst));
  }
}

// 计算 head 三元组键：head 谓词的 label 与 grounding 下 var_src/var_dst 的绑定值。
// 若 head 不是边谓词或变量未绑定，返回空串（视为不可去重，保留原行为）。
std::string HeadKey(const k::Rule& rule, const k::Binding& grounding) {
  const auto* head = std::get_if<k::EdgePredicate>(&rule.head.body);
  if (head == nullptr) return std::string();
  const auto src = grounding.Lookup(head->var_src);
  const auto dst = grounding.Lookup(head->var_dst);
  if (!src.has_value() || !dst.has_value()) return std::string();
  return k::EdgeFactId(*src, head->label, *dst);
}

// 静态匹配度打分：仅用于排序模板，不参与任何裁决。
// - head 标签在 observation.facts 中出现：+1000（能建立 head 绑定，最可能产出应用）
// - antecedent 中正边标签在 facts 中出现：每个 +10
// - antecedent 中负边标签在 facts 中出现：每个 +1（弱信号）
int StaticMatchScore(const k::Rule& rule, const k::Observation& observation) {
  int score = 0;
  const auto* head = std::get_if<k::EdgePredicate>(&rule.head.body);
  if (head != nullptr) {
    for (const std::string& fact : observation.facts) {
      k::VertexId src = k::kInvalidVertex;
      k::SymbolId label = k::kInvalidSymbol;
      k::VertexId dst = k::kInvalidVertex;
      if (!k::ParseEdgeFactId(fact, &src, &label, &dst)) continue;
      if (label == head->label) {
        score += 1000;
        break;
      }
    }
  }
  for (const k::Atom& atom : rule.pattern.antecedent) {
    const auto* edge = std::get_if<k::EdgePredicate>(&atom.body);
    if (edge == nullptr) continue;
    bool found = false;
    for (const std::string& fact : observation.facts) {
      k::VertexId src = k::kInvalidVertex;
      k::SymbolId label = k::kInvalidSymbol;
      k::VertexId dst = k::kInvalidVertex;
      if (!k::ParseEdgeFactId(fact, &src, &label, &dst)) continue;
      if (label == edge->label) {
        found = true;
        break;
      }
    }
    if (found) score += atom.negated ? 1 : 10;
  }
  return score;
}

}  // namespace

class GeneratedSolver final : public rsi::kernel::SolverBase {
 public:
  Identity identity() const noexcept override {
    Identity id;
    id.solver_version = kSolverVersion;
    id.prompt_version = "v0";
    id.kernel_abi_version = "v0";
    return id;
  }

  std::vector<std::unique_ptr<rsi::kernel::Metric>> MakeMetrics() override {
    return {};
  }

  rsi::kernel::Solution Run(rsi::kernel::SolverApi& api,
                            const rsi::kernel::Observation& observation) override {
    k::Solution solution;

    // 1. 取候选规则模板（唯一的假设来源）。
    k::GuidanceRequest greq;
    greq.kind = k::GuidanceRequest::Kind::kProposeTemplate;
    greq.goal_condition = observation.goal_condition;
    const k::GuidanceResponse gresp = api.RequestGuidance(greq);
    const std::vector<k::Rule>& raw_rules = gresp.proposed_rules;

    // 1b. 按与 observation.facts 的静态匹配度对模板排序（稳定排序，
    //     同分保持 guidance 原顺序）。目的：让最可能产出 kLocallyChecked
    //     application 的模板先被 Ground，避免无关模板把搜索预算烧光。
    std::vector<k::Rule> rules = raw_rules;
    {
      std::vector<std::pair<int, std::size_t>> order;
      order.reserve(rules.size());
      for (std::size_t i = 0; i < rules.size(); ++i) {
        order.emplace_back(StaticMatchScore(rules[i], observation), i);
      }
      // 稳定插入排序（模板数很小，避免引入 <algorithm> 之外的依赖）。
      for (std::size_t i = 1; i < order.size(); ++i) {
        std::pair<int, std::size_t> cur = order[i];
        std::size_t j = i;
        while (j > 0 && order[j - 1].first < cur.first) {
          order[j] = order[j - 1];
          --j;
        }
        order[j] = cur;
      }
      std::vector<k::Rule> sorted;
      sorted.reserve(rules.size());
      for (const auto& [score, idx] : order) {
        (void)score;
        sorted.push_back(std::move(rules[idx]));
      }
      rules = std::move(sorted);
    }

    // 已认证过的 head 三元组键集合：同一 head 三元组只保留第一条通过认证的链。
    std::vector<std::string> seen_head_keys;

    // 2. anchor × 模板：Ground → Certify → Assemble。
    for (const k::VertexId anchor : observation.anchors) {
      if (api.ledger().search_budget_exhausted()) break;

      for (const k::Rule& rule : rules) {
        if (api.ledger().search_budget_exhausted()) break;

        // a. 构造 Motif：先读 head 绑定，再退回 root 绑到 anchor。
        k::Motif motif;
        motif.rule = rule;
        motif.goal_condition = observation.goal_condition;
        BindHeadFromFacts(rule, observation, &motif);
        if (!motif.theta.Binds(rule.pattern.root_var)) {
          motif.theta.entries.emplace_back(rule.pattern.root_var, anchor);
        }

        // b. Ground。
        const k::GroundingResult ground = api.Ground(motif);
        if (!ground.ok) continue;

        // c. 对每个 kLocallyChecked 的 application 申请证书并组装。
        for (const auto& app : ground.applications) {
          if (api.ledger().search_budget_exhausted()) break;
          if (app.state != k::ApplicationState::kLocallyChecked) continue;

          // 去重：若该 head 三元组已认证过，跳过（不申请证书、不组装、不追加 claim）。
          const std::string head_key = HeadKey(rule, app.binding);
          if (!head_key.empty()) {
            bool already = false;
            for (const std::string& key : seen_head_keys) {
              if (key == head_key) {
                already = true;
                break;
              }
            }
            if (already) continue;
          }

          k::CertifyRequest creq;
          creq.application_id = app.application_id;
          creq.motif = motif;
          creq.grounding = app.binding;
          creq.target_anchor = anchor;
          CollectLeafPremises(motif, app.binding, &creq.leaf_premises);

          const k::CertifyResult cres = api.Certify(creq);
          if (!cres.ok) continue;
          if (cres.state != k::ApplicationState::kCertified) continue;
          if (!cres.certificate.valid()) continue;

          k::Chain chain;
          chain.steps.push_back(cres.certificate);
          chain.retained_motifs.push_back(motif);
          chain.target_anchor = anchor;

          const k::AssembleResult ares = api.Assemble(chain);
          if (!ares.ok) continue;
          if (ares.state != k::ApplicationState::kCertified) continue;
          if (!ares.certificate.valid()) continue;

          solution.certified_chains.push_back(chain);
          if (!head_key.empty()) {
            seen_head_keys.push_back(head_key);
          }

          // 合成 claim：文本即逐条拼接，偏移连续无缝（契约 §5 第 6 条）。
          k::Answer::Claim claim;
          claim.certificate = ares.certificate;
          claim.reading = rule.reading;
          claim.claim_text = "rule " + rule.template_id + " certifies anchor " +
                             std::to_string(anchor);
          claim.text_begin = solution.answer.text.size();
          claim.text_end = claim.text_begin + claim.claim_text.size();
          solution.answer.text.append(claim.claim_text);
          solution.answer.claims.push_back(claim);
        }
      }
    }

    // 3. 保守声明：没有依据就不声称唯一机制或完全认证。
    solution.answer.claims_unique_mechanism = false;
    solution.answer.claims_full_certification = false;

    // 4. 必须 Finalize，且返回的就是传给 Finalize 的那一份。
    api.Finalize(solution);
    return solution;
  }
};

extern "C" rsi::kernel::SolverBase* rsi_solver_create() {
  return new GeneratedSolver();
}
extern "C" void rsi_solver_destroy(rsi::kernel::SolverBase* p) { delete p; }
extern "C" const char* rsi_solver_version() { return kSolverVersion; }
