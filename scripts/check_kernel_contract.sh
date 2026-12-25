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
INC="-I kernel/include -I solver/include"
INCLUDE_DIR="kernel/include/rsi/kernel"
PROBE="kernel/tests/solver_contract_probe.cc"
GOLDEN_HEADER="harness_api.h"
BIN="${TMPDIR:-/tmp}/rsi_kernel_contract_probe"

red=0
pass() { printf '  \033[32mGREEN\033[0m  %s\n' "$1"; }
fail() { printf '  \033[31mRED\033[0m    %s\n' "$1"; red=1; }

# 运行一个 Python 测试。退出码约定：0 通过、2 跳过、其他失败。
#
# 跳过必须显示成 SKIP 而不是 GREEN：一个静默跳过的检查和一个通过的检查
# 在日志里长得一样，那等于没有检查。跳过也不置 red，因为它不是契约被破坏，
# 但会在末尾单独提示。
skipped=0
run_python_test() {
  local label="$1"; shift
  local out rc
  out=$(python3 "$@" 2>&1); rc=$?
  case "$rc" in
    0) pass "$label：$(printf '%s' "$out" | grep -c '^  ok') 项断言全过" ;;
    2) printf '  \033[33mSKIP\033[0m    %s（数据集不可用，未执行）\n' "$label"
       skipped=1 ;;
    *) fail "$label：断言未全过（退出码 $rc）"
       printf '%s\n' "$out" | grep -E '^  FAIL|^Traceback|Error' | head -8 \
         | sed 's/^/        /' ;;
  esac
}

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
    # FAIL 行连同它后面缩进的详情行一起显示。
    # 只显示 FAIL 会把失败原因藏起来——第一次调试 GraphIr 时就是这样，
    # 看到「合法 IR 加载成功 FAIL」却看不到 LoadGraphIr 给的错误字符串，
    # 只能另外手动编译运行一次才定位到。
    printf '%s\n' "$out" | grep -A 3 '^  FAIL' | grep -v '^--$' \
      | sed 's/^/        /'
  fi
  rm -f "$bin"
}

echo "Kernel 契约 pin（$CXX $STD）"

# --- 1. 每个头文件自包含 ---------------------------------------------------
# 生成代码只 include 它需要的那一个头文件，因此每个头都必须能独立编译。
echo
echo "[1/27] 头文件自包含"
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
echo "[2/27] 契约探针编译链接"
if out=$($CXX $STD $WARN -Wpedantic $INC -o "$BIN" "$PROBE" 2>&1); then
  pass "编译链接"
else
  fail "编译链接"
  printf '%s\n' "$out" | head -20 | sed 's/^/        /'
fi

# --- 3. 探针运行期断言 ---------------------------------------------------
# main 的退出码即断言：缺能力时走 Error 而非静默 0，且 Error 不携带数值。
echo
echo "[3/27] 探针运行期断言"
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
echo "[4/27] include 边界（R3 capability 隔离）"
count=$($CXX $STD $INC -H -fsyntax-only "$PROBE" 2>&1 | grep -c "$GOLDEN_HEADER")
if [ "$count" -eq 0 ]; then
  pass "探针 include 树中 $GOLDEN_HEADER 出现 0 次"
else
  fail "探针 include 树中 $GOLDEN_HEADER 出现 $count 次"
fi

# --- 5. solver/ 不得 include golden 侧头文件 ----------------------------
# 第 4 项查的是当前探针；这一项查的是规则本身，覆盖将来 LLM 生成的 Solver。
#
# 必须是**传递性**检查，不能只 grep 字面 include。曾经 solver/tests 里
# 一个字面 grep 干净的文件，经 kernel_runtime.h → ledger.h 传递引入了
# harness_api.h，字面检查完全看不出来。根因已修（Budget 移到 types.h，
# ledger.h 不再依赖 harness_api.h），但检查本身要能抓住这类问题，
# 否则下次换一个传递路径又会漏。
echo
echo "[5/27] solver/ include 规则（传递性）"
if [ -d solver ]; then
  leak=0
  for f in $(find solver -name '*.cc' -o -name '*.h' | sort); do
    tree=$($CXX $STD $INC -H -fsyntax-only -x c++ "$f" 2>&1)
    rc=$?
    n=$(printf '%s' "$tree" | grep -c "$GOLDEN_HEADER")
    if [ "$n" -ne 0 ]; then
      fail "$f 的 include 树里 $GOLDEN_HEADER 出现 $n 次"
      leak=1
    elif [ "$rc" -ne 0 ]; then
      # 编译失败时必须报错，不能当成「没有泄漏」。
      #
      # 第一版这里只看 grep 计数：一个编译失败的文件没有 -H 输出，
      # 计数为 0，于是报 GREEN。负向测试正是这样漏掉的——
      # 探针引用了已被移走的类型而编译失败，检查却报「0 次泄漏」。
      # 「受检对象编译失败时检查仍然通过」等于没有检查。
      fail "$f 编译失败，无法判定 include 边界"
      printf '%s\n' "$tree" | grep -E 'error:' | head -3 | sed 's/^/        /'
      leak=1
    fi
  done
  if [ "$leak" -eq 0 ]; then
    pass "solver/ 全部源文件编译通过且 include 树中 $GOLDEN_HEADER 出现 0 次"
  fi
else
  pass "solver/ 尚不存在，跳过（规则在生成代码落地时生效）"
fi

# --- 6. 边界守卫的行为测试 ------------------------------------------------
# ValidateInstance 是 Instance 声明进入系统的那道边界。
# 每条检查配一个「只破坏这一个字段」的用例；缺了这一步，
# 一个恒返回 false 的实现也能通过除基线外的所有断言。
echo
echo "[6/27] ValidateInstance 行为测试"
run_unit_test "ValidateInstance" \
  kernel/src/validate_instance.cc kernel/tests/validate_instance_test.cc

# --- 7. 图存储的行为测试 --------------------------------------------------
# 覆盖两条论文要求的语义：属性缺失必须与「值为 0」区分（附录 B），
# 以及边按 (src,dst) 排序（HasEdge 二分与 MatrixGraph SetGraph 的共同前提）。
echo
echo "[7/27] Graph / SymbolTable 行为测试"
run_unit_test "Graph" kernel/src/graph.cc kernel/tests/graph_test.cc

# --- 8. 答案文本覆盖率的行为测试 ------------------------------------------
# 堵住 K2 的一个具体洞：前四条检查只约束已注册的 claim，
# 所以注册零条 claim 就能让它们空转通过，而 text 里可以写任何东西。
echo
echo "[8/27] ClaimTextCoverage 行为测试"
run_unit_test "ClaimTextCoverage" \
  kernel/src/answer_coverage.cc kernel/tests/answer_coverage_test.cc

# --- 9. CPU 匹配后端的行为测试 --------------------------------------------
# 重点覆盖「算错也不报错」的语义：属性缺失的三值处理、不可求值必须报
# kUnevaluable 而非当成 false、否定边原子不得用于候选生成、预算截断的标记。
echo
echo "[9/27] CpuMatchQuery 行为测试"
run_unit_test "CpuMatchQuery" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/match_query_cpu.cc \
  kernel/tests/match_query_test.cc

# --- 10. 证书存储与裁决状态机的行为测试 -----------------------------------
# 覆盖那些「错了也不报错」的不变量：未登记的 application_id、叶前提不属 E_O、
# 派生前提未 certified、Invalidate 的传递性与幂等性、sibling 保留。
echo
echo "[10/27] CertificateStore 行为测试"
run_unit_test "CertificateStore" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/certificate.cc \
  kernel/tests/certificate_test.cc

# --- 11. 账本的行为测试 ---------------------------------------------------
# 三条「错了也不报错」的性质：ε 下界（终止性前提）、钳制（remaining 不得为负，
# 否则调度策略会把负余额当成还有很多预算）、搜索与预留预算分离。
echo
echo "[11/27] Ledger 行为测试"
run_unit_test "Ledger" kernel/src/ledger.cc kernel/tests/ledger_test.cc

# --- 12. KernelRuntime 端到端测试 -----------------------------------------
# 第一个把 Graph / 枚举 / CertificateStore / Ledger / K2 串起来跑的测试。
# 重点是 K2 的六条检查，每条都能被一个看起来正常的 Solution 单独绕过。
echo
echo "[12/27] KernelRuntime 端到端"
run_unit_test "KernelRuntime" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/answer_coverage.cc \
  kernel/src/certificate.cc kernel/src/ledger.cc kernel/src/match_query_cpu.cc \
  kernel/src/kernel_runtime.cc kernel/tests/kernel_runtime_test.cc

# --- 13. 图 IR 读取器的行为测试 -------------------------------------------
# 重点是格式不符时必须明确失败。二进制 IR 的危险在于宽度或端序错位不报错，
# 只会让顶点标签与边端点全部错位，而图照样能建、匹配照样能跑，结果全是错的。
echo
echo "[13/27] GraphIr 读取器行为测试"
run_unit_test "GraphIr" \
  kernel/src/graph.cc kernel/src/graph_ir.cc kernel/tests/graph_ir_test.cc

# --- 14. case IR 读取器的行为测试 -----------------------------------------
# TSV 特有的失败形态：一个未转义的制表符会让某行列数错位，而错位可能到很后面
# 才表现出来。因此每条错误都必须带行号，并提示「多半是未转义的制表符」。
echo
echo "[14/27] CaseIr 读取器行为测试"
run_unit_test "CaseIr" kernel/src/case_ir.cc kernel/tests/case_ir_test.cc

# --- 15. K1 的行为测试 ----------------------------------------------------
# 重点是「结构分量从认证链派生，与 answer.text 无关」这条设计决定的可执行形式，
# 以及 CompareFitness 的严格字典序（低位不能在高位接近时翻盘）。
echo
echo "[15/27] K1 行为测试"
run_unit_test "K1" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/certificate.cc \
  kernel/src/k1.cc kernel/tests/k1_test.cc

# --- 16. 答案文本指标与 GraphRAG 原件的跨语言核对 -------------------------
# eval/answer_metrics.py 是原件的复制品，复制品必然漂移，
# 而漂移的后果是既有基线（555 案 mean 0.1942）不可比。
# 找不到原件时以退出码 2 结束，显示 SKIP 而不是 GREEN。
echo
echo "[16/27] 答案文本指标跨语言核对"
run_python_test "answer_metrics" tools/verify_answer_metrics.py

# --- 17. loader 纯函数与数据集事实 ----------------------------------------
# 其中「槽数分布 == {3: 290, 4: 265}」是变长实体槽那条教训的可执行固化：
# 曾按固定三槽建模，导致 265 个 3-hop 案的 node_2/node_3 全部丢失。
echo
echo "[17/27] loader 纯函数与数据集事实"
run_python_test "loader" data/loaders/test_loaders.py

# --- 18. Solver v0 端到端 -------------------------------------------------
# 第一个从 Solver 侧穿过窄腰的测试：此前都是直接调 SolverApi，
# 这里经由 SolverBase::Run，因此它验证的是「一个真实 Solver 能否只靠
# SolverApi 完成一轮推理」。v0 是手写夹具，不是演化第 0 代。
echo
echo "[18/27] Solver v0 端到端"
run_unit_test "SolverV0" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/answer_coverage.cc \
  kernel/src/certificate.cc kernel/src/ledger.cc kernel/src/match_query_cpu.cc \
  kernel/src/kernel_runtime.cc solver/src/policy_solver.cc \
  solver/src/variants.cc solver/tests/v0_test.cc

# --- 19. guidance 缓存与 FileGuidanceChannel ------------------------------
# 重点是加载期就拒绝永远无法 ground 的模板：这类模板若被放行，每轮都会被
# 提出、每轮都失败，日志里只看到「假设质量差」，而真因是引用了图里不存在的
# 符号或不受支持的谓词。
echo
# --- 19. Solver 变体族（G1 的量具）---------------------------------------
# 重点是「策略旋钮看起来生效了、其实没生效」这一类：
# beam_cap 若只在 grounding 层截断，Ground 已把全部匹配枚举完、钱照付，
# 实测四个变体的 spent_graph_op 逐字相同，beam 轴就动不了主导成本；
# 而预算不咬住时 entity_coverage 对链数单调不减，G1 会「保证通过」，
# V_b 大只是因为多吐链就多覆盖。所以这里连账本消耗一起断言。
echo
echo "[19/27] Solver 变体族行为测试"
run_unit_test "SolverVariants" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/answer_coverage.cc \
  kernel/src/certificate.cc kernel/src/ledger.cc kernel/src/match_query_cpu.cc \
  kernel/src/kernel_runtime.cc solver/src/policy_solver.cc \
  solver/src/variants.cc solver/tests/variants_test.cc

echo "[20/27] GuidanceCache 行为测试"
run_unit_test "GuidanceCache" \
  kernel/src/graph.cc kernel/src/guidance_cache.cc \
  kernel/tests/guidance_cache_test.cc

# --- 20. harness 的行为测试 ------------------------------------------------
# 重点是那些「错了也不报错」的路径：Solver 返回的 Solution 与提交给 Finalize
# 的不是同一份、Solver 从不调 Finalize、ComposeFitness 对不可评分的案返回
# nullopt 而不是 0 分、loader 的 root 与构造时不一致。
# 这四种情况在结果文件里都只表现为一个偏低的分数。
echo
echo "[21/27] Harness 行为测试"
run_unit_test "Harness" \
  kernel/src/graph.cc kernel/src/predicate.cc kernel/src/answer_coverage.cc \
  kernel/src/certificate.cc kernel/src/ledger.cc kernel/src/match_query_cpu.cc \
  kernel/src/kernel_runtime.cc kernel/src/k1.cc kernel/src/harness.cc \
  kernel/src/validate_instance.cc kernel/src/graph_ir.cc kernel/src/case_ir.cc \
  kernel/tests/harness_test.cc

# --- 21. 端到端 driver 能编译链接 -----------------------------------------
# tools/run_cases.cc 是全项目唯一同时 include golden 侧与 Solver 侧的地方，
# 也是最容易腐坏的：它不在任何单测的链接列表里，改一处 Kernel 签名
# 不会让别的检查变红，只会在真正要跑数据时才发现编不过。
# 这里只编译链接、不运行——运行需要真实 IR，属另一件事。
# --- 22. 选择循环的纯函数与跨语言一致性 -----------------------------------
# 三类「错了也不报错」的地方：接受规则（平局不算改进，否则等价个体会被
# 当成进步、archive 看着在动实际原地踏步）、G3 的空洞通过防护（被闸门挡掉
# 不算 G3 通过）、以及 Python compare_key 与 C++ CompareFitness 的漂移
# （选择在 Python 侧、fitness 定义在 C++ 侧，漂移不会有任何一处报错）。
# 跨语言核对的做法与 tools/verify_answer_metrics.py 对 GraphRAG 原件同构。
echo
echo "[22/27] 选择循环纯函数与跨语言核对"
run_python_test "select_loop" tools/test_run_select.py

# --- 23. LLM_author 的三道闸门 --------------------------------------------
# 重点是**负向**：闸门必须真的能拒绝坏候选。一个只会放行的闸门比没有更糟——
# 它让「R3 边界被突破」看起来像「检查通过」。
# 覆盖：Gate A 抓直接与**传递** include harness_api.h（后者字面 grep 查不出，
# 本项目真发生过）、precheck 用词边界抓近似名、Gate 0 抓编译错误与
# 调用不存在的 API、构建命令里不得含任何 Kernel 源文件（否则插件会有
# 自己的 CertificateStore，Solver 对话的裁判与 harness 算分的裁判就不是同一个）。
echo
echo "[23/27] LLM_author 闸门行为测试"
run_python_test "llm_author" improver/test_llm_author.py

# --- 24. Improver 支架：诊断器与代际比较器 --------------------------------
# 两处「错了也不报错」的判断：
#   no-op 检测的字段范围——墙钟必然抖动、claim_text 排版可差数倍而推理内容相同，
#     把它们算进实质字段会让 no-op 永远检测不到（2026-12-23 第 1 代 LLM 臂
#     正是这种情况：38 个实质字段逐位相同，只有墙钟与文本长度不同）
#   判定优先级——no-op 必须压过 aggregate_not_better，两者的处置完全不同：
#     前者要回头修诊断器，后者只是这个方向不行
echo
echo "[24/27] Improver 支架行为测试"
run_python_test "improver_support" improver/test_improver.py

echo
echo "[25/27] 端到端 driver 编译链接"
driver_bin="${TMPDIR:-/tmp}/rsi_run_cases_probe"
if driver_out=$($CXX $STD $WARN -O2 -rdynamic $INC -o "$driver_bin" \
    kernel/src/graph.cc kernel/src/predicate.cc kernel/src/case_ir.cc \
    kernel/src/graph_ir.cc kernel/src/guidance_cache.cc \
    kernel/src/answer_coverage.cc kernel/src/certificate.cc kernel/src/ledger.cc \
    kernel/src/match_query_cpu.cc kernel/src/kernel_runtime.cc kernel/src/k1.cc \
    kernel/src/harness.cc kernel/src/validate_instance.cc \
    kernel/src/dlopen_solver.cc \
    solver/src/policy_solver.cc solver/src/variants.cc \
    tools/run_cases.cc -ldl 2>&1); then
  pass "run_cases 编译链接通过"
else
  fail "run_cases：编译失败"
  printf '%s\n' "$driver_out" | head -12 | sed 's/^/        /'
fi
# driver_bin 留到第 27 项复用（合成基准要跑端到端），末尾统一删。

# --- 26. 插件 ABI 守卫 ------------------------------------------------------
# 重点是**负向**：vtable 错位时必须被大声拒绝，而不是静默段错误。
#
# 2026-12-24 真发生过：给 SolverApi 加了 Ground(motif, max_expansions) 重载、
# 插在 Ground(motif) 与 Check 之间，其后所有虚函数槽位后移一位；驱动没重建，
# 于是新插件配旧驱动（或反之）调到错误的函数 → SIGSEGV、零诊断，一度被误诊成
# 「certificate.cc 的 -O2 strict-aliasing UB」，白花了很久逐行找不存在的别名违规。
# 守卫把这类失败变成一条指名道姓的错误信息。
#
# 核对必须在任何虚函数调用之前：vtable 错位时连 identity() 都不能调，
# 所以只能用 dlsym 取一个纯 C 符号（Identity::kernel_abi_version 字段替代不了）。
echo
echo "[26/27] 插件 ABI 守卫"
abi_dir="$(mktemp -d "${TMPDIR:-/tmp}/rsi_abi_XXXXXX")"
cat > "$abi_dir/solver_body.inc" <<'ABIINC'
#include <memory>
#include <string>
#include <vector>
#include "rsi/kernel/solver_api.h"
namespace {
class MinimalSolver final : public rsi::kernel::SolverBase {
 public:
  Identity identity() const noexcept override {
    return Identity{"abi-probe", "abi-probe", "probe"};
  }
  std::vector<std::unique_ptr<rsi::kernel::Metric>> MakeMetrics() override {
    return {};
  }
  rsi::kernel::Solution Run(rsi::kernel::SolverApi&,
                            const rsi::kernel::Observation&) override {
    return {};
  }
};
}  // namespace
extern "C" rsi::kernel::SolverBase* rsi_solver_create() { return new MinimalSolver(); }
extern "C" void rsi_solver_destroy(rsi::kernel::SolverBase* p) { delete p; }
extern "C" const char* rsi_solver_version() { return "abi-probe"; }
ABIINC
cp "$abi_dir/solver_body.inc" "$abi_dir/p1_no_abi.cc"
cp "$abi_dir/solver_body.inc" "$abi_dir/p2_bad_abi.cc"
echo 'extern "C" unsigned rsi_solver_abi() { return 999; }' >> "$abi_dir/p2_bad_abi.cc"
cp "$abi_dir/solver_body.inc" "$abi_dir/p3_good_abi.cc"
echo 'extern "C" unsigned rsi_solver_abi() { return rsi::kernel::kSolverApiAbiVersion; }' \
  >> "$abi_dir/p3_good_abi.cc"

abi_ok=1
for p in p1_no_abi p2_bad_abi p3_good_abi; do
  if ! $CXX $STD -O2 -fPIC -shared $INC -o "$abi_dir/$p.so" "$abi_dir/$p.cc" 2>"$abi_dir/$p.err"; then
    fail "ABI 守卫：插件 $p 编译失败"; head -5 "$abi_dir/$p.err" | sed 's/^/        /'; abi_ok=0
  fi
done
if ! $CXX $STD -O2 $INC -o "$abi_dir/probe" \
     kernel/src/dlopen_solver.cc kernel/tests/dlopen_abi_probe.cc -ldl 2>"$abi_dir/probe.err"; then
  fail "ABI 守卫：探针程序编译失败"; head -8 "$abi_dir/probe.err" | sed 's/^/        /'; abi_ok=0
fi

if [ "$abi_ok" -eq 1 ]; then
  # 退出码必须是 0：拒绝要表现为一条**错误信息**，而不是崩溃。
  # 这一条正是当初的事故形态（SIGSEGV、无信息），所以单独断言。
  out1=$("$abi_dir/probe" "$abi_dir/p1_no_abi.so" 2>&1); rc1=$?
  out2=$("$abi_dir/probe" "$abi_dir/p2_bad_abi.so" 2>&1); rc2=$?
  out3=$("$abi_dir/probe" "$abi_dir/p3_good_abi.so" 2>&1); rc3=$?
  if [ "$rc1" -eq 0 ] && printf '%s' "$out1" | grep -q "REJECTED" \
     && printf '%s' "$out1" | grep -q "rsi_solver_abi"; then
    pass "缺 ABI 符号的插件被拒绝并指名该符号（不是段错误）"
  else
    fail "缺 ABI 符号的插件未被正确拒绝（rc=$rc1）：$out1"
  fi
  if [ "$rc2" -eq 0 ] && printf '%s' "$out2" | grep -q "REJECTED" \
     && printf '%s' "$out2" | grep -q "不匹配"; then
    pass "ABI 版本不匹配的插件被拒绝并报出两侧版本号"
  else
    fail "ABI 版本不匹配的插件未被正确拒绝（rc=$rc2）：$out2"
  fi
  if [ "$rc3" -eq 0 ] && printf '%s' "$out3" | grep -q "^OK"; then
    pass "ABI 版本一致的插件正常加载（守卫没有把合法插件也挡掉）"
  else
    fail "ABI 一致的插件被误拒（rc=$rc3）：$out3"
  fi
fi
rm -rf "$abi_dir"

# --- 27. 合成基准端到端可解性 ---------------------------------------------
# 一个「所有 Solver 都得 0 分」的基准会**静默失效**：图能加载、案例能读、
# K2 全过、ValidateInstance 也过，只有分数恒为 0，而没有任何一处报错。
# 2026-12-24 真发生过——guidance 的 TEMPLATE 行把 root_var 填成 0 而不是
# head 的 src 下标，于是根绑到错误变量、Ground 枚举不到任何与观测一致的
# grounding，109 案全部 chains=0、f1=0，看起来像「基准无解」。
# 这条检查用现役 gen5 端到端跑一遍合成基准，断言分数与链数都非零。
echo
echo "[27/27] 合成基准端到端可解性"
if [ ! -x "$driver_bin" ]; then
  printf '  \033[33mSKIP\033[0m    第 25 项未能构建驱动，端到端可解性无从核对\n'
  skipped=1
elif [ ! -f data/synthetic/config.json ]; then
  printf '  \033[33mSKIP\033[0m    缺 data/synthetic/config.json（Instance 声明，应入库）\n'
  skipped=1
elif [ ! -f eval/lineage/gen5/solver.cc ]; then
  printf '  \033[33mSKIP\033[0m    缺 eval/lineage/gen5/solver.cc，无可用的现役 Solver\n'
  skipped=1
else
  # 派生产物不入库（.gitignore），所以缺失时**当场构建**而不是 SKIP：
  # 生成器与 config.json 都在仓库里、同 seed 逐字节可复现、只需几秒。
  # 若这里选择 SKIP，新克隆上这条检查就永远不执行——而「基准可解」正是它要守的
  # 不变量，一个静默跳过的守卫等于没有守卫。
  if [ ! -f data/synthetic/graph/format.txt ] || \
     [ ! -f data/synthetic/cases.tsv ]; then
    printf '  ..      合成基准未生成，现场构建（确定性，同 seed 逐字节相同）\n'
    if ! python3 tools/build_synthetic_gmark.py --config-dir data/synthetic \
         --out data/synthetic >/dev/null 2>&1; then
      fail "合成基准：tools/build_synthetic_gmark.py 构建失败"
    fi
  fi
  syn_so="${TMPDIR:-/tmp}/rsi_syn_gen5.so"
  if ! bash scripts/build_lineage_solver.sh gen5 "$syn_so" >/dev/null 2>&1; then
    fail "合成基准：gen5 插件构建失败"
  else
    syn_tsv="${TMPDIR:-/tmp}/rsi_syn_eval.tsv"
    if ! "$driver_bin" --graph-ir data/synthetic/graph \
        --cases data/synthetic/cases.tsv \
        --guidance data/synthetic/guidance.tsv \
        --solver-so "$syn_so" --use-quality \
        --limit-graph-op 1500 --limit-predicate-eval 1500 \
        --limit-certificate 1500 --truncate-answer 64 \
        --out "$syn_tsv" >/dev/null 2>&1; then
      fail "合成基准：驱动运行失败（--use-quality 需要 controls_visible 非空，"
      echo "        ValidateInstance 会拒绝空对照，所以这也顺带核对了 A⁻ 已落盘）"
    else
      syn_report=$(python3 - "$syn_tsv" <<'PYEOF'
import csv, statistics as st, sys
rows = list(csv.DictReader(
    (l for l in open(sys.argv[1], encoding="utf-8") if not l.startswith("#")),
    delimiter="\t"))
ok = [r for r in rows if r.get("status") == "ok"]
if not ok:
    print("FAIL\t没有可评分案")
    sys.exit(0)
f1 = st.mean([float(r.get("path_f1") or 0) for r in ok])
zero = sum(1 for r in ok if int(float(r.get("chains") or 0)) == 0)
k2 = sum(1 for r in ok if r.get("k2_ok") == "1")
print(f"OK\t{len(ok)}\t{f1:.4f}\t{zero}\t{k2}")
PYEOF
      )
      syn_status=$(printf '%s' "$syn_report" | cut -f1)
      if [ "$syn_status" != "OK" ]; then
        fail "合成基准：$(printf '%s' "$syn_report" | cut -f2-)"
      else
        syn_n=$(printf '%s' "$syn_report" | cut -f2)
        syn_f1=$(printf '%s' "$syn_report" | cut -f3)
        syn_zero=$(printf '%s' "$syn_report" | cut -f4)
        syn_k2=$(printf '%s' "$syn_report" | cut -f5)
        # f1 > 0：基准可解。用 python 比大小，避免 shell 的浮点比较。
        if python3 -c "import sys; sys.exit(0 if float('$syn_f1') > 0 else 1)"; then
          pass "合成基准可解：$syn_n 案可评分、mean path_f1=$syn_f1 > 0"
        else
          fail "合成基准 mean path_f1=$syn_f1（= 0）：基准静默失效，"
          echo "        多半是 guidance 的 root_var / VAR 类型 / 标签链类型不自洽"
        fi
        if [ "$syn_zero" -eq 0 ]; then
          pass "合成基准上每个可评分案都产出了认证链（零链案 0）"
        else
          fail "合成基准有 $syn_zero 个可评分案零链（plant 的 GAR 复原不出来）"
        fi
        if [ "$syn_k2" -eq "$syn_n" ]; then
          pass "合成基准 K2 全过（$syn_k2/$syn_n）；--use-quality 未被 "
          echo "        ValidateInstance 拒绝，说明 CTRL_VIS 真的落盘且非空"
        else
          fail "合成基准 K2 未全过（$syn_k2/$syn_n）"
        fi
      fi
    fi
    rm -f "$syn_so" "$syn_tsv"
  fi
fi

echo
rm -f "$BIN"
rm -f "$driver_bin"
if [ "$skipped" -eq 1 ]; then
  echo "提示：有检查被 SKIP，未计入 GREEN"
fi
if [ "$red" -eq 0 ]; then
  echo "全部 GREEN"
  exit 0
fi
echo "存在 RED，契约被破坏"
exit 1
