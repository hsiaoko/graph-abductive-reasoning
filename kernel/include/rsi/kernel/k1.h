// K1：外部 fitness 的计算。
//
// 三个分量的来源与理由见 harness_api.h 的 K1Components 注释，
// 实测数据见 architecture.md §15.2 ②。这里只说实现上的两件事。
//
// 一、结构分量从 certified_chains 派生，不从 answer.text 派生。
// 实测 corr(答案长度, 叙述 token F1) = +0.818，比对自由文本会让演化压力
// 走向「把答案写长」。从链派生与文本长度无关，且天然满足 K2 的
// Claims(a) ⊆ Facts(C)。
//
// 二、narrative_token_f1 **不在这里实现**，只在 Python 侧算。
// 它必须与 GraphRAG/src/graphrag/evaluation/metrics.py 的 normalize_answer
// 逐字一致才与既有基线（555 案 mean = 0.1942）可比，而 Python 正则的 \w
// 是 Unicode 感知的，C++ 精确复刻需要 UTF-8 解码加 Unicode 类别表，
// 为一个只报告、不进 fitness 的指标付这个代价不值得（详见下方注释块）。
// eval/answer_metrics.py 是原件的逐字复制品，
// tools/verify_answer_metrics.py 在同一批真实预测上逐案比对两者，容差 1e-12。
#ifndef RSI_KERNEL_K1_H_
#define RSI_KERNEL_K1_H_

#include <string>
#include <vector>

#include "rsi/kernel/certificate.h"
#include "rsi/kernel/harness_api.h"
#include "rsi/kernel/language.h"

namespace rsi::kernel {

// 本文件**不含**答案文本相似度的实现。
//
// 曾在这里复刻过 GraphRAG/src/graphrag/evaluation/metrics.py 的
// normalize_answer，结果在 FinReflectKG 的 555 案上有 14 案与 Python 不一致，
// 最大逐案差 1.645e-02。根因是 Python 正则的 \w 是 Unicode 感知的：
// U+2019（’）在 Python 里不是词字符，所以 "the’" 里的 "the" 会被当独立词
// 删掉；C++ 版为了让 "éa" 不被拆开而把 >= 0x80 的字节一律当词字符，
// 于是整个词串变成 "the\xe2\x80\x99"，不删。精确复刻需要 UTF-8 解码加
// Unicode 类别表，为一个**只报告、不进 fitness** 的指标付这个代价不值得，
// 而且两份实现的漂移无法根除。
//
// 因此叙述 token F1 由 eval/answer_metrics.py 在 Python 侧计算，
// tools/verify_answer_metrics.py 拿它与 GraphRAG 原件逐案比对。
// 本文件只算进 fitness 的三个结构分量。

struct K1Inputs {
  const Solution* solution = nullptr;
  // 提供 golden_path 与 observation。被排除的案（无 golden）应传 nullptr，
  // ComputeK1 会返回全 0 且 has_golden = false 的分量集。
  const Instance* instance = nullptr;
  // 用来把 Chain::steps 的 CertificateRef 解析成 grounding。
  // Chain 本身只带不透明句柄与 retained_motifs，而 motif 的 θ 是**部分**绑定，
  // 完整 grounding 只存在证书节点里。
  const CertificateStore* certificates = nullptr;
};

// 计算 K1 的全部分量。不合成标量——合成是 MakeFitnessKey 的事，
// 分开是为了让 harness 能单独报告每个分量（诊断时需要知道是覆盖率低
// 还是路径结构错，而不是只看到一个合成分）。
K1Components ComputeK1(const K1Inputs& inputs);

// 按固定字典序 entity_coverage → path_f1 组装键。cost 由调用方从账本取。
//
// cost 不从 K1Components 里取，因为账本的分量是多维的，
// 「哪个分量当 cost」是 ObjectiveSpec 与实例预算的事，不该由 K1 决定。
FitnessKey MakeFitnessKey(const K1Components& k1, double cost) noexcept;

// 从认证链派生「答案涉及的顶点集合」与「答案断言的三元组集合」。
//
// 暴露出来是为了可测试：ComputeK1 的正确性完全取决于这一步，
// 而它的输入是证书存储里的不透明句柄，不便在测试里直接构造。
struct DerivedAnswer {
  std::vector<VertexId> vertices;                    // 去重，升序
  std::vector<std::tuple<VertexId, SymbolId, VertexId>> triples;  // 去重，升序
};

DerivedAnswer DeriveFromChains(const Solution& solution,
                               const CertificateStore& certificates);

}  // namespace rsi::kernel

#endif  // RSI_KERNEL_K1_H_
