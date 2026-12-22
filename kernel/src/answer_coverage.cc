#include <cctype>
#include <string>
#include <vector>

#include "rsi/kernel/language.h"

namespace rsi::kernel {
namespace {

bool IsSpace(unsigned char c) {
  return std::isspace(c) != 0;
}

}  // namespace

double ClaimTextCoverage(const Answer& answer,
                         std::vector<std::string>* violations) {
  auto report = [violations](const std::string& msg) {
    if (violations != nullptr) violations->push_back(msg);
  };

  const std::string& text = answer.text;
  if (text.empty()) {
    // 无可覆盖内容。空答案是否合法由 K2 的其他检查决定（有认证链却给空答案
    // 属违规），不在这里判，否则一个函数要同时管两件事。
    return 1.0;
  }

  std::vector<unsigned char> covered(text.size(), 0);
  for (std::size_t i = 0; i < answer.claims.size(); ++i) {
    const Answer::Claim& c = answer.claims[i];
    if (c.text_begin > c.text_end || c.text_end > text.size()) {
      report("claim[" + std::to_string(i) + "] 区间 [" +
             std::to_string(c.text_begin) + ", " + std::to_string(c.text_end) +
             ") 越界或反转，text 长度 " + std::to_string(text.size()));
      continue;
    }
    for (std::size_t p = c.text_begin; p < c.text_end; ++p) covered[p] = 1;
  }

  // 分母只数非空白字符：claim 之间的空格与换行是排版，不是断言内容。
  // 若把空白计入，Solver 可以用大量空白稀释未覆盖率。
  std::size_t total = 0;
  std::size_t hit = 0;
  for (std::size_t p = 0; p < text.size(); ++p) {
    if (IsSpace(static_cast<unsigned char>(text[p]))) continue;
    ++total;
    if (covered[p] != 0) ++hit;
  }
  if (total == 0) return 1.0;
  return static_cast<double>(hit) / static_cast<double>(total);
}

std::string EdgeFactId(VertexId src, SymbolId label, VertexId dst) {
  return "e(" + std::to_string(src) + "," + std::to_string(label) + "," +
         std::to_string(dst) + ")";
}

bool ParseEdgeFactId(const std::string& text, VertexId* src, SymbolId* label,
                     VertexId* dst) {
  if (src == nullptr || label == nullptr || dst == nullptr) return false;
  // 严格校验形状，不用 sscanf 的宽松解析：sscanf 会把 "e(1,2,3)xyz" 也
  // 解析成功，而那意味着某个调用方拼错了格式却没人发现。
  if (text.size() < 6 || text[0] != 'e' || text[1] != '(' ||
      text.back() != ')') {
    return false;
  }
  const std::string body = text.substr(2, text.size() - 3);
  std::size_t first = body.find(',');
  if (first == std::string::npos) return false;
  std::size_t second = body.find(',', first + 1);
  if (second == std::string::npos) return false;
  if (body.find(',', second + 1) != std::string::npos) return false;

  auto parse_int = [](const std::string& part, long long* out) {
    if (part.empty()) return false;
    const char* begin = part.c_str();
    char* end = nullptr;
    const long long value = std::strtoll(begin, &end, 10);
    if (end != begin + part.size()) return false;
    *out = value;
    return true;
  };
  long long a = 0;
  long long b = 0;
  long long c = 0;
  if (!parse_int(body.substr(0, first), &a)) return false;
  if (!parse_int(body.substr(first + 1, second - first - 1), &b)) return false;
  if (!parse_int(body.substr(second + 1), &c)) return false;
  *src = static_cast<VertexId>(a);
  *label = static_cast<SymbolId>(b);
  *dst = static_cast<VertexId>(c);
  return true;
}

}  // namespace rsi::kernel
