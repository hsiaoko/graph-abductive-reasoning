#!/usr/bin/env bash
# 把谱系里某一代的 solver.cc 编成可被当前驱动加载的 .so。
#
# 为什么需要它：插件经 vtable 调 SolverApi 的虚函数，槽位偏移在插件编译期定死。
# SolverApi 的虚函数集合一变（见 solver_api.h 的 kSolverApiAbiVersion），
# 旧 .so 配新驱动就会调到错误的函数 → **静默 SIGSEGV、零诊断**。加载器现在会
# 核对插件导出的 rsi_solver_abi 并大声拒绝不匹配的（architecture.md §15.23 五）。
#
# 而历史代的 solver.cc 是当时的契约样板，没有这个导出。**不能直接改入库的
# solver.cc**：cache_key = gen{N}-{solver.cc 的 content_hash}，改一个字符就让
# manifest 里的哈希对不上、溯源断掉。所以这里把导出追加到 /tmp 下的**副本**再编。
#
# 用法：scripts/build_lineage_solver.sh <gen目录名> [输出.so路径]
#   例：scripts/build_lineage_solver.sh gen5 /tmp/gen5.so
set -euo pipefail

cd "$(dirname "$0")/.."

gen="${1:?用法：build_lineage_solver.sh <gen目录名> [输出.so路径]}"
src="eval/lineage/${gen}/solver.cc"
[ -f "$src" ] || { echo "找不到 $src" >&2; exit 1; }
out="${2:-/tmp/${gen}_lineage.so}"
CXX="${CXX:-g++-14}"
INC="-I kernel/include -I solver/include"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# 已经有该导出就不重复追加（新代的样板自带它，重复定义会编译失败）。
cp "$src" "$tmp/solver.cc"
if ! grep -q 'rsi_solver_abi' "$tmp/solver.cc"; then
  cat >> "$tmp/solver.cc" <<'SHIM'

// --- 由 scripts/build_lineage_solver.sh 追加（仅存在于构建副本，入库源码未改）---
extern "C" unsigned rsi_solver_abi() {
  return rsi::kernel::kSolverApiAbiVersion;
}
SHIM
  echo "  （已追加 rsi_solver_abi 导出到构建副本；入库的 $src 未改动）" >&2
fi

# 与 improver/llm_author.py 的 gate_0 同一套标志：-O2 -fPIC -shared，
# 且**不链任何 Kernel 的 .cc**（Kernel 只在主程序里，由 -rdynamic 导出；
# 插件自己链一份会有两个 CertificateStore，见 dlopen_solver.h 的情形 A/B/C）。
$CXX -std=c++20 -Wall -Wextra -O2 -fPIC -shared $INC -o "$out" "$tmp/solver.cc"
echo "$out"
