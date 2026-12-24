#!/usr/bin/env python3
"""LLM_author：让 LLM 写一个 Solver，并当场过 Gate 0 与 Gate A。

architecture.md §10 定义的两个 LLM 调用点之一：

    LLM_author  演化轮之间、离线、**不计入 B**
                输入 = 上一代 Solver 的表现统计 + 失败轨迹 + 账本
                输出 = 新 Solver patch / 新 metric / 新阈值

§11 说「Improver 不是『输入需求、输出代码』的程序，而是 LLM_author 写代码时
用的那一整套支架」，其中第一项就是**契约文档**。本脚本 + `improver/contract.md`
+ Gate 0/A/B 就是那套支架的第一版（人手写，§11 规定初始 Improver 由人写）。

## 为什么 Gate 0 与 Gate A 在这里做，而不是留到评测

§8.2 的闸门顺序是「便宜的在前」：编译不过或 include 了 golden 侧头文件的候选，
根本不该进评测。放到评测阶段才发现，等于为一个必然淘汰的候选付了
一次全量跑批的代价（实测 555 案约 3–24 秒，而编译只要 1–2 秒）。

## --offline 的作用

不调 LLM，产出一个确定性的、满足契约的基线 Solver。它的存在理由与
`tools/propose_templates.py --offline` 相同：

1. **整条链路不能被网络与 API 可用性绑住。** 沙箱、编译、加载、评测
   任何一环有问题，都要能在不花额度的情况下定位。
2. 它是 LLM 臂的**对照**：如果 LLM 产出的 Solver 打不过这个手写基线，
   那说明 LLM_author 没有贡献——这正是 G2 要回答的问题的一半。

用法：
    # 离线：打通链路
    python3 improver/llm_author.py --out-dir /tmp/cand0 --offline

    # 真调 LLM 产出第 0 代
    python3 improver/llm_author.py --out-dir /tmp/cand0 --gen 0

    # 第 n 代：带上一代的源码与统计
    python3 improver/llm_author.py --out-dir /tmp/cand1 --gen 1 \\
        --parent-src /tmp/cand0/solver.cc --parent-stats /tmp/cand0/stats.json
"""

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import urllib.error
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from llm_client import resolve_api_key  # noqa: E402  同目录模块

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONTRACT = os.path.join(ROOT, "improver", "contract.md")
GOLDEN_HEADER = "harness_api.h"

DEFAULT_MODEL = os.environ.get("AUTHOR_MODEL", "deepseek-chat")
DEFAULT_BASE_URL = os.environ.get("AUTHOR_BASE_URL", "https://api.deepseek.com")

# 生成代码里必须出现的东西。缺任何一项都会在 Gate 0/A 或加载期失败，
# 但失败信息会指向别处（undefined symbol、dlsym 失败），
# 因此在写盘之前先查一遍，把错误定位在「LLM 少写了什么」上。
REQUIRED_EXPORTS = [
    "rsi_solver_create",
    "rsi_solver_destroy",
    "rsi_solver_version",
    # ABI 版本符号：加载器核对它与主程序的 kSolverApiAbiVersion，不一致或缺失
    # 就拒绝加载。没有它，两侧 solver_api.h 版本不同时 vtable 槽位错位，
    # 表现为**静默段错误**而无任何诊断（2026-12-24 踩过，还误诊成 Kernel UB）。
    "rsi_solver_abi",
]
REQUIRED_CLASS = "GeneratedSolver"

# API 摘要要抽的头文件。顺序有意义：词汇表 → 语言对象 → 度量 → 窄腰，
# 与依赖方向一致，读起来是自底向上。
API_HEADERS = ["types.h", "language.h", "metric.h", "solver_api.h"]


def strip_comments(body):
    """去掉 C++ 注释与空行，只留声明。

    为什么**从头文件自动抽**而不是在契约文档里手写一张 API 表：
    手写的表必然与头文件漂移，而漂移的后果是 LLM 照着表写出编不过的代码，
    错误信息却指向它的代码——看起来像「模型不会写 C++」，
    真因是规格给错了。第 0 代第一次尝试就是这么失败的：
    契约文档用散文描述了每个方法「做什么」，却从没给出真实类型名，
    于是 LLM 发明了 RuleTemplate / CertifyState / GroundingState /
    EdgeAtom / VarId，还把 SolverBase::Identity 当成 k::Identity、
    把 proposed_rules 当成 rules。
    """
    no_block = re.sub(r"/\*.*?\*/", "", body, flags=re.DOTALL)
    out = []
    for line in no_block.splitlines():
        cut = line.find("//")
        if cut >= 0:
            line = line[:cut]
        if line.strip():
            out.append(line.rstrip())
    return "\n".join(out)


def api_digest():
    """从真实头文件抽出 API 声明。返回 (文本, 各文件字符数)。

    抽不到任何一个头就抛错，不返回空摘要：空摘要会让 LLM 退回猜类型名，
    而那正是第 0 代失败的原因，静默降级等于把已知的坑重新挖开。
    """
    parts = []
    sizes = {}
    inc = os.path.join(ROOT, "kernel", "include", "rsi", "kernel")
    for name in API_HEADERS:
        path = os.path.join(inc, name)
        if not os.path.exists(path):
            raise FileNotFoundError(f"API 摘要缺头文件：{path}")
        with open(path, encoding="utf-8") as f:
            body = f.read()
        stripped = strip_comments(body)
        # 去掉 include guard 与 #include 行：它们对写 Solver 无用，
        # 而 #include 列表反而可能诱导 LLM 去 include 不该 include 的头。
        kept = [l for l in stripped.splitlines()
                if not l.startswith("#")]
        text = "\n".join(kept).strip()
        sizes[name] = len(text)
        parts.append(f"// ===== kernel/include/rsi/kernel/{name} =====\n{text}")
    return "\n\n".join(parts), sizes


# ---------------------------------------------------------------------------
# 离线基线：一个确定性的、满足契约的 Solver
# ---------------------------------------------------------------------------
#
# 它与 solver/src/policy_solver.cc 的默认策略同构，但**必须是自包含的**：
# 插件不链 Kernel 的任何 .cc（见 contract.md §8），所以不能复用 PolicySolver。
# 这份重复是刻意的——它同时也是「LLM 该写出什么样的代码」的参照答案。
OFFLINE_SOLVER = r'''// 由 improver/llm_author.py --offline 产出的基线 Solver。
//
// 它满足 improver/contract.md 的全部要求，用作 LLM 臂的对照：
// 若 LLM 产出的 Solver 打不过它，说明 LLM_author 没有贡献。
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "rsi/kernel/solver_api.h"

namespace k = rsi::kernel;

constexpr const char* kSolverVersion = "offline-baseline-v1";

class GeneratedSolver final : public k::SolverBase {
 public:
  Identity identity() const noexcept override {
    Identity id;
    id.solver_version = kSolverVersion;
    id.prompt_version = "offline";
    id.kernel_abi_version = "v0";
    return id;
  }

  // 返回空集是合法的：Kernel 只在超过上限时拒绝。
  // 第一版不自带度量，否则「策略差异」与「度量实现差异」会混在一起。
  std::vector<std::unique_ptr<k::Metric>> MakeMetrics() override { return {}; }

  k::Solution Run(k::SolverApi& api, const k::Observation& observation) override {
    k::Solution solution;

    k::GuidanceRequest request;
    request.kind = k::GuidanceRequest::Kind::kProposeTemplate;
    request.goal_condition = observation.goal_condition;
    const k::GuidanceResponse response = api.RequestGuidance(request);

    for (const k::VertexId anchor : observation.anchors) {
      if (api.ledger().search_budget_exhausted()) break;

      for (const k::Rule& rule : response.proposed_rules) {
        if (api.ledger().search_budget_exhausted()) break;
        if (rule.pattern.query_vars.empty()) continue;
        const int root_var = rule.pattern.root_var;
        if (root_var < 0 ||
            static_cast<std::size_t>(root_var) >=
                rule.pattern.query_vars.size()) {
          continue;
        }

        k::Motif motif;
        motif.rule = rule;
        motif.goal_condition = observation.goal_condition;

        // head 的绑定从 observation.facts 读，不是把 root 绑到 anchor。
        // anchor 是 goal condition 的**宾语**（实测 300/300 都是 golden 路径
        // 的末节点），绑到主语位会让类型检查刷掉全部匹配、产出 0 个应用，
        // 而空 Solution 平凡通过 K2，于是这个错看起来像「没找到解释」。
        const auto* head = std::get_if<k::EdgePredicate>(&rule.head.body);
        if (head != nullptr) {
          for (const std::string& fact : observation.facts) {
            k::VertexId src = 0;
            k::VertexId dst = 0;
            k::SymbolId label = k::kInvalidSymbol;
            if (!k::ParseEdgeFactId(fact, &src, &label, &dst)) continue;
            if (label != head->label) continue;
            if (!motif.theta.Binds(head->var_src)) {
              motif.theta.entries.emplace_back(head->var_src, src);
            }
            if (!motif.theta.Binds(head->var_dst)) {
              motif.theta.entries.emplace_back(head->var_dst, dst);
            }
          }
        }
        if (!motif.theta.Binds(root_var)) {
          motif.theta.entries.emplace_back(root_var, anchor);
        }

        const k::GroundingResult grounded = api.Ground(motif);
        if (!grounded.ok) continue;

        for (const auto& app : grounded.applications) {
          if (app.state != k::ApplicationState::kLocallyChecked) continue;

          k::CertifyRequest creq;
          creq.application_id = app.application_id;
          creq.motif = motif;
          creq.grounding = app.binding;
          creq.target_anchor = anchor;
          // 叶前提必须用 Kernel 的 EdgeFactId 生成，且只取**正**边原子。
          for (const k::Atom& atom : rule.pattern.antecedent) {
            if (atom.negated) continue;
            const auto* e = std::get_if<k::EdgePredicate>(&atom.body);
            if (e == nullptr) continue;
            const auto src = app.binding.Lookup(e->var_src);
            const auto dst = app.binding.Lookup(e->var_dst);
            if (!src.has_value() || !dst.has_value()) continue;
            creq.leaf_premises.push_back(k::EdgeFactId(*src, e->label, *dst));
          }

          const k::CertifyResult certified = api.Certify(creq);
          if (!certified.ok ||
              certified.state != k::ApplicationState::kCertified) {
            continue;
          }

          k::Chain chain;
          chain.target_anchor = anchor;
          chain.steps = {certified.certificate};
          chain.retained_motifs = {motif};
          if (!api.Assemble(chain).ok) continue;
          solution.certified_chains.push_back(chain);
        }
      }
    }

    // answer.text 必须恰好是各 claim_text 的拼接：K2 第 6 条要求非空白字符
    // 100% 被已注册 claim 的区间**并集**覆盖，游离的连接词会让它不过。
    std::string text;
    for (const k::Chain& chain : solution.certified_chains) {
      for (const k::CertificateRef ref : chain.steps) {
        k::Answer::Claim claim;
        claim.certificate = ref;
        claim.reading = k::Reading::kProposed;
        for (const k::Motif& m : chain.retained_motifs) {
          claim.reading = m.rule.reading;  // 绝不升级读法
          break;
        }
        claim.text_begin = text.size();
        // 用 id 而不是实体名：schema() 只给符号名，编造名字会让
        // 答案文本与认证内容脱节。
        claim.claim_text = "c" + std::to_string(ref.id) + "_" +
                           std::to_string(chain.target_anchor) + " ";
        claim.text_end = claim.text_begin + claim.claim_text.size();
        text.append(claim.claim_text);
        solution.answer.claims.push_back(claim);
      }
    }
    solution.answer.text = text;
    solution.answer.claims_unique_mechanism = false;
    solution.answer.claims_full_certification = false;

    // 不给 kWall 记账：墙钟由 Kernel 独家按实测毫秒记，自报会被拒绝。
    api.Finalize(solution);
    return solution;
  }
};

extern "C" rsi::kernel::SolverBase* rsi_solver_create() {
  return new GeneratedSolver();
}
extern "C" void rsi_solver_destroy(rsi::kernel::SolverBase* p) { delete p; }
extern "C" const char* rsi_solver_version() { return kSolverVersion; }
extern "C" unsigned rsi_solver_abi() {
  return rsi::kernel::kSolverApiAbiVersion;
}
'''


# ---------------------------------------------------------------------------
# prompt 组装
# ---------------------------------------------------------------------------

PROMPT_HEADER = """你在为一个图溯因推理系统写 **Solver**：一个在知识图谱上做预算化
溯因推理的 C++ 类。它是可演化的那一层，由你（LLM_author）产出，
由一个冻结的 Kernel 裁判与算分。

下面给你两份材料：

1. `<contract>` 是契约文档，讲**为什么**与**禁止什么**。
   每一条禁令都对应一个已经踩过的坑，请逐条遵守，尤其是
   §4.1（head 绑定）、§4.2（叶前提格式）、§5.1（必须调 Finalize
   且返回值与定稿值一致）、§6（静态禁令）。
2. `<api>` 是**从头文件自动抽取的真实声明**（已去注释）。
   类型名、字段名、函数签名一律以它为准，**不要凭印象命名**。

第 2 条是硬性要求，因为第 0 代的第一次尝试就是栽在这里：
契约文档描述了每个方法做什么，但没给类型名，于是生成代码里出现了
`RuleTemplate`（实为 `Rule`）、`CertifyState` / `GroundingState`
（实为 `ApplicationState`）、`EdgeAtom`（实为 `Atom`，其 body 是
`EdgePredicate`）、`VarId`（实为 `std::int32_t`）、`k::Identity`
（实为 `SolverBase::Identity`，嵌套类型）、`response.rules`
（实为 `response.proposed_rules`），全部编不过。
写之前先在 `<api>` 里查到每个名字再用。

<contract>
{contract}
</contract>

<api>
{api}
</api>
"""

PROMPT_GEN0 = """
这是**第 0 代**：没有前驱，因此没有失败轨迹可读。
请从契约出发写一个能跑通、能通过 K2 全部六条检查的 Solver。

要求：
- 保守优先于聪明。第一版的目标是**跑通并合规**，不是拿高分。
- 不要自带 Metric（MakeMetrics 返回空集）。
- 不要声称机制唯一或完全认证。

只输出一个 ```cpp 代码块，内容就是完整的 .cc 文件，不要任何解释文字。
"""

PROMPT_GENN = """
这是**第 {gen} 代**。

<diagnosis>
{diagnosis}
</diagnosis>

**上一段的诊断是本代唯一要解决的问题。** 它是诊断器读上一代的表现统计、
失败轨迹与账本产出的，一次只给一条——因为同时改多处会让归因失效：
分数变了也说不清是哪一处带来的。

如果你认为这条诊断的前提不成立（例如它假设的某个失败路径在数据上不可能发生），
**不要照它改**，而是在输出里先说明你核对到的反证，再给出你认为对的那一处改动。
盲目执行一条错误的诊断，比不执行更糟：它会产出一个看似有改动、
实则行为不变的版本，而评测结果会显示「没有变化」，
于是这一代的预算白花，且谱系里多一条无法解释的记录。

上一代的源码、表现统计与失败样本如下。

<parent_source>
{parent_src}
</parent_source>

<parent_stats>
{parent_stats}
</parent_stats>

<failure_samples>
{failures}
</failure_samples>

请先用不超过 5 行说明你诊断出的**一个**具体问题，然后给出改进后的完整
.cc 文件。要求：

- **以 patch 的形式思考，但要输出完整文件**（沙箱按完整文件编译）。
- 只改与你诊断出的那个问题相关的部分。同时改多处会让归因失效：
  分数变了也说不清是哪一处带来的。
- 不得放宽契约里的任何一条来「提高分数」。K1/K2 的定义与阈值属 Kernel，
  是 R3 的红线。
- 若你认为上一代已经是最优、无可改进，就原样输出并说明理由。

输出格式：先 5 行诊断，再一个 ```cpp 代码块装完整的 .cc 文件。
"""


def format_diagnosis(payload):
    """把诊断器的输出压成 prompt 里的 <diagnosis> 段。

    只放 issue 与它引用的证据，不重复整份统计包：统计已经在
    parent_stats 里给过一遍，重复会挤占注意力且增加自相矛盾的机会。
    """
    if not payload:
        return "(无诊断)"
    issue = payload.get("issue") if isinstance(payload, dict) else None
    if not isinstance(issue, dict):
        return str(payload)[:4000]
    keys = ("id", "symptom", "hypothesized_cause", "proposed_change",
            "expected_effect", "must_not_change", "evidence")
    import json as _json
    return _json.dumps({k: issue[k] for k in keys if k in issue},
                       ensure_ascii=False, indent=1)


def build_prompt(gen, contract_text, api_text, parent_src, parent_stats,
                 failures, diagnosis="(无诊断)"):
    head = PROMPT_HEADER.format(contract=contract_text, api=api_text)
    if gen <= 0:
        return head + PROMPT_GEN0
    return head + PROMPT_GENN.format(gen=gen, diagnosis=diagnosis,
                                     parent_src=parent_src or "(无)",
                                     parent_stats=parent_stats or "(无)",
                                     failures=failures or "(无)")


# 编译错误回灌重试的附加段。Gate 0 失败时把它接在原 prompt 之后，让作者
# **看着自己的编译错误**改，而不是从头再生成一遍（从头生成会丢掉上一版里
# 已经写对的部分，且缓存 key 变了等于换了一个候选）。
#
# 为什么必须有这条回路：LLM 写 C++ 常漏 #include（实测第 7 代用了
# std::stable_sort 却没 include <algorithm>，Gate 0 直接红）。没有回灌重试，
# 一个 trivial 的缺 include 就让整代卡在技术细节上、白白浪费一次诊断；
# 而 AIDE/DGM 一类框架都把 traceback 回灌给作者，这是 agent 自我修复的
# 基本能力。重试只针对**编译/结构**错误（Gate 0/precheck），不针对 fitness——
# fitness 是评测后的事，由代际比较判定，不在作者这一层重试。
COMPILE_FIX_TEMPLATE = """

---

## ⚠ 你上一版提交的代码没有通过编译（Gate 0），请按错误信息修正后**重新输出完整的 .cc**

编译器报错（g++ -std=c++20）：
```
{error}
```

你上一版的完整代码：
```cpp
{prev_src}
```

修正要求：
1. **只修编译/结构错误**，不要改变已经写对的推理逻辑（诊断要求的改动要保留）。
2. 常见原因：用了 std::sort/stable_sort/min/max 等却没 `#include <algorithm>`；
   用了 std::vector/std::string 却没对应 include；类型名拼错或用了契约里不存在的 API。
   逐一核对每个用到的标准库符号都有对应 include。
3. 输出**完整**的 .cc（不是 diff、不是片段），仍用 ```cpp 代码块包裹，
   仍须满足契约的全部硬约束（不得 include harness_api.h、不得自带裁决、不得给 kWall 记账）。
"""


def build_compile_fix_prompt(base_prompt, prev_src, error):
    """把编译错误回灌给作者，让它在原任务基础上修正。"""
    return (base_prompt
            + COMPILE_FIX_TEMPLATE.format(error=(error or "(无详情)")[:2000],
                                          prev_src=prev_src))


def call_llm(prompt, model, base_url, api_key, temperature):
    url = base_url.rstrip("/") + "/chat/completions"
    body = json.dumps({
        "model": model,
        "messages": [{"role": "user", "content": prompt}],
        "temperature": temperature,
    }).encode("utf-8")
    req = urllib.request.Request(
        url, data=body,
        headers={"Content-Type": "application/json",
                 "Authorization": f"Bearer {api_key}"},
        method="POST")
    with urllib.request.urlopen(req, timeout=600) as resp:
        payload = json.load(resp)
    return payload["choices"][0]["message"]["content"]


def extract_cpp(text):
    """从模型输出里取出 .cc 内容。

    优先取 ```cpp 代码块；退化到取第一个 { 到最后一个 } 之间是**错的**
    （那是 propose_templates.py 取 JSON 的做法，C++ 文件没有这样的边界），
    因此这里在没有代码块时直接失败，而不是猜一段可能残缺的代码去编译——
    编译错误会指向语法位置，把人引向「模型不会写 C++」，
    而真因是解析没拿到完整文件。
    """
    m = re.findall(r"```(?:cpp|c\+\+)\s*\n(.*?)```", text, re.DOTALL)
    if not m:
        m = re.findall(r"```\s*\n(.*?)```", text, re.DOTALL)
    if not m:
        raise ValueError("输出里没有代码块")
    # 取最长的那个：模型常在解释里贴小片段，真正的完整文件是最长的。
    return max(m, key=len).strip() + "\n"


def extract_diagnosis(text):
    """取代码块之前的文字，当作 LLM 自报的诊断。"""
    idx = text.find("```")
    return text[:idx].strip() if idx > 0 else ""


# ---------------------------------------------------------------------------
# Gate A：静态检查
# ---------------------------------------------------------------------------

def gate_a(src_path, cxx, inc_dirs):
    """传递性 include 检查：整棵 include 树里不得出现 harness_api.h。

    必须是**传递性**的（g++ -H 展开），不能只 grep 字面 include：
    本项目真的发生过 solver 测试经 kernel_runtime.h → ledger.h →
    harness_api.h 这条链把 golden 侧类型泄进去，而按字面 grep 查不出来。
    """
    cmd = [cxx, "-std=c++20", "-H", "-fsyntax-only"]
    for d in inc_dirs:
        cmd += ["-I", d]
    cmd.append(src_path)
    proc = subprocess.run(cmd, capture_output=True, text=True)
    tree = proc.stderr  # -H 把 include 树打到 stderr
    hits = [line.strip() for line in tree.splitlines() if GOLDEN_HEADER in line]
    if hits:
        return False, (f"include 树里出现 {GOLDEN_HEADER}（R3 边界被突破）：\n  "
                       + "\n  ".join(hits[:5]))
    if proc.returncode != 0:
        # 语法/编译错误归 Gate 0 报，这里只说「静态检查没跑完」，
        # 不把它当成 R3 违规——两者的处置完全不同。
        return False, ("静态检查未能完成（编译错误，详见 Gate 0）："
                       + proc.stderr.strip().splitlines()[0][:200]
                       if proc.stderr.strip() else "静态检查未能完成")
    return True, f"include 树中 {GOLDEN_HEADER} 出现 0 次"


def precheck(src):
    """写盘前的结构检查。缺项会让失败信息指向别处，先在这里定位。

    用**词边界**正则而不是子串匹配：子串匹配下 `rsi_solver_create_v2`
    会被当成「有 rsi_solver_create」而放过，而 dlsym 到那时才失败，
    错误信息指向加载期而不是「LLM 少写了什么」。
    词边界能把这类近似名挡在写盘之前。

    注意这只是**预筛**，权威检查是 dlopen 时的 dlsym
    （见 dlopen_solver.cc）：预筛看的是源码文本，dlsym 看的是真符号表。
    """
    problems = []
    for sym in REQUIRED_EXPORTS:
        if re.search(r"\b" + re.escape(sym) + r"\b", src) is None:
            problems.append(f"缺导出符号 {sym}")
    if re.search(r"\b" + re.escape(REQUIRED_CLASS) + r"\b", src) is None:
        problems.append(f"缺类 {REQUIRED_CLASS}")
    if re.search(r"\bkSolverVersion\b", src) is None:
        problems.append("缺 kSolverVersion（要进 provenance 与缓存 key）")
    if GOLDEN_HEADER in src:
        problems.append(f"字面 include 了 {GOLDEN_HEADER}（R3 禁止）")
    # 自报 kWall 会被 Kernel 拒绝，写出来就是死代码兼误解信号
    if re.search(r"Charge(Finalization)?\s*\(\s*k?::?\s*CostComponent::kWall", src):
        problems.append("给 kWall 记账（Kernel 独家记墙钟，自报会被拒绝）")
    return problems


# ---------------------------------------------------------------------------
# Gate 0：编译成 .so
# ---------------------------------------------------------------------------

def gate_0(src_path, so_path, cxx, inc_dirs, extra_flags):
    # **不链任何 Kernel 的 .cc**：Kernel 只在 driver 主程序里，
    # 由 -rdynamic 导出。插件自己链一份会产生两个 CertificateStore，
    # 于是 Solver 对话的裁判与 harness 算分的裁判不是同一个对象
    # （见 contract.md §8 与 dlopen_solver.h 的情形 A/B/C）。
    cmd = [cxx, "-std=c++20", "-Wall", "-Wextra", "-O2", "-fPIC", "-shared"]
    cmd += extra_flags
    for d in inc_dirs:
        cmd += ["-I", d]
    cmd += ["-o", so_path, src_path]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    ok = proc.returncode == 0 and os.path.exists(so_path)
    detail = proc.stderr.strip()[:2000] if proc.stderr.strip() else ""
    return ok, detail, " ".join(cmd)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--gen", type=int, default=0)
    ap.add_argument("--offline", action="store_true",
                    help="不调 LLM，产出确定性的基线 Solver（打通链路 + 当对照臂）")
    ap.add_argument("--parent-src", default="")
    ap.add_argument("--parent-stats", default="")
    ap.add_argument("--failures", default="",
                    help="上一代的失败样本（文本或文件路径）")
    ap.add_argument("--diagnosis", default="",
                    help="诊断器产出的 JSON（improver/diagnose.py 的 --out）。"
                         "第 n 代（n≥1）应当由它驱动，否则代际链是断的")
    ap.add_argument("--model", default=DEFAULT_MODEL)
    ap.add_argument("--base-url", default=DEFAULT_BASE_URL)
    ap.add_argument("--api-key-env", default="",
                    help="显式指定 API key 的环境变量名。默认按 --base-url 的宿主"
                         "自动选（deepseek→DEEPSEEK_API_KEY、dashscope/aliyuncs→"
                         "DASHSCOPE_API_KEY）；接其他服务商时用本项。"
                         "作者与诊断器用不同模型是刻意设计：同一模型既出诊断又"
                         "执行诊断时，质疑自己上一轮的输出既没动机也没新信息")
    ap.add_argument("--temperature", type=float, default=0.7)
    ap.add_argument("--cxx", default=os.environ.get("CXX", "g++-14"))
    ap.add_argument("--save-raw", default="", help="把 LLM 原始输出存到此路径")
    ap.add_argument("--keep-going", action="store_true",
                    help="Gate 0/A 失败也保留产物，供诊断")
    ap.add_argument("--compile-retries", type=int, default=2,
                    help="Gate 0/A/结构检查失败时，把错误回灌给作者重试的次数"
                         "（仅 online 路径；0 = 不重试，失败即判死）")
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    src_path = os.path.join(args.out_dir, "solver.cc")
    so_path = os.path.join(args.out_dir, "solver.so")
    manifest_path = os.path.join(args.out_dir, "manifest.json")
    inc_dirs = [os.path.join(ROOT, "kernel", "include"),
                os.path.join(ROOT, "solver", "include")]

    manifest = {
        "gen": args.gen, "offline": args.offline, "model": None,
        "src_path": src_path, "so_path": so_path,
        "content_hash": None, "declared_version": None,
        "diagnosis": None, "precheck": [], "gate_a": None, "gate_0": None,
        "build_cmd": None,
    }

    # --- 1. 产出源码 ------------------------------------------------------
    # prompt 在两条路径都要有定义：offline 不调 LLM，置 None；online 由
    # build_prompt 赋值。Gate 0 失败的回灌重试只在 prompt 非 None 时进行。
    prompt = None
    if args.offline:
        src = OFFLINE_SOLVER
        manifest["diagnosis"] = "(离线基线，无 LLM 参与)"
    else:
        if not os.path.exists(CONTRACT):
            print(f"找不到契约文档 {CONTRACT}", file=sys.stderr)
            return 2
        with open(CONTRACT, encoding="utf-8") as f:
            contract_text = f.read()
        parent_src = ""
        if args.parent_src and os.path.exists(args.parent_src):
            with open(args.parent_src, encoding="utf-8") as f:
                parent_src = f.read()
        parent_stats = args.parent_stats
        if parent_stats and os.path.exists(parent_stats):
            with open(parent_stats, encoding="utf-8") as f:
                parent_stats = f.read()
        failures = args.failures
        if failures and os.path.exists(failures):
            with open(failures, encoding="utf-8") as f:
                failures = f.read()

        # key 必须**跟随 base_url**，不能用固定优先级挑一个：作者与诊断器要能用
        # 不同服务商的模型（模型分离实验的前提），拿错 key 会得到 401，
        # 而 401 看起来像「模型不可用」，把排查引向错误的方向。
        api_key, key_src = resolve_api_key(args.base_url, args.api_key_env)
        if not api_key:
            print(f"拿不到 API key：{key_src}\n"
                  "用 --offline 打通链路，或设置对应的 key / 用 --api-key-env 指定",
                  file=sys.stderr)
            return 2
        diagnosis_text = "(无诊断)"
        if args.diagnosis:
            if not os.path.exists(args.diagnosis):
                print(f"找不到诊断文件 {args.diagnosis}", file=sys.stderr)
                return 2
            with open(args.diagnosis, encoding="utf-8") as f:
                diagnosis_text = format_diagnosis(json.load(f))
            manifest["diagnosis_path"] = args.diagnosis
        elif args.gen > 0:
            # 第 n 代没有诊断就等于代际链断了：这一代的改动无从归因，
            # 谱系里会出现一条「不知道为什么这么改」的记录。
            print("⚠ 第 {g} 代没有 --diagnosis，代际链断开："
                  "这一代的改动无法归因到任何测量结果".format(g=args.gen),
                  file=sys.stderr)
        try:
            api_text, api_sizes = api_digest()
        except FileNotFoundError as exc:
            print(f"{exc}", file=sys.stderr)
            return 2
        manifest["api_digest_chars"] = sum(api_sizes.values())
        prompt = build_prompt(args.gen, contract_text, api_text, parent_src,
                              parent_stats, failures, diagnosis_text)
        manifest["model"] = args.model
        manifest["prompt_chars"] = len(prompt)
        print(f"调用 {args.model} @ {args.base_url}（prompt {len(prompt)} 字符）...",
              file=sys.stderr)
        try:
            raw = call_llm(prompt, args.model, args.base_url, api_key,
                           args.temperature)
        except urllib.error.HTTPError as exc:
            print(f"HTTP {exc.code}: "
                  f"{exc.read().decode('utf-8', 'replace')[:400]}",
                  file=sys.stderr)
            return 2
        except (urllib.error.URLError, TimeoutError) as exc:
            print(f"网络失败：{exc}", file=sys.stderr)
            return 2
        if args.save_raw:
            with open(args.save_raw, "w", encoding="utf-8") as f:
                f.write(raw)
        manifest["diagnosis"] = extract_diagnosis(raw)
        try:
            src = extract_cpp(raw)
        except ValueError as exc:
            print(f"解析模型输出失败：{exc}", file=sys.stderr)
            manifest["precheck"] = [str(exc)]
            with open(manifest_path, "w", encoding="utf-8") as f:
                json.dump(manifest, f, ensure_ascii=False, indent=1)
            return 1

    # --- 2-4. 写盘 + 结构检查 + Gate A + Gate 0，失败则回灌错误重试 ---------
    #
    # 把「写盘 → 内容哈希 → precheck → Gate A → Gate 0」放进一个循环：任一步
    # 失败、且还有重试额度（且走的是 online 路径，prompt 非 None），就把错误
    # 回灌给作者重新生成，而不是直接判死。理由见 COMPILE_FIX_TEMPLATE 的注释。
    compile_retries = 0
    while True:
        with open(src_path, "w", encoding="utf-8") as f:
            f.write(src)
        manifest["content_hash"] = hashlib.sha256(
            src.encode("utf-8")).hexdigest()[:16]
        m = re.search(r'kSolverVersion\s*=\s*"([^"]*)"', src)
        manifest["declared_version"] = m.group(1) if m else None
        # 缓存 key 用**内容哈希**而不是 LLM 自报的版本号：
        # 模型完全可能对两份不同的代码都写 "v1"，那样第 n+1 代会命中第 n 代的
        # LLM 响应缓存，测出的 fitness 是假的且不会被任何正确性检查发现
        # （architecture.md §6.1）。每次重试 src 变了，cache_key 也随之变。
        manifest["cache_key"] = f"gen{args.gen}-{manifest['content_hash']}"

        problems = precheck(src)
        manifest["precheck"] = problems
        # Gate A 跑 g++ -H 查传递 include，需要 src 已在盘上；precheck 失败也
        # 照样跑 A/0，好把全部错误一次性收集进回灌 prompt。
        a_ok, a_detail = gate_a(src_path, args.cxx, inc_dirs)
        manifest["gate_a"] = {"pass": a_ok, "detail": a_detail}
        g0_ok, g0_detail, build_cmd = gate_0(src_path, so_path, args.cxx,
                                             inc_dirs, [])
        manifest["gate_0"] = {"pass": g0_ok, "detail": g0_detail[:800]}
        manifest["build_cmd"] = build_cmd
        manifest["compile_retries"] = compile_retries

        print(f"Gate A（R3 include 边界）：{'✅' if a_ok else '❌'} {a_detail}",
              file=sys.stderr)
        print(f"Gate 0（编译成 .so）：{'✅' if g0_ok else '❌'}", file=sys.stderr)
        if not g0_ok and g0_detail:
            print("  " + g0_detail.replace("\n", "\n  ")[:1500], file=sys.stderr)
        if problems:
            print("结构检查未通过：", file=sys.stderr)
            for p in problems:
                print(f"  - {p}", file=sys.stderr)

        if (not problems) and a_ok and g0_ok:
            break

        # 失败：决定回灌哪条错误（Gate 0 编译错误最具体，优先；其次 Gate A；
        # 最后结构检查）。offline 路径（prompt is None）无法回灌，直接退出循环。
        err = (g0_detail if not g0_ok
               else a_detail if not a_ok
               else "；".join(problems))
        if prompt is None or compile_retries >= args.compile_retries:
            break
        compile_retries += 1
        print(f"⟳ 未过闸门，回灌错误重试（第 {compile_retries}/"
              f"{args.compile_retries} 次）...", file=sys.stderr)
        fix_prompt = build_compile_fix_prompt(prompt, src, err)
        try:
            raw = call_llm(fix_prompt, args.model, args.base_url, api_key,
                           args.temperature)
        except urllib.error.HTTPError as exc:
            # 必须带响应体：HTTPError 的 str() 只有「HTTP Error 400: Bad Request」，
            # 而真因在 body 里（实测一次是 {"code":"Arrearage"} 账户欠费，
            # 只看状态行会误猜成 prompt 超长）。与主调用路径同一口径。
            print(f"重试调用失败：HTTP {exc.code}: "
                  f"{exc.read().decode('utf-8', 'replace')[:400]}",
                  file=sys.stderr)
            break
        except (urllib.error.URLError, TimeoutError) as exc:
            print(f"重试调用失败（网络）：{exc}", file=sys.stderr)
            break
        if args.save_raw:
            with open(f"{args.save_raw}.retry{compile_retries}", "w",
                      encoding="utf-8") as f:
                f.write(raw)
        try:
            src = extract_cpp(raw)
        except ValueError as exc:
            print(f"重试输出解析失败：{exc}", file=sys.stderr)
            break

    with open(manifest_path, "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=1)

    if not ((not problems) and a_ok and g0_ok):
        if not args.keep_going:
            for p in (src_path, so_path):
                if os.path.exists(p):
                    os.remove(p)
            print("已删除未通过 Gate 0/A 的产物（--keep-going 可保留）",
                  file=sys.stderr)
        return 1

    print(f"\n✅ 候选就绪：{so_path}", file=sys.stderr)
    print(f"   cache_key = {manifest['cache_key']}", file=sys.stderr)
    print(f"   自报版本 = {manifest['declared_version']}", file=sys.stderr)
    print(json.dumps({"so": so_path, "src": src_path,
                      "manifest": manifest_path,
                      "cache_key": manifest["cache_key"]},
                     ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
