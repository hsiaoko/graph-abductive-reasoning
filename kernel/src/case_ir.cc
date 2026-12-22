#include "rsi/kernel/case_ir.h"

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace rsi::kernel {
namespace {

// 按制表符切分一行。不用 getline 的流式写法，因为它会把连续制表符
// 之间的空字段吞掉，而空字段在 TSV 里是有意义的（例如 excluded_reason
// 为空表示这一案没被排除）。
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

// 严格整数解析。strtol 会把 "12abc" 解析成 12 并静默丢掉尾巴，
// 而列错位产生的往往正是这种半截数字。
bool ParseInt(const std::string& text, long long* out) {
  if (text.empty()) return false;
  const char* begin = text.c_str();
  char* end = nullptr;
  errno = 0;
  const long long value = std::strtoll(begin, &end, 10);
  if (end != begin + text.size()) return false;  // 有尾随字符
  if (errno == ERANGE) return false;
  *out = value;
  return true;
}

std::string LineError(std::size_t line_no, const std::string& msg) {
  return "第 " + std::to_string(line_no) + " 行：" + msg;
}

}  // namespace

std::string EscapeField(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  // 反斜杠必须最先处理，否则下面产生的 "\t" 里的反斜杠会被再转义一次。
  // 见 case_ir.h 的注释与 data/loaders/case_ir.py 的 escape_field。
  for (const char c : text) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '\t': out += "\\t"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

std::string UnescapeField(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\\' && i + 1 < text.size()) {
      const char next = text[i + 1];
      if (next == 'n') { out.push_back('\n'); ++i; continue; }
      if (next == 't') { out.push_back('\t'); ++i; continue; }
      if (next == 'r') { out.push_back('\r'); ++i; continue; }
      if (next == '\\') { out.push_back('\\'); ++i; continue; }
    }
    out.push_back(text[i]);
  }
  return out;
}

bool LoadCaseIr(const std::string& path, std::vector<CaseIr>* out,
                std::string* error) {
  if (out == nullptr || error == nullptr) return false;
  auto fail = [error](const std::string& msg) {
    *error = msg;
    return false;
  };

  std::ifstream in(path);
  if (!in) return fail("无法打开 " + path);

  out->clear();
  std::unordered_map<std::string, std::size_t> index;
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
      if (f.size() != 2) return fail(LineError(line_no, "VERSION 需要 2 列"));
      long long version = 0;
      if (!ParseInt(f[1], &version)) {
        return fail(LineError(line_no, "VERSION 不是整数：" + f[1]));
      }
      if (version != kCaseIrVersion) {
        return fail("case IR 版本不符：文件为 " + f[1] + "，本 Kernel 期望 " +
                    std::to_string(kCaseIrVersion));
      }
      saw_version = true;
      continue;
    }

    // 其余记录都必须先有 VERSION 与所属的 CASE。
    // 顺序检查不是形式主义：没有它就会在 CASE 之前收到 GP_ENT，
    // 而那时还不知道这一案有几槽，position 的连续性无从校验。
    if (!saw_version) {
      return fail(LineError(line_no, "VERSION 记录必须是第一条数据行"));
    }
    if (f.size() < 2) return fail(LineError(line_no, "缺少 case_id 列"));

    const std::string& case_id = f[1];

    if (type == "CASE") {
      if (f.size() != 5) {
        return fail(LineError(line_no, "CASE 需要 5 列，实得 " +
                                      std::to_string(f.size())));
      }
      if (index.count(case_id) != 0) {
        return fail(LineError(line_no, "case_id 重复：" + case_id));
      }
      index[case_id] = out->size();
      CaseIr c;
      c.case_id = case_id;
      c.question_text = UnescapeField(f[2]);
      c.golden_answer_text = UnescapeField(f[3]);
      c.excluded_reason = UnescapeField(f[4]);
      out->push_back(std::move(c));
      continue;
    }

    const auto it = index.find(case_id);
    if (it == index.end()) {
      return fail(LineError(line_no, "记录 " + type + " 出现在其 CASE 行之前：" +
                                    case_id));
    }
    CaseIr& c = (*out)[it->second];

    // 需要 arity 检查的记录类型集中处理。列数不对几乎总是转义漏了
    // （文本里的裸制表符把一行切成更多列），所以错误信息要点明这一点。
    auto need = [&](std::size_t n) -> bool {
      if (f.size() != n) {
        *error = LineError(line_no, type + " 需要 " + std::to_string(n) +
                                       " 列，实得 " + std::to_string(f.size()) +
                                       "（多半是文本字段里有未转义的制表符）");
        return false;
      }
      return true;
    };
    auto int_field = [&](std::size_t i, long long* v) -> bool {
      if (!ParseInt(f[i], v)) {
        *error = LineError(line_no, type + " 第 " + std::to_string(i) +
                                       " 列不是整数：" + f[i]);
        return false;
      }
      return true;
    };

    if (type == "GOAL") {
      if (!need(3)) return false;
      long long v = 0;
      if (!int_field(2, &v)) return false;
      if (c.goal_condition != kInvalidSymbol) {
        return fail(LineError(line_no, "一案只允许一个 GOAL 记录"));
      }
      c.goal_condition = static_cast<SymbolId>(v);
    } else if (type == "ANCHOR") {
      if (!need(3)) return false;
      long long v = 0;
      if (!int_field(2, &v)) return false;
      c.observation_anchors.push_back(static_cast<VertexId>(v));
    } else if (type == "OBS_FACT") {
      if (!need(3)) return false;
      c.observation_facts.push_back(UnescapeField(f[2]));
    } else if (type == "MASKED") {
      if (!need(3)) return false;
      c.masked_facts.push_back(UnescapeField(f[2]));
    } else if (type == "CTRL_VIS") {
      if (!need(3)) return false;
      long long v = 0;
      if (!int_field(2, &v)) return false;
      c.controls_visible.push_back(static_cast<VertexId>(v));
    } else if (type == "CTRL_TEST") {
      if (!need(3)) return false;
      long long v = 0;
      if (!int_field(2, &v)) return false;
      c.controls_test.push_back(static_cast<VertexId>(v));
    } else if (type == "VALIDATED") {
      if (!need(3)) return false;
      c.validated_facts.push_back(UnescapeField(f[2]));
    } else if (type == "GP_NODE" || type == "GP_REL" || type == "GP_PROV") {
      if (!need(4)) return false;
      long long pos = 0;
      if (!int_field(2, &pos)) return false;
      if (pos < 0) return fail(LineError(line_no, "position 为负"));
      const auto p = static_cast<std::size_t>(pos);
      c.has_golden_path = true;
      if (type == "GP_NODE") {
        long long v = 0;
        if (!int_field(3, &v)) return false;
        if (p != c.golden_path.nodes.size()) {
          return fail(LineError(line_no, "GP_NODE 的 position 不连续：期望 " +
                std::to_string(c.golden_path.nodes.size()) + " 实得 " + f[2]));
        }
        c.golden_path.nodes.push_back(static_cast<VertexId>(v));
      } else if (type == "GP_REL") {
        long long v = 0;
        if (!int_field(3, &v)) return false;
        if (p != c.golden_path.relations.size()) {
          return fail(LineError(line_no, "GP_REL 的 position 不连续"));
        }
        c.golden_path.relations.push_back(static_cast<SymbolId>(v));
      } else {
        if (p != c.golden_path.provenance.size()) {
          return fail(LineError(line_no, "GP_PROV 的 position 不连续"));
        }
        c.golden_path.provenance.push_back(UnescapeField(f[3]));
      }
    } else if (type == "GP_ENT") {
      if (!need(7)) return false;
      long long pos = 0;
      if (!int_field(2, &pos)) return false;
      long long vertex = 0;
      if (!int_field(5, &vertex)) return false;
      CaseGoldenEntity e;
      if (pos < 0) return fail(LineError(line_no, "position 为负"));
      if (static_cast<std::size_t>(pos) != c.golden_path.entities.size()) {
        // 槽数变长（2-hop 三槽、3-hop 四槽），因此这里检查的是连续性
        // 而不是某个固定上限。固定三槽模型会丢掉全部 3-hop 案的中间实体。
        return fail(LineError(line_no, "GP_ENT 的 position 不连续：期望 " +
              std::to_string(c.golden_path.entities.size()) + " 实得 " + f[2]));
      }
      e.position = static_cast<std::size_t>(pos);
      e.graph_name = UnescapeField(f[3]);
      e.display_name = UnescapeField(f[4]);
      e.vertex = static_cast<VertexId>(vertex);
      e.entity_type = UnescapeField(f[6]);
      c.has_golden_path = true;
      c.golden_path.entities.push_back(std::move(e));
    } else if (type == "STRATUM") {
      if (!need(4)) return false;
      c.strata.emplace_back(UnescapeField(f[2]), UnescapeField(f[3]));
    } else {
      return fail(LineError(line_no, "未知记录类型：" + type));
    }
  }

  if (!saw_version) return fail("文件里没有 VERSION 记录");
  if (out->empty()) return fail("文件里没有 CASE 记录");
  return true;
}

}  // namespace rsi::kernel
