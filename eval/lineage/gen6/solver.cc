#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "rsi/kernel/solver_api.h"

namespace {

constexpr const char* kSolverVersion = "gen6-v1";

namespace k = rsi::kernel;

// 单次 Ground 的最小有效成本估计（graph_op）。
constexpr double kMinGroundCostGraphOp = 953.4;

// 多跳链的最大跳数（诊断：golden 路径 3 跳占 116/300）。
constexpr int kMaxChainHops = 3;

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

// 多跳扩展：把上一跳 head 三元组的 dst 作为下一跳 head 的 src 绑定，
// 并清掉该变量旧的绑定（若存在）以免 θ 自相矛盾（契约 §4.1 的 Binds 判重）。
// 返回 false 表示无法构造下一跳（head 非边谓词或上一跳 dst 未绑定）。
bool BindChainExtension(const k::Rule& rule, const k::Binding& prev_grounding,
                        k::Motif* motif) {
  const auto* head = std::get_if<k::EdgePredicate>(&rule.head.body);
  if (head == nullptr) return false;
  const auto prev_dst = prev_grounding.Lookup(head->var_dst);
  if (!prev_dst.has_value()) return false;

  // 移除 var_src 上的旧绑定，再绑到上一跳的 dst。
  std::vector<std::pair<std::int32_t, k::VertexId>> kept;
  kept.reserve(motif->theta.entries.size());
  for (const auto& entry : motif->theta.entries) {
    if (entry.first == head->var_src) continue;
    kept.push_back(entry);
  }
  motif->theta.entries.swap(kept);
  motif->theta.entries.emplace_back(head->var_src, *prev_dst);
  return true;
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
    const std::vector<k::Rule>& rules = gresp.proposed_rules;

    // 已认证过的 head 三元组键集合：同一 head 三元组只保留第一条通过认证的链。
    std::vector<std::string> seen_head_keys;

    // 2. anchor × 模板：Ground → Certify → (多跳扩展) → Assemble。
    for (const k::VertexId anchor : observation.anchors) {
      if (api.ledger().search_budget_exhausted()) break;

      for (const k::Rule& rule : rules) {
        if (api.ledger().search_budget_exhausted()) break;
        if (api.ledger().remaining(k::CostComponent::kGraphOp) <
            kMinGroundCostGraphOp) {
          continue;
        }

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

        bool anchor_certified = false;

        // c. 对每个 kLocallyChecked 的 application 申请证书。
        for (const auto& app : ground.applications) {
          if (api.ledger().search_budget_exhausted()) break;
          if (app.state != k::ApplicationState::kLocallyChecked) continue;

          // 去重：若该 head 三元组已认证过，跳过。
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

          // 组装链：从单跳开始。
          k::Chain chain;
          chain.steps.push_back(cres.certificate);
          chain.retained_motifs.push_back(motif);
          chain.target_anchor = anchor;

          // c'. 多跳扩展：把本跳 head 三元组的 dst 作为下一跳 head 的 src，
          // 对同一 anchor 再 Ground，追加证书到同一 chain.steps，最多 kMaxChainHops 跳。
          k::Binding prev_grounding = app.binding;
          for (int hop = 1; hop < kMaxChainHops; ++hop) {
            if (api.ledger().search_budget_exhausted()) break;
            if (api.ledger().remaining(k::CostComponent::kGraphOp) <
                kMinGroundCostGraphOp) {
              break;
            }

            k::Motif next_motif;
            next_motif.rule = rule;
            next_motif.goal_condition = observation.goal_condition;
            BindHeadFromFacts(rule, observation, &next_motif);
            if (!next_motif.theta.Binds(rule.pattern.root_var)) {
              next_motif.theta.entries.emplace_back(rule.pattern.root_var,
                                                    anchor);
            }
            if (!BindChainExtension(rule, prev_grounding, &next_motif)) break;

            const k::GroundingResult next_ground = api.Ground(next_motif);
            if (!next_ground.ok) break;

            bool extended = false;
            for (const auto& next_app : next_ground.applications) {
              if (api.ledger().search_budget_exhausted()) break;
              if (next_app.state != k::ApplicationState::kLocallyChecked) {
                continue;
              }

              // 避免与已入链的 head 三元组重复（自环/回退）。
              const std::string next_key = HeadKey(rule, next_app.binding);
              if (!next_key.empty() && next_key == head_key) continue;

              k::CertifyRequest next_creq;
              next_creq.application_id = next_app.application_id;
              next_creq.motif = next_motif;
              next_creq.grounding = next_app.binding;
              next_creq.target_anchor = anchor;
              CollectLeafPremises(next_motif, next_app.binding,
                                  &next_creq.leaf_premises);
              // 下一跳的派生前提引用上一跳已认证的证书。
              next_creq.derived_premises.push_back(cres.certificate);

              const k::CertifyResult next_cres = api.Certify(next_creq);
              if (!next_cres.ok) continue;
              if (next_cres.state != k::ApplicationState::kCertified) continue;
              if (!next_cres.certificate.valid()) continue;

              chain.steps.push_back(next_cres.certificate);
              chain.retained_motifs.push_back(next_motif);
              prev_grounding = next_app.binding;
              extended = true;
              break;
            }
            if (!extended) break;
          }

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
                             std::to_string(anchor) + " with " +
                             std::to_string(chain.steps.size()) + " hop(s)";
          claim.text_begin = solution.answer.text.size();
          claim.text_end = claim.text_begin + claim.claim_text.size();
          solution.answer.text.append(claim.claim_text);
          solution.answer.claims.push_back(claim);

          anchor_certified = true;
          break;
        }

        // 本 anchor 已认证出一条链：立即跳出模板循环，不再为剩余模板付费 Ground。
        if (anchor_certified) break;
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
