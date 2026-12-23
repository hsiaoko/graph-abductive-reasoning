#include "rsi/solver/policy_solver.h"

#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <variant>

namespace rsi::solver {

namespace k = rsi::kernel;

PolicySolver::PolicySolver(std::string name, Policy policy)
    : name_(std::move(name)), policy_(policy) {}

k::SolverBase::Identity PolicySolver::identity() const noexcept {
  Identity id;
  // 手写变体的版本号是名字常量，不含 patch 链哈希。
  // 演化个体的 solver_version 必须是 patch 链的哈希（见 SolverBase::Identity
  // 的注释），因为递增整数在 archive 分叉时会碰撞。G1 的变体是手写夹具，
  // 不进 archive，所以常量可接受；用 "handwritten-" 前缀与演化个体区分。
  id.solver_version = "handwritten-" + name_;
  id.prompt_version = "policy-v1";
  id.kernel_abi_version = "v0";
  return id;
}

std::vector<std::unique_ptr<k::Metric>> PolicySolver::MakeMetrics() {
  return {};
}

k::Solution PolicySolver::Run(k::SolverApi& api,
                              const k::Observation& observation) {
  trace_ = Trace{};
  k::Solution solution;

  // --- 1. 提议模板 -------------------------------------------------------
  //
  // 只用 guidance 通道。Σ_tr = ∅ 使 trusted-rule 实例化通道恒空，
  // 而局部规则挖掘需要跨案累积的 anchor group（论文要求 |V_g| ≥ n_mine），
  // 单次 Run 拿不到，且其产出应进 Instance::statistical_rules 而非由
  // Solver 现场挖——Instance 声明是 Solver 不可写的。
  std::vector<k::Rule> rules;
  if (policy_.use_guidance) {
    k::GuidanceRequest request;
    request.kind = k::GuidanceRequest::Kind::kProposeTemplate;
    request.goal_condition = observation.goal_condition;
    const k::GuidanceResponse response = api.RequestGuidance(request);
    trace_.guidance_calls = 1;
    if (response.used_fallback) trace_.guidance_fallbacks = 1;
    trace_.templates_proposed = response.proposed_rules.size();
    rules = response.proposed_rules;
  }
  // use_guidance 为假时连 RequestGuidance 都不发：G3 的负对照要求
  // 「禁用全部提议通道」，而发了请求再丢掉结果会照旧扣 kModelCall 预算，
  // 于是负对照的成本非零、看起来像「做了事但没做好」，
  // 与「根本没提议」在账本上不可区分。
  if (policy_.max_templates != 0 && rules.size() > policy_.max_templates) {
    rules.resize(policy_.max_templates);
  }
  trace_.templates_used = rules.size();

  // 不提前返回。即使一条模板都没有，也要走完合成与定稿自检，
  // 产出一个合规的空答案。
  //
  // 提前返回会让「无模板可用」与「Solver 崩在中途」在输出上不可区分：
  // 两者都给出空 Solution，但前者是合法结果、后者是故障。
  // 走完 Finalize 后 trace_.finalized_ok 才有意义——它区分的是
  // 「交出了一份通过 K2 的（可能为空的）答案」与「什么都没交」。

  // 去重用的已见 head 三元组集合。跨 anchor 共享：同一个结论无论出现在
  // 哪个 anchor 下都只保留一次，因为 K1 的派生集本身是全局去重的，
  // 按 anchor 分别去重会让重复的三元组从别的 anchor 溜回来。
  std::set<std::tuple<k::VertexId, k::SymbolId, k::VertexId>> seen_heads;

  // --- 2. 对每个 anchor × 每条模板，Ground 后逐个发证 ---------------------
  for (const k::VertexId anchor : observation.anchors) {
    if (api.ledger().search_budget_exhausted()) break;
    std::size_t chains_for_anchor = 0;

    for (const k::Rule& rule : rules) {
      if (api.ledger().search_budget_exhausted()) break;
      // beam 满了就**跳出模板循环**，不是只跳过后续 grounding。
      //
      // 只在 grounding 层面截断的话，Ground 已经把全部匹配枚举完、
      // kGraphOp 的钱照付，beam 就只省下 Certify 的开销。实测那样一来
      // all / beam4 / beam1 / dedup 四个变体的 spent_graph_op 逐字相同
      // （都是 98974），beam 宽度这个策略轴几乎不动成本，
      // 于是「窄 beam 省预算、够得到更多 anchor」这个真实权衡根本不存在。
      // 而预算不咬住时 entity_coverage 对链数单调不减，
      // G1 会「保证通过」——V_b 大只是因为多吐链就多覆盖，不是有坡度。
      if (policy_.beam_cap != 0 && chains_for_anchor >= policy_.beam_cap) {
        break;
      }
      if (rule.pattern.query_vars.empty()) continue;
      const int root_var = rule.pattern.root_var;
      if (root_var < 0 ||
          static_cast<std::size_t>(root_var) >= rule.pattern.query_vars.size()) {
        continue;
      }

      k::Motif motif;
      motif.rule = rule;
      motif.goal_condition = observation.goal_condition;

      // 从 Observation::facts 里读出 head 的**完整**绑定，
      // 而不是只把 root_var 绑到 anchor。
      //
      // 只绑 root_var → anchor 在真实数据上产出空 Solution：
      // FinReflectKG 的 anchor 是 golden 路径的末节点（实测 300/300），
      // 也就是 goal condition 的**宾语**，而模板 head 的 root_var 是主语位。
      // 于是把 APJC Revenue（FIN_METRIC）绑到声明为 ORG 的 x0 上，
      // Ground 的类型检查把全部匹配刷掉，产出 0 个应用。
      // 而空 Solution 平凡通过 K2 的全部六条检查，
      // 所以这个错在输出上长得跟「跑通了但没找到解释」一模一样。
      const auto* head = std::get_if<k::EdgePredicate>(&rule.head.body);
      if (head != nullptr) {
        for (const std::string& fact : observation.facts) {
          k::VertexId src = k::kInvalidVertex;
          k::VertexId dst = k::kInvalidVertex;
          k::SymbolId label = k::kInvalidSymbol;
          if (!k::ParseEdgeFactId(fact, &src, &label, &dst)) continue;
          if (label != head->label) continue;
          // Binds 判重：同一个变量绑两个值会让 Ground 的 θ 自相矛盾，
          // 而这种矛盾在枚举里表现为静默的零匹配，不是错误。
          if (!motif.theta.Binds(head->var_src)) {
            motif.theta.entries.emplace_back(head->var_src, src);
          }
          if (!motif.theta.Binds(head->var_dst)) {
            motif.theta.entries.emplace_back(head->var_dst, dst);
          }
        }
        if (motif.theta.Binds(head->var_src) ||
            motif.theta.Binds(head->var_dst)) {
          ++trace_.head_bound_from_facts;
        }
      }
      // 观察事实里读不出绑定时退回「根绑到 anchor」。
      // Ground 要求根已绑定（论文的 A(μ) 是与 θ 一致的完整 grounding 集合，
      // 而枚举必须从确定的根出发），否则没有起点。
      if (!motif.theta.Binds(root_var)) {
        motif.theta.entries.emplace_back(root_var, anchor);
      }

      const k::GroundingResult grounded = api.Ground(motif);
      ++trace_.ground_calls;
      if (!grounded.ok) continue;

      for (const auto& app : grounded.applications) {
        ++trace_.applications_grounded;
        if (app.state != k::ApplicationState::kLocallyChecked) continue;
        ++trace_.applications_locally_checked;

        // beam 截断在 Certify **之前**：截断的意义是省下后续开销，
        // 先发证再丢掉等于照旧付了 kCertificate 与 kPredicateEval 的钱。
        if (policy_.beam_cap != 0 && chains_for_anchor >= policy_.beam_cap) {
          ++trace_.chains_dropped_by_beam;
          continue;
        }
        if (policy_.dedup_by_head && head != nullptr) {
          const auto hs = app.binding.Lookup(head->var_src);
          const auto hd = app.binding.Lookup(head->var_dst);
          if (hs.has_value() && hd.has_value()) {
            const auto key = std::make_tuple(*hs, head->label, *hd);
            if (seen_heads.count(key) != 0) {
              ++trace_.chains_dropped_by_dedup;
              continue;
            }
            seen_heads.insert(key);
          }
        }

        // --- 3. Certify ---
        k::CertifyRequest creq;
        creq.application_id = app.application_id;
        creq.motif = motif;
        creq.grounding = app.binding;
        creq.target_anchor = anchor;
        // 叶前提 = grounding 下所有正边原子对应的边事实。
        // 标识必须用 Kernel 的 EdgeFactId 生成，两侧各拼一次字符串必然漂移，
        // 而漂移的后果是所有 Certify 都被拒、看起来像推理能力不足。
        for (const k::Atom& atom : rule.pattern.antecedent) {
          if (atom.negated) continue;
          const auto* e = std::get_if<k::EdgePredicate>(&atom.body);
          if (e == nullptr) continue;  // 属性原子不是边事实
          const auto src = app.binding.Lookup(e->var_src);
          const auto dst = app.binding.Lookup(e->var_dst);
          if (!src.has_value() || !dst.has_value()) continue;
          creq.leaf_premises.push_back(k::EdgeFactId(*src, e->label, *dst));
        }

        const k::CertifyResult certified = api.Certify(creq);
        ++trace_.certify_calls;
        if (!certified.ok ||
            certified.state != k::ApplicationState::kCertified) {
          continue;
        }
        ++trace_.certificates_issued;

        // --- 4. 组链 ---
        // 每个认证应用单独成一条链，不做多跳组装。
        // 多跳需要「上一步的结论作为下一步的前提」，那要求 motif 的 head
        // 与下一个 motif 的前提对齐，本版刻意不做——它是基线低点。
        k::Chain chain;
        chain.target_anchor = anchor;
        chain.steps = {certified.certificate};
        chain.retained_motifs = {motif};

        const k::AssembleResult assembled = api.Assemble(chain);
        if (!assembled.ok) continue;
        ++trace_.chains_assembled;
        ++chains_for_anchor;
        solution.certified_chains.push_back(chain);
      }
    }
  }

  // --- 5. 合成答案 ---
  //
  // 文本必须恰好是各 claim_text 的拼接，且每个 claim 记录自己的字符区间。
  // K2 的第五条要求非空白字符 100% 被已注册 claim 覆盖，因此连接词不能
  // 游离在 claim 之外——这里干脆不加连接词。
  {
    std::string text;
    for (const k::Chain& chain : solution.certified_chains) {
      for (const k::CertificateRef ref : chain.steps) {
        k::Answer::Claim claim;
        claim.certificate = ref;
        // 读法取自底层规则，绝不升级。Σ_tr = ∅ 时任何 kTrusted 都会被 K2 拒。
        claim.reading = k::Reading::kProposed;
        for (const k::Motif& motif : chain.retained_motifs) {
          claim.reading = motif.rule.reading;
          break;
        }
        claim.text_begin = text.size();
        // 用 id 而不是实体名：Solver 拿不到顶点名（SchemaView 只给符号名），
        // 而编造名字会让答案文本与认证内容脱节。
        claim.claim_text = "chain_to_" + std::to_string(chain.target_anchor) +
                           "_cert_" + std::to_string(ref.id) + " ";
        claim.text_end = claim.text_begin + claim.claim_text.size();
        text.append(claim.claim_text);
        solution.answer.claims.push_back(claim);
      }
    }
    solution.answer.text = text;
    // 保守：不声称机制唯一，也不声称完全认证。
    // 两者都是 K2 的检查触发开关，本版没有依据支持任何一条。
    solution.answer.claims_unique_mechanism = false;
    solution.answer.claims_full_certification = false;
  }

  // --- 6. 定稿自检 ---
  //
  // 这里**不再**自己给 kWall 记账。墙钟时间由 Kernel 在 WallGuard 里按
  // 实测毫秒记（见 KernelRuntime::AccountWall）：Solver 无法测量 Kernel
  // 内部的耗时，而由 Solver 申报墙钟正是「把成本挪进不计费桶」的入口——
  // 它可以申报 0。原来那笔固定的 ChargeFinalization(kWall, 1.0) 既不是
  // 时间也不是动作数，只是让 kWall 看起来非零。
  const k::FinalizeResult finalized = api.Finalize(solution);
  trace_.finalized_ok = finalized.contract_satisfied;
  trace_.finalize_violations = finalized.violations;
  return solution;
}

}  // namespace rsi::solver
