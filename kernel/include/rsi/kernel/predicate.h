// 谓词求值：论文 §3 的四种谓词在给定完整绑定下的三值语义。
//
// 单独成一份的原因：匹配器（CpuMatchQuery）与证书器（CertificateStore）都
// 需要判断「这个原子在这个绑定下成立吗」。各写一份会让两边对「什么算真」
// 的判断随时间漂移，而漂移是静默的——匹配阶段认为成立的绑定，到证书阶段
// 被判为不成立，表现为 motif 能通过 Ground 却永远拿不到证书，日志里看不出
// 两处判据不一致。
#ifndef RSI_KERNEL_PREDICATE_H_
#define RSI_KERNEL_PREDICATE_H_

#include <string>

#include "rsi/kernel/graph.h"
#include "rsi/kernel/language.h"
#include "rsi/kernel/types.h"

namespace rsi::kernel {

// 三值真值。
//
// kUnknown 与 kFalse 必须分开：属性缺失时 `x.A > 10` 既不为真也不为假。
// 论文对应用级的规定是「Unavailable evidence or an unfinished check leaves it
// unresolved」，对度量级的规定是「Without validated controls, d_ctrl is
// unknown, not zero」。同一条纪律在两个层级上生效。
enum class AtomTruth : std::uint8_t { kTrue, kFalse, kUnknown };

// 三值逻辑的否定：未知的否定仍是未知。
AtomTruth NegateTruth(AtomTruth t) noexcept;

// 该原子在这张图上是否**原则上**可求值。
//
// 返回 false 的四种情况，全部是能力缺失而不是数据缺失：
//   - MlPredicate：需要 MlModelRegistry，当前无
//   - 引用未声明的属性列
//   - 类别属性上使用 lt/le/gt/ge（字典编码序比较无意义）
//   - 属性比较的常量无法解析为数值
//
// 这四种必须与「属性值缺失」区分开：前者应让整体结果变成 kUnevaluable，
// 后者只是让这一个原子取 kUnknown。混为一谈会让能力缺失被当成正常的
// 证据不足，从而永远查不出来。
bool AtomEvaluable(const Graph& graph, const Atom& atom);

// 在完整绑定下求值一个原子。
//
// 返回 false 表示不可求值（此时 *truth 无意义），调用方必须把整体结果标为
// kUnevaluable 而不是当成 kFalse。返回 true 时 *truth 是有效判定。
//
// binding 必须是完整的：所有被 atom 引用的变量都已绑定。
// 未绑定的变量按 kUnknown 处理而不是崩溃，因为部分绑定在 motif 层是合法的，
// 调用方可能拿一个尚未完整的绑定来试探。
bool EvalAtom(const Graph& graph, const Atom& atom, const Binding& binding,
              AtomTruth* truth);

// 比较运算符求值。单独暴露是为了让 CertificateStore 与 CpuMatchQuery
// 共用同一套语义，包括类别属性上禁用序比较这条规则。
bool CompareValues(double lhs, CompareOp op, double rhs) noexcept;

// 把常量字符串解析为数值。
//
// 尾随非空白字符视为解析失败：类别属性的字典编码由 loader 负责写成一个数，
// 因此这里不接受 "abc" 之类的字面量。接受 "42"、"42.5"、"  42  "。
bool ParseConstant(const std::string& text, double* out);

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_PREDICATE_H_
