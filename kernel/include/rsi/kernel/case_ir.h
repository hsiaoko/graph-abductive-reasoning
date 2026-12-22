// case IR 的读取器。
//
// 格式规范在 data/loaders/case_ir.py 的模块 docstring 里，那是唯一权威来源。
// 本文件只做解析与校验，不重新定义格式。
//
// 为什么是 TSV 而不是 JSON：C++ 侧要读它，而 MatrixGraph 只带了 yaml-cpp、
// 没有 nlohmann/json。case IR 的结构是扁平的，逐行读加按首列分派几十行就够，
// 且格式错误能精确定位到行号——JSON 解析器给的位置通常没这么有用。
//
// Python 侧同时写 JSON（每案一份）供人排查 golden 解析错误，
// 两份产物由同一次 loader 运行产生，因此不会不一致。
#ifndef RSI_KERNEL_CASE_IR_H_
#define RSI_KERNEL_CASE_IR_H_

#include <string>
#include <utility>
#include <vector>

#include "rsi/kernel/types.h"

namespace rsi::kernel {

// 必须与 data/loaders/case_ir.py 的 CASE_IR_VERSION 一致。
// 两处常量是刻意冗余的：跨语言没有单一来源可用，而版本不一致时读到的是
// 错位的列。加载时核对，不一致直接拒绝。
inline constexpr int kCaseIrVersion = 1;

struct CaseGoldenEntity {
  std::size_t position = 0;
  std::string graph_name;    // 图里的真实实体名
  std::string display_name;  // QA 的展示名，仅供报告，不可用于匹配
  VertexId vertex = kInvalidVertex;
  std::string entity_type;
};

struct CaseGoldenPath {
  std::vector<VertexId> nodes;
  std::vector<SymbolId> relations;
  // 槽数**变长**：2-hop 案 3 槽、3-hop 案 4 槽。
  // 用固定三槽模型会丢掉全部 3-hop 案的中间实体。
  std::vector<CaseGoldenEntity> entities;
  std::vector<std::string> provenance;
};

struct CaseIr {
  std::string case_id;
  std::string question_text;
  std::string golden_answer_text;
  // 非空表示这一案被排除。排除的案仍会出现在 IR 里，因为
  // 「哪些案被排除」直接影响所有分数的口径，静默丢弃会让不同实验不可比。
  std::string excluded_reason;

  SymbolId goal_condition = kInvalidSymbol;
  std::vector<VertexId> observation_anchors;
  std::vector<std::string> observation_facts;
  std::vector<std::string> masked_facts;
  std::vector<VertexId> controls_visible;
  std::vector<VertexId> controls_test;
  std::vector<std::string> validated_facts;

  bool has_golden_path = false;
  CaseGoldenPath golden_path;

  std::vector<std::pair<std::string, std::string>> strata;

  bool excluded() const { return !excluded_reason.empty(); }
};

// 转义一个文本字段，与 data/loaders/case_ir.py 的 escape_field 逐字对应。
//
// 顺序有意义：必须先转义反斜杠。先转 \t 再转反斜杠的话，
// 刚产生的 "\t" 里那个反斜杠会被再转义一次，变成 "\\t"，
// 反转义时还原成字面的 "\t" 两个字符而不是制表符。
//
// 两侧各一份实现是不可避免的（跨语言没有单一来源），因此约定必须写在
// 一处并被两边引用：case_ir.py 的 escape_field 是权威定义，本函数照它实现。
// 逐案往返（escape → unescape == 原文）由 case_ir_test 覆盖。
std::string EscapeField(const std::string& text);

// 反转义一个字段。escape 的逆运算，逐字符扫描。
//
// 不用链式 replace：链式 replace 无法区分「原文里的 \\t」（应还原成
// 反斜杠加 t）与「转义产生的 \t」（应还原成制表符）。
std::string UnescapeField(const std::string& text);

// 读取整个 case IR 文件。
//
// 任何格式错误都返回 false 并在 *error 里带上**行号**。不带行号的错误信息
// 在几十万行的文件里等于没有：TSV 的危险正在于一个未转义的制表符会让
// 某一行的列数错位，而错位可能要到很后面才表现出来。
bool LoadCaseIr(const std::string& path, std::vector<CaseIr>* out,
                std::string* error);

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_CASE_IR_H_
