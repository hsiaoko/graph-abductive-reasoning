#include "rsi/kernel/guidance_cache.h"

#include <cstdlib>
#include <fstream>
#include <sstream>

namespace rsi::kernel {
namespace {

std::vector<std::string> SplitTabs(const std::string& line) {
  std::vector<std::string> out;
  std::size_t begin = 0;
  while (true) {
    const std::size_t pos = line.find('\t', begin);
    if (pos == std::string::npos) {
      out.push_back(line.substr(begin));
      break;
    }
    out.push_back(line.substr(begin, pos - begin));
    begin = pos + 1;
  }
  return out;
}

std::string Err(std::size_t line, const std::string& msg) {
  return "第 " + std::to_string(line) + " 行：" + msg;
}

bool ParseBool(const std::string& text, bool* out) {
  if (text == "0") { *out = false; return true; }
  if (text == "1") { *out = true; return true; }
  return false;
}

bool ParseOp(const std::string& text, CompareOp* out) {
  if (text == "eq") { *out = CompareOp::kEq; return true; }
  if (text == "ne") { *out = CompareOp::kNe; return true; }
  if (text == "lt") { *out = CompareOp::kLt; return true; }
  if (text == "le") { *out = CompareOp::kLe; return true; }
  if (text == "gt") { *out = CompareOp::kGt; return true; }
  if (text == "ge") { *out = CompareOp::kGe; return true; }
  return false;
}

bool ParseReading(const std::string& text, Reading* out) {
  if (text == "proposed") { *out = Reading::kProposed; return true; }
  if (text == "statistical") { *out = Reading::kStatistical; return true; }
  if (text == "trusted") { *out = Reading::kTrusted; return true; }
  return false;
}

bool ParseInt(const std::string& text, long long* out) {
  if (text.empty()) return false;
  char* end = nullptr;
  const long long v = std::strtoll(text.c_str(), &end, 10);
  if (end != text.c_str() + text.size()) return false;
  *out = v;
  return true;
}

// 一个模板在解析过程中的中间状态。
struct Pending {
  Rule rule;
  std::string goal_condition_name;
  std::vector<std::string> var_names;
  bool has_head = false;
  std::size_t template_line = 0;
};

}  // namespace

bool LoadGuidanceCache(const std::string& path, SymbolTable& symbols,
                       TemplateCache* out, std::string* error) {
  if (out == nullptr || error == nullptr) return false;
  auto fail = [error](const std::string& msg) {
    *error = msg;
    return false;
  };

  std::ifstream in(path);
  if (!in) return fail("无法打开 " + path);

  out->clear();
  // 用 vector 保序、map 定位：模板的输出顺序对复现有意义
  // （Solver 按顺序尝试，顺序变了结果就可能变）。
  std::vector<std::string> order;
  std::unordered_map<std::string, Pending> pending;

  bool saw_version = false;
  std::string line;
  std::size_t line_no = 0;

  while (std::getline(in, line)) {
    ++line_no;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;

    const std::vector<std::string> f = SplitTabs(line);
    const std::string& type = f[0];

    if (type == "VERSION") {
      if (f.size() != 2) return fail(Err(line_no, "VERSION 需要 2 列"));
      long long v = 0;
      if (!ParseInt(f[1], &v)) return fail(Err(line_no, "VERSION 不是整数"));
      if (v != kGuidanceCacheVersion) {
        return fail("guidance 缓存版本不符：文件为 " + f[1] + "，期望 " +
                    std::to_string(kGuidanceCacheVersion));
      }
      saw_version = true;
      continue;
    }
    if (!saw_version) {
      return fail(Err(line_no, "VERSION 必须是第一条数据行"));
    }
    if (f.size() < 2) return fail(Err(line_no, "缺少 template_id 列"));
    const std::string& tid = f[1];

    // 先判记录类型是否已知，再判它有没有对应的 TEMPLATE 行。
    // 顺序反了会让「未知类型」报成「出现在其 TEMPLATE 行之前」，
    // 把诊断指向错误的方向——而错误的诊断比没有诊断更费时间。
    static const char* kKnown[] = {"TEMPLATE", "VAR",  "ATOM",
                                   "HEAD",     nullptr};
    bool known = false;
    for (const char** k = kKnown; *k != nullptr; ++k) {
      if (type == *k) { known = true; break; }
    }
    if (!known) return fail(Err(line_no, "未知记录类型：" + type));

    if (type == "TEMPLATE") {
      // template_id, goal_condition, root_var, reading
      if (f.size() != 5) {
        return fail(Err(line_no, "TEMPLATE 需要 5 列，实得 " +
                                     std::to_string(f.size())));
      }
      if (pending.count(tid) != 0) {
        return fail(Err(line_no, "template_id 重复：" + tid));
      }
      if (symbols.Lookup(f[2]) == kInvalidSymbol) {
        // goal condition 必须在图的关系/符号表里，否则这个模板永远匹配不上，
        // 每轮都白耗一次提议预算。
        return fail(Err(line_no, "goal condition 符号不存在于图中：" + f[2]));
      }
      long long root = 0;
      if (!ParseInt(f[3], &root)) return fail(Err(line_no, "root_var 不是整数"));
      Reading reading = Reading::kProposed;
      if (!ParseReading(f[4], &reading)) {
        return fail(Err(line_no, "reading 不是 proposed/statistical/trusted"));
      }
      Pending p;
      p.rule.template_id = tid;
      p.rule.reading = reading;
      // 缓存记录 LLM 声称的读法供诊断，但 KernelRuntime::RequestGuidance
      // 会强制降级为 kProposed（「An LLM assertion alone is not evidence」）。
      // 保留原值是为了能看出 LLM 有多经常把常识说成演绎。
      p.rule.source = "llm-cache";
      p.rule.pattern.root_var = static_cast<std::int32_t>(root);
      p.goal_condition_name = f[2];
      p.template_line = line_no;
      order.push_back(tid);
      pending.emplace(tid, std::move(p));
      continue;
    }

    const auto it = pending.find(tid);
    if (it == pending.end()) {
      return fail(Err(line_no, type + " 出现在其 TEMPLATE 行之前：" + tid));
    }
    Pending& p = it->second;

    if (type == "VAR") {
      // var_index, var_name, type_name
      if (f.size() != 5) return fail(Err(line_no, "VAR 需要 5 列"));
      long long idx = 0;
      if (!ParseInt(f[2], &idx) || idx < 0) {
        return fail(Err(line_no, "var_index 非法"));
      }
      if (static_cast<std::size_t>(idx) != p.var_names.size()) {
        return fail(Err(line_no, "VAR 的 index 不连续：期望 " +
                std::to_string(p.var_names.size()) + " 实得 " + f[2]));
      }
      const SymbolId type_sym = symbols.Lookup(f[4]);
      if (type_sym == kInvalidSymbol && !f[4].empty()) {
        return fail(Err(line_no, "顶点类型符号不存在于图中：" + f[4]));
      }
      p.var_names.push_back(f[3]);
      p.rule.pattern.query_vars.push_back(symbols.Intern(f[3]));
      p.rule.pattern.var_types.push_back(type_sym);
      continue;
    }

    if (type == "ATOM") {
      // negated, kind, var_x, var_y, name_a, name_b, constant, op
      if (f.size() != 10) {
        return fail(Err(line_no, "ATOM 需要 10 列，实得 " +
                                     std::to_string(f.size())));
      }
      Atom atom;
      if (!ParseBool(f[2], &atom.negated)) {
        return fail(Err(line_no, "negated 必须是 0 或 1"));
      }
      long long vx = 0;
      long long vy = 0;
      if (!ParseInt(f[4], &vx)) return fail(Err(line_no, "var_x 不是整数"));
      if (!ParseInt(f[5], &vy)) return fail(Err(line_no, "var_y 不是整数"));
      const std::string& kind = f[3];

      if (kind == "edge") {
        const SymbolId label = symbols.Lookup(f[6]);
        if (label == kInvalidSymbol) {
          return fail(Err(line_no, "边标签不存在于图中：" + f[6]));
        }
        atom.body = EdgePredicate{static_cast<std::int32_t>(vx),
                                  static_cast<std::int32_t>(vy), label};
      } else if (kind == "attr") {
        const SymbolId attr = symbols.Lookup(f[6]);
        if (attr == kInvalidSymbol) {
          return fail(Err(line_no, "属性名不存在于图中：" + f[6]));
        }
        CompareOp op = CompareOp::kEq;
        if (!ParseOp(f[9], &op)) return fail(Err(line_no, "op 非法：" + f[9]));
        atom.body = AttributeCompare{static_cast<std::int32_t>(vx), attr, op,
                                     f[8]};
      } else if (kind == "attr_pair") {
        const SymbolId a = symbols.Lookup(f[6]);
        const SymbolId b = symbols.Lookup(f[7]);
        if (a == kInvalidSymbol || b == kInvalidSymbol) {
          return fail(Err(line_no, "attr_pair 的属性名不存在于图中"));
        }
        CompareOp op = CompareOp::kEq;
        if (!ParseOp(f[9], &op)) return fail(Err(line_no, "op 非法：" + f[9]));
        atom.body = AttributePairCompare{static_cast<std::int32_t>(vx), a,
                                         static_cast<std::int32_t>(vy), b, op};
      } else if (kind == "ml") {
        // 整个文件拒绝而不是跳过这一条。
        //
        // ML 谓词需要 MlModelRegistry，当前没有，Ground 会返回 kUnevaluable。
        // 若只是跳过，一个含 ML 谓词的模板每轮都会被提出、每轮都失败，
        // 白耗提议预算而日志里只看到「假设质量差」。硬失败让 proposer
        // 立刻知道别再提这类模板。
        return fail(Err(line_no, "ML 谓词模板不受支持（无 MlModelRegistry），"
                                 "整个缓存被拒绝而不是静默跳过该条"));
      } else {
        return fail(Err(line_no, "未知 ATOM kind：" + kind));
      }
      p.rule.pattern.antecedent.push_back(atom);
      continue;
    }

    if (type == "HEAD") {
      // kind, var_x, var_y, name_a
      if (f.size() != 6) return fail(Err(line_no, "HEAD 需要 6 列"));
      long long vx = 0;
      long long vy = 0;
      if (!ParseInt(f[3], &vx)) return fail(Err(line_no, "var_x 不是整数"));
      if (!ParseInt(f[4], &vy)) return fail(Err(line_no, "var_y 不是整数"));
      if (f[2] != "edge") {
        return fail(Err(line_no, "HEAD 目前只支持 kind=edge，实得 " + f[2]));
      }
      const SymbolId label = symbols.Lookup(f[5]);
      if (label == kInvalidSymbol) {
        return fail(Err(line_no, "HEAD 的边标签不存在于图中：" + f[5]));
      }
      p.rule.head.body = EdgePredicate{static_cast<std::int32_t>(vx),
                                       static_cast<std::int32_t>(vy), label};
      p.has_head = true;
      continue;
    }

    // 上面已筛过未知类型，走到这里说明是已知类型但没被任何分支处理，
    // 属实现漏分支。保留兜底而不是静默继续。
    return fail(Err(line_no, "记录类型已声明但未实现处理分支：" + type));
  }

  if (!saw_version) return fail("文件里没有 VERSION 记录");
  if (order.empty()) return fail("文件里没有 TEMPLATE 记录");

  // 组装：校验每个模板的完整性，再按 goal condition 分组。
  for (const std::string& tid : order) {
    const Pending& p = pending.at(tid);
    if (p.rule.pattern.query_vars.empty()) {
      return fail("模板 " + tid + "（第 " + std::to_string(p.template_line) +
                  " 行）没有 VAR 记录");
    }
    if (!p.has_head) {
      return fail("模板 " + tid + " 没有 HEAD 记录");
    }
    const auto root = static_cast<std::size_t>(p.rule.pattern.root_var);
    if (root >= p.rule.pattern.query_vars.size()) {
      return fail("模板 " + tid + " 的 root_var 越界");
    }
    // var_types 必须与 query_vars 等长，否则 CpuMatchQuery::Prepare 会判
    // kUnevaluable，而这个模板每轮都会被提出、每轮都失败。
    if (p.rule.pattern.var_types.size() != p.rule.pattern.query_vars.size()) {
      return fail("模板 " + tid + " 的 var_types 与 query_vars 长度不符");
    }
    for (const Atom& atom : p.rule.pattern.antecedent) {
      const int limit = static_cast<int>(p.rule.pattern.query_vars.size());
      const auto* e = std::get_if<EdgePredicate>(&atom.body);
      const auto* a = std::get_if<AttributeCompare>(&atom.body);
      const auto* pr = std::get_if<AttributePairCompare>(&atom.body);
      const int vx = e ? e->var_src : (a ? a->var_x : (pr ? pr->var_x : 0));
      const int vy = e ? e->var_dst : (pr ? pr->var_y : -1);
      if (vx < 0 || vx >= limit || (vy >= 0 && vy >= limit)) {
        return fail("模板 " + tid + " 有原子的变量下标越界");
      }
    }
    (*out)[p.goal_condition_name].push_back(p.rule);
  }
  return true;
}

FileGuidanceChannel::FileGuidanceChannel(TemplateCache cache,
                                         const SymbolTable& symbols)
    : cache_(std::move(cache)), symbols_(symbols) {}

GuidanceResponse FileGuidanceChannel::Send(const GuidanceRequest& request) {
  GuidanceResponse response;
  if (request.kind != GuidanceRequest::Kind::kProposeTemplate) {
    // 缓存只存模板。调度与合成两类请求没有缓存内容，
    // 走 canonical fallback 而不是返回空模板冒充成功。
    response.ok = true;
    response.used_fallback = true;
    ++misses_;
    return response;
  }
  const auto it = cache_.find(std::string(symbols_.Name(request.goal_condition)));
  if (it == cache_.end() || it->second.empty()) {
    response.ok = true;
    response.used_fallback = true;
    ++misses_;
    return response;
  }
  response.ok = true;
  response.proposed_rules = it->second;
  ++hits_;
  return response;
}

std::vector<std::string> FileGuidanceChannel::conditions() const {
  std::vector<std::string> out;
  out.reserve(cache_.size());
  for (const auto& [name, rules] : cache_) {
    (void)rules;
    out.push_back(name);
  }
  return out;
}

}  // namespace rsi::kernel
