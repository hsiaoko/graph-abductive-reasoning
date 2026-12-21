#!/usr/bin/env bash
# Kernel 契约 pin。
#
# 这批头文件全是声明、没有行为，所以「行为契约」就是契约本身：
# 生成代码能否只依赖窄腰头文件编译出来、能否实现一个真实 metric、
# 以及 golden 侧类型是否对 Solver 不可见。
#
# 改 Kernel API 前后各跑一次。任一项 RED 则整体失败（退出码非 0）。
#
# 用法：scripts/check_kernel_contract.sh
set -u

cd "$(dirname "$0")/.." || exit 1

CXX="${CXX:-g++-14}"
STD="-std=c++20"
WARN="-Wall -Wextra"
INC="-I kernel/include"
INCLUDE_DIR="kernel/include/rsi/kernel"
PROBE="kernel/tests/solver_contract_probe.cc"
GOLDEN_HEADER="harness_api.h"
BIN="${TMPDIR:-/tmp}/rsi_kernel_contract_probe"

red=0
pass() { printf '  \033[32mGREEN\033[0m  %s\n' "$1"; }
fail() { printf '  \033[31mRED\033[0m    %s\n' "$1"; red=1; }

# 编译并运行一个自计数的单元测试。
# 测试的 main 用退出码表示成败，并用 "^  ok" / "^  FAIL" 前缀输出逐条断言，
# 所以这里不需要知道断言内容，只需要数行与转达失败项。
run_unit_test() {
  local label="$1"; shift
  local bin="${TMPDIR:-/tmp}/rsi_$(printf '%s' "$label" | tr -cd 'a-zA-Z0-9')"
  local out
  if ! out=$($CXX $STD $WARN -Wpedantic $INC -o "$bin" "$@" 2>&1); then
    fail "$label：编译失败"
    printf '%s\n' "$out" | head -12 | sed 's/^/        /'
    rm -f "$bin"
    return
  fi
  if out=$("$bin" 2>&1); then
    pass "$label：$(printf '%s' "$out" | grep -c '^  ok') 条断言全过"
  else
    fail "$label：断言未全过"
    printf '%s\n' "$out" | grep '^  FAIL' | sed 's/^/        /'
  fi
  rm -f "$bin"
}

echo "Kernel 契约 pin（$CXX $STD）"

# --- 1. 每个头文件自包含 ---------------------------------------------------
# 生成代码只 include 它需要的那一个头文件，因此每个头都必须能独立编译。
echo
echo "[1/12] 头文件自包含"
for h in "$INCLUDE_DIR"/*.h; do
  name=$(basename "$h")
  if out=$($CXX $STD $WARN $INC -fsyntax-only -x c++ "$h" 2>&1); then
    pass "$name"
  else
    fail "$name"
    printf '%s\n' "$out" | head -8 | sed 's/^/        /'
  fi
done

# --- 2. 探针编译 + 链接 ---------------------------------------------------
# 证明 SolverBase / SolverApi / Metric 的签名可被外部实现，
# 且论文度量 a_obs 能用 MatchQuery 写出来（契约可实现性）。
echo
echo "[2/12] 契约探针编译链接"
if out=$($CXX $STD $WARN -Wpedantic $INC -o "$BIN" "$PROBE" 2>&1); then
  pass "编译链接"
else
  fail "编译链接"
  printf '%s\n' "$out" | head -20 | sed 's/^/        /'
fi

# --- 3. 探针运行期断言 ---------------------------------------------------
# main 的退出码即断言：缺能力时走 Error 而非静默 0，且 Error 不携带数值。
echo
echo "[3/12] 探针运行期断言"
if [ -x "$BIN" ]; then
  if "$BIN"; then
    pass "6 条断言（退出码 0）"
  else
    fail "断言失败，退出码 $?"
  fi
else
  fail "探针未产出可执行文件，跳过"
fi

# --- 4. include 边界：golden 侧类型对 Solver 不可见 ----------------------
# R3 要求演化空间不得看见 golden label。隔离靠「不提供」而非约定，
# 因此这条必须机械核对：harness_api.h 在探针 include 树中出现次数须为 0。
echo
echo "[4/12] include 边界（R3 capability 隔离）"
count=$($CXX $STD $INC -H -fsyntax-only "$PROBE" 2>&1 | grep -c "$GOLDEN_HEADER")
if [ "$count" -eq 0 ]; then
  pass "探针 include 树中 $GOLDEN_HEADER 出现 0 次"
else
  fail "探针 include 树中 $GOLDEN_HEADER 出现 $count 次"
fi

# --- 5. solver/ 不得 include golden 侧头文件 ----------------------------
# 第 4 项查的是当前探针；这一项查的是规则本身，覆盖将来 LLM 生成的 Solver。
# Gate A 的静态校验以此为依据：只需查 include 列表，不需要数据流分析。
echo
echo "[5/12] solver/ include 规则"
if [ -d solver ]; then
  hits=$(grep -rln "rsi/kernel/$GOLDEN_HEADER" solver/ 2>/dev/null)
  if [ -z "$hits" ]; then
    pass "solver/ 下无文件 include $GOLDEN_HEADER"
  else
    fail "solver/ 下违规 include："
    printf '%s\n' "$hits" | sed 's/^/        /'
  fi
else
  pass "solver/ 尚不存在，跳过（规则在生成代码落地时生效）"
fi

# --- 6. 边界守卫的行为测试 ------------------------------------------------
# ValidateInstance 是 Instance 声明进入系统的那道边界。
# 每条检查配一个「只破坏这一个字段」的用例；缺了这一步，
# 一个恒返回 false 的实现也能通过除基线外的所有断言。
echo
echo "[6/12] ValidateInstance 行为测试"
run_unit_test "ValidateInstance" \
  kernel/src/validate_instance.cc kernel/tests/validate_instance_test.cc

# --- 7. 图存储的行为测试 --------------------------------------------------
# 覆盖两条论文要求的语义：属性缺失必须与「值为 0」区分（附录 B），
# 以及边按 (src,dst) 排序（HasEdge 二分与 MatrixGraph SetGraph 的共同前提）。
echo
echo "[7/12] Graph / SymbolTable 行为测试"
run_unit_test "Graph" kernel/src/graph.cc kernel/tests/graph_test.cc

# --- 8. 答案文本覆盖率的行为测试 ------------------------------------------
# 堵住 K2 的一个具体洞：前四条检查只约束已注册的 claim，
# 所以注册零条 claim 就能让它们空转通过，而 text 里可以写任何东西。
echo
echo "[8/12] ClaimTextCoverage 行为测试"
run_unit_test "ClaimTextCoverage" \
  kernel/src/answer_coverage.cc kernel/tests/answer_coverage_test.cc

# --- 9. CPU 匹配后端的行为测试 --------------------------------------------
# 重点覆盖「算错也不报错」的语义：属性缺失的三值处理、不可求值必须报
# kUnevaluable 而非当成 false、否定边原子不得用于候选生成、预算截断的标记。
echo
echo "[9/12] CpuMatchQuery 行为测试"
run_unit_test "CpuMatchQuery" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/match_query_cpu.cc \
  kernel/tests/match_query_test.cc

# --- 10. 证书存储与裁决状态机的行为测试 -----------------------------------
# 覆盖那些「错了也不报错」的不变量：未登记的 application_id、叶前提不属 E_O、
# 派生前提未 certified、Invalidate 的传递性与幂等性、sibling 保留。
echo
echo "[10/12] CertificateStore 行为测试"
run_unit_test "CertificateStore" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/certificate.cc \
  kernel/tests/certificate_test.cc

# --- 11. 账本的行为测试 ---------------------------------------------------
# 三条「错了也不报错」的性质：ε 下界（终止性前提）、钳制（remaining 不得为负，
# 否则调度策略会把负余额当成还有很多预算）、搜索与预留预算分离。
echo
echo "[11/12] Ledger 行为测试"
run_unit_test "Ledger" kernel/src/ledger.cc kernel/tests/ledger_test.cc

# --- 12. KernelRuntime 端到端测试 -----------------------------------------
# 第一个把 Graph / 枚举 / CertificateStore / Ledger / K2 串起来跑的测试。
# 重点是 K2 的六条检查，每条都能被一个看起来正常的 Solution 单独绕过。
echo
echo "[12/12] KernelRuntime 端到端"
run_unit_test "KernelRuntime" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/answer_coverage.cc \
  kernel/src/certificate.cc kernel/src/ledger.cc kernel/src/match_query_cpu.cc \
  kernel/src/kernel_runtime.cc kernel/tests/kernel_runtime_test.cc

echo
rm -f "$BIN"
if [ "$red" -eq 0 ]; then
  echo "全部 GREEN"
  exit 0
fi
echo "存在 RED，契约被破坏"
exit 1
