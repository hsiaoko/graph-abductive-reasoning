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

}  // namespace rsi::kernel
