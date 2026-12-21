#include "rsi/kernel/predicate.h"

#include <cstdlib>
#include <variant>

namespace rsi::kernel {

AtomTruth NegateTruth(AtomTruth t) noexcept {
  if (t == AtomTruth::kTrue) return AtomTruth::kFalse;
  if (t == AtomTruth::kFalse) return AtomTruth::kTrue;
  return AtomTruth::kUnknown;
}

bool CompareValues(double lhs, CompareOp op, double rhs) noexcept {
  switch (op) {
    case CompareOp::kEq: return lhs == rhs;
    case CompareOp::kNe: return lhs != rhs;
    case CompareOp::kLt: return lhs < rhs;
    case CompareOp::kLe: return lhs <= rhs;
    case CompareOp::kGt: return lhs > rhs;
    case CompareOp::kGe: return lhs >= rhs;
  }
  return false;
}

bool ParseConstant(const std::string& text, double* out) {
  if (text.empty() || out == nullptr) return false;
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (end == text.c_str()) return false;  // 一个字符都没消费
  while (*end != '\0') {
    if (*end != ' ' && *end != '\t') return false;
    ++end;
  }
  *out = value;
  return true;
}

namespace {

// 类别属性只允许 eq / ne。字典编码成整数后，lt/gt 会按编码顺序比较，
// 得出「CEO < CFO」这种无意义但不报错的判定（graph.h 的 AttributeKind）。
bool OrderOpAllowedOn(const AttributeColumn* col, CompareOp op) {
  if (col == nullptr) return false;
  if (col->kind == AttributeKind::kNumeric) return true;
  return op == CompareOp::kEq || op == CompareOp::kNe;
}

}  // namespace

bool AtomEvaluable(const Graph& graph, const Atom& atom) {
  if (std::holds_alternative<MlPredicate>(atom.body)) {
    // CPU 侧没有 MlModelRegistry。ML 谓词的求值必须由注册表提供的
    // 精确条目（model name + version + threshold + input representation）
    // 支撑，缺注册表时不能猜。
    return false;
  }
  if (std::get_if<EdgePredicate>(&atom.body) != nullptr) {
    return true;  // 边存在性总是可判定的
  }
  if (const auto* a = std::get_if<AttributeCompare>(&atom.body)) {
    const AttributeColumn* col = graph.FindAttribute(a->attribute);
    if (!OrderOpAllowedOn(col, a->op)) return false;
    double unused = 0.0;
    return ParseConstant(a->constant, &unused);
  }
  if (const auto* p = std::get_if<AttributePairCompare>(&atom.body)) {
    const AttributeColumn* lhs = graph.FindAttribute(p->attribute_x);
    const AttributeColumn* rhs = graph.FindAttribute(p->attribute_y);
    return OrderOpAllowedOn(lhs, p->op) && OrderOpAllowedOn(rhs, p->op);
  }
  return false;
}

bool EvalAtom(const Graph& graph, const Atom& atom, const Binding& binding,
              AtomTruth* truth) {
  if (truth == nullptr) return false;
  *truth = AtomTruth::kUnknown;

  if (std::holds_alternative<MlPredicate>(atom.body)) return false;

  if (const auto* e = std::get_if<EdgePredicate>(&atom.body)) {
    const auto src = binding.Lookup(e->var_src);
    const auto dst = binding.Lookup(e->var_dst);
    // 未绑定的变量：证据不可得，不是假。
    if (!src.has_value() || !dst.has_value()) {
      *truth = AtomTruth::kUnknown;
      return true;
    }
    const bool holds = graph.HasEdge(*src, *dst, e->label);
    *truth = holds ? AtomTruth::kTrue : AtomTruth::kFalse;
    return true;
  }

  if (const auto* a = std::get_if<AttributeCompare>(&atom.body)) {
    const AttributeColumn* col = graph.FindAttribute(a->attribute);
    if (!OrderOpAllowedOn(col, a->op)) return false;
    double constant = 0.0;
    if (!ParseConstant(a->constant, &constant)) return false;
    const auto vx = binding.Lookup(a->var_x);
    if (!vx.has_value()) return true;  // 保持 kUnknown
    double value = 0.0;
    if (!graph.GetAttribute(*vx, a->attribute, &value)) return true;  // 属性缺失
    *truth = CompareValues(value, a->op, constant) ? AtomTruth::kTrue
                                                   : AtomTruth::kFalse;
    return true;
  }

  if (const auto* p = std::get_if<AttributePairCompare>(&atom.body)) {
    const AttributeColumn* lhs = graph.FindAttribute(p->attribute_x);
    const AttributeColumn* rhs = graph.FindAttribute(p->attribute_y);
    if (!OrderOpAllowedOn(lhs, p->op) || !OrderOpAllowedOn(rhs, p->op)) {
      return false;
    }
    const auto vx = binding.Lookup(p->var_x);
    const auto vy = binding.Lookup(p->var_y);
    if (!vx.has_value() || !vy.has_value()) return true;
    double a = 0.0;
    double b = 0.0;
    if (!graph.GetAttribute(*vx, p->attribute_x, &a)) return true;
    if (!graph.GetAttribute(*vy, p->attribute_y, &b)) return true;
    *truth = CompareValues(a, p->op, b) ? AtomTruth::kTrue : AtomTruth::kFalse;
    return true;
  }

  return false;
}

}  // namespace rsi::kernel
