// guidance 缓存：LLM 提出的规则模板的持久化格式与读取器。
//
// 为什么需要缓存而不是每次推理都调 LLM：
//   1. 论文的模板缓存设计——「We cache these templates and reuse them for
//      later goals with condition g. New LLM calls are needed only for a new
//      condition or to refine templates from Evaluation outcomes.」
//      FinReflectKG 的 555 案 goal condition 全是 discloses（实测 555/555），
//      因此一次请求就覆盖全部案例。
//   2. 可复现。演化期 fitness 必须走冷路径且可重放，
//      一个每次返回不同模板的通道会让 run 间方差淹没变体间方差，
//      而 G1 测的正是变体间方差。
//   3. 按 A′ 的分工，LLM 调用在 Python 侧；C++ 只读产物。
//
// 格式与 case IR 同构：行式 + 记录类型标签，制表符分隔。
// **存符号名而不是符号 id**，因为 id 取决于图构建顺序，图一重建就全部失效；
// 名字是稳定的，加载时用 SymbolTable 解析。
#ifndef RSI_KERNEL_GUIDANCE_CACHE_H_
#define RSI_KERNEL_GUIDANCE_CACHE_H_

#include <string>
#include <unordered_map>
#include <vector>

#include "rsi/kernel/graph.h"
#include "rsi/kernel/language.h"
#include "rsi/kernel/solver_api.h"

namespace rsi::kernel {

inline constexpr int kGuidanceCacheVersion = 1;

// 按 goal condition 分组的模板集。
// 键是 goal condition 的**符号名**（例如 "discloses"），不是 id。
using TemplateCache =
    std::unordered_map<std::string, std::vector<Rule>>;

// 读取 guidance 缓存并用 symbols 把名字解析成 id。
//
// 任何格式错误都返回 false 并在 *error 里带行号。
// 未知符号（缓存里出现了图中不存在的类型或关系名）也报错而不是跳过：
// 跳过会让一个模板静默少一个约束，从而匹配到本该被排除的子图，
// 那看起来像「假设质量差」而实际是加载丢了东西。
// symbols 取**非 const** 引用：Pattern::query_vars 存的是变量名的 SymbolId，
// 而变量名（x0 / x1 / ...）不是图里的实体类型或关系名，需要 intern 进去。
// 让符号表多出几个变量名是无害的，反过来若用「模板内下标」当 SymbolId，
// query_vars 就失去了名字信息，诊断时看不出哪个变量是哪个。
bool LoadGuidanceCache(const std::string& path, SymbolTable& symbols,
                       TemplateCache* out, std::string* error);

// GuidanceChannel 的文件实现。
//
// 命中缓存则返回对应 goal condition 的模板；未命中返回 used_fallback = true
// 且 proposed_rules 为空，即论文 §5.2 的 canonical order 退化路径。
// **不猜、不做模糊匹配**：按近似 goal condition 返回别的模板会让
// 「这个假设是为这个目标提的」这条前提失效，而 K1 的整个解释力依赖它。
class FileGuidanceChannel final : public GuidanceChannel {
 public:
  // 需要 symbols 是因为 GuidanceRequest 带的是 goal condition 的 SymbolId，
  // 而缓存按**名字**索引（名字在图重建后仍稳定，id 不稳定）。
  // symbols 的生命周期必须长于本对象。
  FileGuidanceChannel(TemplateCache cache, const SymbolTable& symbols);

  GuidanceResponse Send(const GuidanceRequest& request) override;

  // 缓存里有哪些 goal condition，供诊断与 harness 校验用。
  std::vector<std::string> conditions() const;

  // 命中与未命中计数。未命中非零意味着有案例走了 canonical fallback，
  // 此时不能声称 LLM 提议带来了收益（GARAgent jev_guide.md 记录过该陷阱：
  // fallbacks 非零则不能声称模型排序有收益）。
  std::size_t hits() const noexcept { return hits_; }
  std::size_t misses() const noexcept { return misses_; }

 private:
  TemplateCache cache_;
  const SymbolTable& symbols_;
  std::size_t hits_ = 0;
  std::size_t misses_ = 0;
};

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_GUIDANCE_CACHE_H_
