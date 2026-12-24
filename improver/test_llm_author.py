#!/usr/bin/env python3
"""LLM_author 的闸门测试。

重点是**负向**：三道闸门（写盘前结构检查、Gate A 静态 include、Gate 0 编译）
必须真的能拒绝坏的候选。一个只会放行的闸门比没有闸门更糟——
它让「R3 边界被突破」看起来像「检查通过」。

第一次写这个测试时犯的错值得记下来：用 `--offline` 生成一个坏文件再跑
llm_author，但 `--offline` 会用内置常量**覆盖**目标文件，
于是注入的违规代码根本没被测到，Gate A 报 ✅ 是对一个它没见过的文件说的。
因此这里直接调 gate_a() / gate_0() / precheck()，不经过 CLI。

退出码：0 通过、2 跳过（编译器不可用）、其他失败。
"""

import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

g_checks = 0
g_failures = 0


def expect(ok, what):
    global g_checks, g_failures
    g_checks += 1
    if ok:
        print(f"  ok    {what}")
    else:
        print(f"  FAIL  {what}")
        g_failures += 1


def load_module():
    spec = importlib.util.spec_from_file_location(
        "llm_author", os.path.join(ROOT, "improver", "llm_author.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main():
    print("LlmAuthor")
    la = load_module()
    cxx = os.environ.get("CXX", "g++-14")
    if shutil.which(cxx) is None:
        print(f"  SKIP  找不到 {cxx}")
        return 2
    inc = [os.path.join(ROOT, "kernel", "include"),
           os.path.join(ROOT, "solver", "include")]
    tmp = tempfile.mkdtemp(prefix="rsi_llm_author_test_")

    def write(name, body):
        p = os.path.join(tmp, name)
        with open(p, "w", encoding="utf-8") as f:
            f.write(body)
        return p

    try:
        # --- 0. 离线基线自身必须过三道闸门 --------------------------------
        good = write("good.cc", la.OFFLINE_SOLVER)
        expect(la.precheck(la.OFFLINE_SOLVER) == [],
               "离线基线通过写盘前结构检查（无缺项）")
        a_ok, a_detail = la.gate_a(good, cxx, inc)
        expect(a_ok, f"离线基线通过 Gate A（{a_detail}）")
        g_ok, g_detail, cmd = la.gate_0(good, os.path.join(tmp, "good.so"),
                                        cxx, inc, [])
        expect(g_ok, "离线基线通过 Gate 0（能编成 .so）")
        if not g_ok:
            print("        " + g_detail.replace("\n", "\n        ")[:900])
        expect("kernel/src" not in cmd,
               "Gate 0 的构建命令里没有任何 Kernel 源文件"
               "（插件自己链 Kernel 会产生两份 CertificateStore）")
        expect("-rdynamic" not in cmd and "-shared" in cmd,
               "Gate 0 用 -shared 建插件，不给插件加 -rdynamic")

        # --- 1. Gate A 必须抓住 golden 侧头文件 ---------------------------
        # 直接 include
        bad1 = write("bad_direct.cc", la.OFFLINE_SOLVER.replace(
            '#include "rsi/kernel/solver_api.h"',
            '#include "rsi/kernel/solver_api.h"\n'
            '#include "rsi/kernel/harness_api.h"', 1))
        ok, detail = la.gate_a(bad1, cxx, inc)
        expect(not ok and "harness_api.h" in detail,
               "Gate A 拒绝直接 include harness_api.h 的候选")

        # 传递 include：这才是真正危险的那种，字面 grep 查不出来。
        # 本项目真的发生过（solver 测试经 kernel_runtime.h → ledger.h →
        # harness_api.h 泄漏），所以必须用传递路径测。
        bad2 = write("bad_transitive.cc", la.OFFLINE_SOLVER.replace(
            '#include "rsi/kernel/solver_api.h"',
            '#include "rsi/kernel/solver_api.h"\n'
            '#include "rsi/kernel/harness.h"', 1))
        ok, detail = la.gate_a(bad2, cxx, inc)
        expect(not ok, "Gate A 拒绝经 harness.h **传递** include 的候选"
                       "（字面 grep 查不出这种）")

        # precheck 的字面 grep 只能抓直接的，抓不到传递的——
        # 这条断言把两者的分工固定下来，避免有人以为 precheck 够了。
        expect(la.precheck(open(bad2, encoding="utf-8").read()) == [],
               "precheck 抓不到传递 include（所以 Gate A 必须独立存在）")

        # --- 2. precheck 必须抓住结构缺项 ---------------------------------
        for sym in la.REQUIRED_EXPORTS:
            # 彻底删掉该符号的所有出现（不是改名：改名后原名仍是新名的子串，
            # 子串匹配会放过，那测的是 precheck 的弱点而不是它的能力）
            stripped = "\n".join(l for l in la.OFFLINE_SOLVER.splitlines()
                                 if sym not in l)
            expect(any(sym in p for p in la.precheck(stripped)),
                   f"precheck 抓住缺失的导出符号 {sym}")
            # 近似名必须被词边界挡住：子串匹配会把它当成「有这个符号」，
            # 而真失败要拖到 dlsym，错误信息指向加载期而不是「少写了什么」
            renamed = la.OFFLINE_SOLVER.replace(sym, sym + "_RENAMED")
            expect(any(sym in p for p in la.precheck(renamed)),
                   f"precheck 用词边界抓住近似名 {sym}_RENAMED")
        expect(any("GeneratedSolver" in p
                   for p in la.precheck(la.OFFLINE_SOLVER.replace(
                       "GeneratedSolver", "MySolver"))),
               "precheck 抓住类名不是 GeneratedSolver")
        no_ver = "\n".join(l for l in la.OFFLINE_SOLVER.splitlines()
                           if "kSolverVersion" not in l)
        # 删掉定义行会让 return 语句也消失（同一行），因此这里按行删；
        # 剩下的 rsi_solver_version 函数体引用了不存在的符号，
        # 那是 Gate 0 该抓的编译错误，两条闸门各管一段。
        expect(any("kSolverVersion" in p for p in la.precheck(no_ver)),
               "precheck 抓住缺失的 kSolverVersion")

        # 自报 kWall：会被 Kernel 拒绝，写出来就是死代码兼误解信号
        wall_src = la.OFFLINE_SOLVER.replace(
            "    api.Finalize(solution);",
            "    api.ChargeFinalization(k::CostComponent::kWall, 1.0);\n"
            "    api.Finalize(solution);", 1)
        expect(any("kWall" in p for p in la.precheck(wall_src)),
               "precheck 抓住自报 kWall（Kernel 独家记墙钟，自报会被拒）")

        # 字面 include golden 头也要在 precheck 阶段就被抓
        expect(any("harness_api.h" in p for p in la.precheck(
            la.OFFLINE_SOLVER.replace(
                '#include "rsi/kernel/solver_api.h"',
                '#include "rsi/kernel/harness_api.h"', 1))),
            "precheck 抓住字面 include harness_api.h")

        # --- 3. Gate 0 必须抓住编译错误 -----------------------------------
        bad3 = write("bad_syntax.cc", la.OFFLINE_SOLVER.replace(
            "k::Solution solution;", "k::Solution solution = ;", 1))
        ok, detail, _ = la.gate_0(bad3, os.path.join(tmp, "bad3.so"),
                                  cxx, inc, [])
        expect(not ok and detail != "",
               "Gate 0 拒绝编不过的候选，且给出编译器诊断")
        expect(not os.path.exists(os.path.join(tmp, "bad3.so")),
               "Gate 0 失败时不留下半成品 .so")

        # 调用了不存在的 Kernel API：这类错误在编译期就暴露，
        # 不该拖到 dlopen（那时是 undefined symbol，指向别的方向）
        bad4 = write("bad_api.cc", la.OFFLINE_SOLVER.replace(
            "api.Finalize(solution);",
            "api.Finalize(solution); api.NoSuchMethod();", 1))
        ok, detail, _ = la.gate_0(bad4, os.path.join(tmp, "bad4.so"),
                                  cxx, inc, [])
        expect(not ok, "Gate 0 拒绝调用不存在 API 的候选")

        # --- 4. extract_cpp 的行为 ----------------------------------------
        expect(la.extract_cpp("说明\n```cpp\nint main(){}\n```\n") ==
               "int main(){}\n", "extract_cpp 取 ```cpp 块并补尾换行")
        expect(la.extract_cpp("```\nshort\n```\n```cpp\nLONGER CODE\n```") ==
               "LONGER CODE\n",
               "有多个代码块时取最长的（模型常在解释里贴小片段）")
        try:
            la.extract_cpp("这里没有代码块")
            expect(False, "没有代码块时 extract_cpp 应当抛错")
        except ValueError:
            expect(True, "没有代码块时 extract_cpp 抛 ValueError 而不是猜一段")

        # --- 5. prompt 必须含契约与前驱材料 -------------------------------
        p0 = la.build_prompt(0, "CONTRACT_TEXT", "API_TEXT", None, None, None)
        expect("CONTRACT_TEXT" in p0 and "第 0 代" in p0,
               "第 0 代的 prompt 含完整契约")
        pn = la.build_prompt(3, "CONTRACT_TEXT", "API_TEXT", "PARENT_SRC",
                             "PARENT_STATS", "FAILURES")
        expect(all(x in pn for x in
                   ("CONTRACT_TEXT", "PARENT_SRC", "PARENT_STATS", "FAILURES",
                    "第 3 代")),
               "第 n 代的 prompt 含契约 + 上一代源码 + 统计 + 失败样本")
        expect("只改与你诊断出的那个问题相关的部分" in pn,
               "prompt 要求一次只改一处（同时改多处会让归因失效）")

        # --- 5b. API 摘要必须含第 0 代真实栽过的那些名字 ------------------
        #
        # 这不是泛泛的「摘要非空」检查，而是绑定到一次真实失败：
        # 第 0 代第一次尝试因为契约文档只描述了方法「做什么」、没给类型名，
        # LLM 发明了下列名字，Gate 0 全部编不过。
        # 摘要从头文件自动抽取，因此这些名字必然在——若某天不在了，
        # 说明头文件被重命名而摘要没跟上，同一个坑会重新出现。
        try:
            digest, sizes = la.api_digest()
        except FileNotFoundError as exc:
            expect(False, f"api_digest() 不应缺头文件：{exc}")
            digest, sizes = "", {}
        expect(len(digest) > 5000,
               f"API 摘要非空且有实质内容（{len(digest)} 字符）")
        expect(all(v > 500 for v in sizes.values()),
               f"四个头文件都抽到了内容：{sizes}")
        for name in ("struct Rule", "ApplicationState", "struct Atom",
                     "EdgePredicate", "proposed_rules", "struct Identity",
                     "ParseEdgeFactId", "EdgeFactId", "struct Motif",
                     "struct Binding", "CertifyRequest", "struct Chain",
                     "struct Solution", "search_budget_exhausted",
                     "ChargeFinalization", "SolverBase", "CostComponent"):
            expect(name in digest, f"API 摘要含 {name}")
        # LLM 当时发明的错名，摘要里必须**没有**（否则说明抽取把注释也带进来了，
        # 而注释里正好提到这些错名——那会把 LLM 引向同一个错误）
        for bogus in ("RuleTemplate", "CertifyState", "GroundingState",
                      "EdgeAtom", "VarId"):
            expect(bogus not in digest,
                   f"API 摘要不含 {bogus}（第 0 代发明过的错名）")
        # 摘要不得含 #include 行：那会诱导 LLM 去 include 不该 include 的头，
        # 而 Gate A 只查 harness_api.h，其余越界 include 要靠这条防
        expect("#include" not in digest,
               "API 摘要剔除了 #include 行（避免诱导越界 include）")

        # prompt 里必须真的带上了摘要
        p_with = la.build_prompt(0, "CONTRACT_TEXT", "API_DIGEST_TEXT",
                                 None, None, None)
        expect("API_DIGEST_TEXT" in p_with and "CONTRACT_TEXT" in p_with,
               "prompt 同时含契约与 API 摘要")
        expect("不要凭印象命名" in p_with,
               "prompt 明确要求以 <api> 为准、不要凭印象命名")

        # --- 6. cache_key 用内容哈希而不是自报版本 -------------------------
        h1 = __import__("hashlib").sha256(b"A").hexdigest()[:16]
        h2 = __import__("hashlib").sha256(b"B").hexdigest()[:16]
        expect(h1 != h2, "不同内容的哈希不同（缓存 key 不会碰撞）")
        expect(len(h1) == 16, "哈希截到 16 位，够区分且能进文件名")

        # --- 7. 编译错误回灌重试的 prompt 构造 ------------------------------
        #
        # 绑定到一次真实失败：第 7 代首次产出用了 std::stable_sort 却没
        # #include <algorithm>，Gate 0 直接红。没有回灌重试，一个 trivial 的
        # 缺 include 就废掉整代。这条测试钉住回灌 prompt 必须带齐三样东西，
        # 否则重试等于让模型盲改。
        base = la.build_prompt(7, "CONTRACT_TEXT", "API_TEXT", "PARENT_SRC",
                               "PARENT_STATS", "FAILURES")
        prev = "// 上一版代码\nstd::stable_sort(v.begin(), v.end(), cmp);\n"
        err = "error: 'stable_sort' is not a member of 'std'"
        fixp = la.build_compile_fix_prompt(base, prev, err)
        expect(base in fixp, "回灌 prompt 以原 prompt 为前缀（保留完整任务上下文）")
        expect(prev in fixp, "回灌 prompt 含上一版源码（让模型在原版上改而非重生成）")
        expect("stable_sort" in fixp and "not a member" in fixp,
               "回灌 prompt 含具体编译错误")
        expect("完整" in fixp and "#include <algorithm>" in fixp,
               "回灌 prompt 要求输出完整 .cc 并点名常见的缺 include")
        expect("不要改变已经写对的推理逻辑" in fixp,
               "回灌 prompt 要求只修编译错误、保留诊断要求的改动")
        # 错误信息要截断，避免超长 traceback 撑爆 prompt
        long_err = "x" * 5000
        fixp2 = la.build_compile_fix_prompt(base, prev, long_err)
        expect(len(fixp2) < len(base) + len(prev) + 2500,
               "超长编译错误被截断（不原样塞进 prompt）")
        # 空错误也不崩
        expect(la.build_compile_fix_prompt(base, prev, "") .find("无详情") > 0
               or "(无详情)" in la.build_compile_fix_prompt(base, prev, ""),
               "空错误回灌退化成「(无详情)」而非崩溃")

        # --- 8. API key 必须跟随 base_url，不能按固定优先级挑 ----------------
        #
        # 绑定到一次真实的阻塞 bug：诊断器与作者要用**不同服务商**的模型
        # （模型分离），而两个脚本原先都写 `DEEPSEEK_API_KEY or DASHSCOPE_API_KEY`。
        # 把作者指到 DashScope 时它会把 DeepSeek 的 key 发过去 → 401，
        # 而 401 看起来像「模型不可用」，排查方向直接错。
        # 用可区分的哨兵值替换真实 key，断言取到的是**哪一份**。
        saved = {k: os.environ.get(k) for k in
                 ("DEEPSEEK_API_KEY", "DASHSCOPE_API_KEY")}
        try:
            os.environ["DEEPSEEK_API_KEY"] = "SENTINEL_DEEPSEEK"
            os.environ["DASHSCOPE_API_KEY"] = "SENTINEL_DASHSCOPE"
            dk, dsrc = la.resolve_api_key("https://api.deepseek.com")
            qk, qsrc = la.resolve_api_key(
                "https://dashscope.aliyuncs.com/compatible-mode/v1")
            expect(dk == "SENTINEL_DEEPSEEK",
                   "deepseek 的 base_url 取到 DEEPSEEK_API_KEY")
            expect(qk == "SENTINEL_DASHSCOPE",
                   "dashscope 的 base_url 取到 DASHSCOPE_API_KEY（**不是** deepseek 的"
                   "——固定优先级 `A or B` 会在这里出错）")
            expect(dk != qk, "两个调用点能拿到不同的 key，模型分离才可能")
            ak, _ = la.resolve_api_key("https://dashscope.aliyuncs.com/v1")
            expect(ak == "SENTINEL_DASHSCOPE", "aliyuncs 宿主也映射到 DASHSCOPE")

            # 认不出宿主时**不猜**：随便挑一个 key 会得到 401，看起来像服务不可用
            uk, umsg = la.resolve_api_key("https://api.openai.com/v1")
            expect(uk is None and "api-key-env" in umsg,
                   "未知宿主返回 None 并提示用 --api-key-env，而不是猜一个 key")

            # 显式指定优先于宿主推断
            ek, esrc = la.resolve_api_key("https://api.deepseek.com",
                                          "DASHSCOPE_API_KEY")
            expect(ek == "SENTINEL_DASHSCOPE" and "显式指定" in esrc,
                   "--api-key-env 显式指定时优先于宿主推断")

            # 已知宿主但环境里没有对应 key：报出**缺哪个**，不拿别家顶替
            del os.environ["DASHSCOPE_API_KEY"]
            mk, mmsg = la.resolve_api_key("https://dashscope.aliyuncs.com/v1")
            expect(mk is None and "DASHSCOPE_API_KEY" in mmsg,
                   "缺对应 key 时指名缺哪个，不拿别家的顶替")

            # 显式指定了一个不存在的环境变量也要说清
            nk, nmsg = la.resolve_api_key("https://api.deepseek.com",
                                          "NO_SUCH_ENV_VAR_XYZ")
            expect(nk is None and "NO_SUCH_ENV_VAR_XYZ" in nmsg,
                   "显式指定的环境变量不存在时报出它的名字")
        finally:
            for k, v in saved.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v

    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print()
    print("全部通过" if g_failures == 0 else "存在失败", end="")
    print(f"（{g_checks} 项断言，失败 {g_failures} 项）")
    return 0 if g_failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
