#!/usr/bin/env python3
"""选择循环（tools/run_select.py）的纯函数测试。

重点是三类「错了也不报错」的地方：

1. **接受规则**。平局不算改进——否则一个与现役逐案完全相同的候选会被判为
   「改进」，而它什么都没做。选择循环若接受它，archive 里就会出现
   一堆等价个体，谱系看着在动、实际原地踏步。

2. **G3 的空洞通过防护**。负对照被**闸门**挡掉时不算 G3 通过。
   Gate C 当前未实现，若让它淘汰一切，负对照当然也被淘汰，
   但那条路径没有检验选择规则的任何东西——与 Expect(x || true) 同类。

3. **跨语言一致性**。选择在 Python 侧做（LLM 调用在那边），
   fitness 的定义在 C++ 侧（CompareFitness）。两份比较逻辑必然漂移，
   而漂移的后果是「Python 认为候选更好、Kernel 认为更差」，
   archive 里的谱系与 Kernel 的 fitness 定义脱节，且没有任何一处会报错。
   因此这里拿 C++ 的实际输出逐对核对，做法与 tools/verify_answer_metrics.py
   对 GraphRAG 原件的核对同构。

退出码：0 通过、2 跳过（编译不可用）、其他失败。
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
        "run_select", os.path.join(ROOT, "tools", "run_select.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# --- C++ 侧的 CompareFitness 探针 -----------------------------------------
PROBE = r'''
#include <cstdio>
#include "rsi/kernel/harness_api.h"
int main() {
  double a[3], b[3];
  while (std::scanf("%lf %lf %lf %lf %lf %lf", &a[0], &a[1], &a[2],
                    &b[0], &b[1], &b[2]) == 6) {
    // 具名赋值而不是 FitnessKey{a,b,c}：字段声明顺序在 2026-12-23 改过
    // （path_f1 提到第一位），位置初始化会静默换义。
    rsi::kernel::FitnessKey x;
    x.path_f1 = a[0]; x.entity_coverage = a[1]; x.cost = a[2];
    rsi::kernel::FitnessKey y;
    y.path_f1 = b[0]; y.entity_coverage = b[1]; y.cost = b[2];
    const int c = rsi::kernel::CompareFitness(x, y);
    std::printf("%d\n", (c < 0) ? -1 : (c > 0 ? 1 : 0));
  }
  return 0;
}
'''

# 覆盖三个键各自的优先级、以及「高位相等时低位才起作用」。
# 包含浮点相等与不等的边界，因为 CompareFitness 用精确相等而非 epsilon
# （epsilon 会破坏传递性，见 k1.h）。
# 六元组顺序 = (f1_a, cov_a, cost_a, f1_b, cov_b, cost_b)，
# 与 CaseScore 及 C++ FitnessKey 的字段序一致。
PAIRS = [
    (1.0, 0.0, 999.0, 0.0, 1.0, 0.0),      # f1 高位压倒一切，无视 cov 与 cost
    (0.0, 1.0, 0.0, 1.0, 0.0, 999.0),      # 反向
    (0.5, 0.8, 100.0, 0.5, 0.2, 1.0),      # f1 相等 → 比 coverage
    (0.5, 0.2, 1.0, 0.5, 0.8, 100.0),
    (0.5, 0.5, 10.0, 0.5, 0.5, 20.0),      # 前两键相等 → 比 cost（升序）
    (0.5, 0.5, 20.0, 0.5, 0.5, 10.0),
    (0.5, 0.5, 10.0, 0.5, 0.5, 10.0),      # 全等 → 平局
    (0.0, 0.0, 1.0, 0.0, 0.0, 274.0),      # G3 里真实出现的那一类
    (0.0, 0.0, 274.0, 0.0, 0.0, 1.0),
    (0.1380, 0.3786, 38.2, 0.1380, 0.3786, 38.2),   # 真实基线数字，全等
    (1.0 / 3.0, 2.0 / 3.0, 0.0, 1.0 / 3.0, 2.0 / 3.0, 1e-9),  # 极小 cost 差
    (0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
    # 2026-12-23 改序的真实数据点：dedup 策略 f1 高、coverage 低
    (0.3879, 0.5230, 189.0, 0.1922, 0.6322, 258.0),
    (0.1922, 0.6322, 258.0, 0.3879, 0.5230, 189.0),
]


def build_probe(cxx):
    """编译 C++ 探针。失败返回 None（测试跳过该项，不算失败）。"""
    tmp = tempfile.mkdtemp(prefix="rsi_fitness_probe_")
    src = os.path.join(tmp, "probe.cc")
    with open(src, "w", encoding="utf-8") as f:
        f.write(PROBE)
    out = os.path.join(tmp, "probe")
    # 必须链上 k1.cc：CompareFitness 只在 harness_api.h 里**声明**，
    # 定义在 kernel/src/k1.cc。漏链的表现是 undefined reference，
    # 而本函数会把它当成「编译不可用」→ SKIP，于是一处真实的跨语言
    # 不一致就永远查不出来（SKIP 不等于通过）。k1.cc 又依赖
    # graph/predicate/certificate，一并链上。
    ksrc = os.path.join(ROOT, "kernel", "src")
    deps = [os.path.join(ksrc, f) for f in
            ("k1.cc", "graph.cc", "predicate.cc", "certificate.cc")]
    cmd = [cxx, "-std=c++20", "-I", os.path.join(ROOT, "kernel", "include"),
           "-o", out, src] + deps
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        # 把真实错误打到 stderr，否则「SKIP」会掩盖一个可修的链接问题。
        print("        探针编译失败（不是环境缺编译器，就该修）：",
              file=sys.stderr)
        print("        " + proc.stderr.strip().replace("\n", "\n        ")[:900],
              file=sys.stderr)
        shutil.rmtree(tmp, ignore_errors=True)
        return None, None
    return out, tmp


def main():
    print("SelectLoop")
    rs = load_module()

    # --- 1. 规范名与 Policy 的双向映射 -----------------------------------
    names = [rs.policy_name(c) for c in rs.enumerate_space()]
    expect(len(names) == len(set(names)),
           f"策略空间的 {len(names)} 个规范名互不碰撞")
    expect(len(names) == rs.space_size(),
           "枚举出的格点数等于 space_size()（没有漏也没有重）")
    for n in ("g1_t0_b0_d0", "g1_t16_b12_d1", "g0_t3_b4_d0"):
        p = rs.parse_name(n)
        expect(p is not None and rs.policy_name(p) == n,
               f"{n} 的名字↔Policy 往返闭合")
    for bad in ("garbage", "g1_t0_b0", "", "g1_t0_b0_d0_x", "gx_t0_b0_d0"):
        expect(rs.parse_name(bad) is None,
               f"非法名 {bad!r} 返回 None 而不是猜一个")

    # --- 2. compare_key 的字典序 -----------------------------------------
    # 顺序是 path_f1 → entity_coverage → cost（2026-12-23 起）。
    # 用具名构造，不用位置元组：三个分量都是 float，位置传递时改一次
    # 字典序就会静默串位，而两处都不会报错。
    ck = rs.compare_key
    K = rs.CaseScore
    expect(K._fields == ("path_f1", "entity_coverage", "cost"),
           f"CaseScore 的字段序与 Kernel FitnessKey 一致（实得 {K._fields}）")
    expect(ck(K(1.0, 0.0, 999.0), K(0.0, 1.0, 0.0)) < 0,
           "path_f1 高位压倒 coverage 与 cost")
    expect(ck(K(0.5, 0.8, 100.0), K(0.5, 0.2, 1.0)) < 0,
           "path_f1 相等时 coverage 高者胜（即使 cost 大得多）")
    expect(ck(K(0.5, 0.5, 10.0), K(0.5, 0.5, 20.0)) < 0,
           "前两键相等时 cost 低者胜")
    expect(ck(K(0.5, 0.5, 10.0), K(0.5, 0.5, 10.0)) == 0, "全等判平局")
    expect(ck(K(0.0, 0.0, 1.0), K(0.0, 0.0, 274.0)) < 0,
           "双方零产出时便宜者胜（G3 里负对照赢 9 案的那条路径）")
    # 改序要修的那一类：naive 全吐 coverage 高但 f1 低，改序前恒胜
    expect(ck(K(0.3879, 0.5230, 189.0), K(0.1922, 0.6322, 258.0)) < 0,
           "f1 高的候选胜过 coverage 高的「全吐」候选（改序前这条会红）")

    # --- 3. 接受规则：平局不算改进 ---------------------------------------
    K0 = rs.CaseScore
    same = {"c1": K0(0.5, 0.5, 10.0), "c2": K0(0.0, 0.0, 1.0)}
    w, l, t, dcov, n = rs.paired_verdict(same, dict(same))
    expect((w, l, t) == (0, 0, 2), "逐案全等 → W/L/T = 0/0/2")
    # 注意不要写成 `w > l is False`：Python 会解析成 (w > l) and (l is False)，
    # 而 l 是 int 0、`0 is False` 恒为假，于是整条断言恒假——一个永远红的测试
    # 与一个永远绿的测试一样没有信息量。
    expect(not (w > l),
           "全等的候选**不**满足 wins > losses（不会被当成改进）")
    expect(dcov == 0.0 and n == 2, "配对均值差为 0，共同案数为 2")

    better = {"c1": K0(0.9, 0.5, 10.0), "c2": K0(0.0, 0.0, 1.0)}
    w, l, t, _, _ = rs.paired_verdict(better, same)
    expect((w, l, t) == (1, 0, 1) and w > l,
           "一案更优一案持平 → 判为改进")
    worse = {"c1": K0(0.1, 0.5, 10.0), "c2": K0(0.0, 0.0, 1.0)}
    w, l, t, _, _ = rs.paired_verdict(worse, same)
    expect((w, l, t) == (0, 1, 1) and not (w > l),
           "一案更差一案持平 → 判为不改进")

    # 只在共同案例上配对。案例集不同就不该比——
    # 拿 A 案的分数与 B 案的分数比会产出无法归因的假改进。
    w, l, t, _, n = rs.paired_verdict({"c1": K0(1.0, 1.0, 1.0)},
                                      {"c9": K0(0.0, 0.0, 9.0)})
    expect((w, l, t, n) == (0, 0, 0, 0),
           "无共同案例时配对数为 0，不产出任何胜负")
    expect(not (w > l), "无共同案例 → 不判为改进")

    # --- 3b. 接受规则必须同时看聚合与配对 --------------------------------
    #
    # 回归用例，来自实测：候选 g1_t1_b1_d1 的 mean coverage 是 0.4626、
    # 现役 0.6322（聚合掉 0.17），但逐案配对 W/L/T = 9/6/43 ——
    # 43 案双方都零产出而候选更便宜，靠字典序第三键赢下 9 案。
    # 只用配对判据就会接受它，于是选择循环在聚合指标上下坡。
    K = rs.CaseScore
    inc = {f"c{i}": K(0.5, 0.9, 200.0) for i in range(6)}
    inc.update({f"z{i}": K(0.0, 0.0, 274.0) for i in range(43)})
    cand = {f"c{i}": K(0.0, 0.0, 1.0) for i in range(6)}     # 这 6 案大幅变差
    cand.update({f"z{i}": K(0.0, 0.0, 1.0) for i in range(43)})  # 这 43 案只赢 cost
    better, reason, w, l, t, ncommon, _ = rs.decide(cand, inc)
    expect(w > l, f"构造出的候选逐案配对确实胜多于负（W/L/T={w}/{l}/{t}）")
    expect(not better, "**但聚合更差时必须拒绝**（只用配对判据会接受它）")
    expect(reason == "aggregate_not_better",
           f"拒绝原因是 aggregate_not_better 而不是别的（实得 {reason}）")

    # 反向：聚合更优且配对不反对 → 接受
    good = {k: K(v.path_f1 + 0.05, v.entity_coverage, v.cost)
            for k, v in inc.items()}
    better, reason, w, l, t, _, _ = rs.decide(good, inc)
    expect(better and reason == "fitness_better",
           "第一键 path_f1 更优且逐案全胜 → 接受")

    # 聚合更优但配对多数反对（离群案抬起均值）→ 拒绝，且原因要能区分
    outlier = dict(inc)
    keys = sorted(inc)
    outlier[keys[0]] = K(9.0, 9.0, 0.0)          # 一个离谱的离群案
    for k in keys[1:20]:
        outlier[k] = K(inc[k].path_f1 - 0.01, inc[k].entity_coverage,
                       inc[k].cost)               # 其余略差
    better, reason, w, l, t, _, _ = rs.decide(outlier, inc)
    expect(reason in ("aggregate_not_better", "paired_test_against"),
           f"离群案抬起均值的情形被拒（原因 {reason}）")
    expect(not better, "离群案不能被当成改进")

    # 空 fit：无可评分案时不得判任何一方更好
    better, reason, _, _, _, ncommon, _ = rs.decide({}, inc)
    expect(not better and ncommon == 0,
           "候选无可评分案 → 拒绝（不能把「跑不出东西」当成改进）")

    # --- 3c. archive 记录的 metrics 必须与逐案分数一致 --------------------
    #
    # 回归用例：曾把 "mean_f1" 写成 cand_agg[1]，而 CaseScore 的字段序改过，
    # [1] 取到的是 entity_coverage。40/40 个候选的记录值全错，
    # 但接受判定不受影响（那条链全程具名），所以没有任何一处报错。
    fit2 = {"a": K0(0.30, 0.70, 100.0), "b": K0(0.50, 0.90, 200.0)}
    agg2 = rs.aggregate_key(fit2)
    expect(abs(agg2.path_f1 - 0.40) < 1e-12 and
           abs(agg2.entity_coverage - 0.80) < 1e-12 and
           abs(agg2.cost - 150.0) < 1e-12,
           "aggregate_key 的具名字段是各自分量的均值（f1=0.40, cov=0.80, cost=150）")
    m = rs.record_metrics(fit2, agg2, 1, 0, 1, 2, 0.1, True)
    expect(abs(m["mean_f1"] - 0.40) < 1e-12,
           f"archive 的 mean_f1 是 f1 的均值 0.40（实得 {m['mean_f1']:.4f}）")
    expect(abs(m["mean_cov"] - 0.80) < 1e-12,
           f"archive 的 mean_cov 是 coverage 的均值 0.80（实得 {m['mean_cov']:.4f}）")
    expect(m["mean_f1"] != m["mean_cov"],
           "两个字段不相同（相同就说明串位了，本例 f1=0.40 / cov=0.80）")
    expect(abs(m["mean_cost"] - 150.0) < 1e-12, "mean_cost 正确")
    expect(m["scorable"] == 2 and m["wins"] == 1 and m["paired_n"] == 2,
           "计数类字段原样透传")

    # --- 4. Gate C：状态与守恒计算 ---------------------------------------
    expect(rs.GATE_C_STATUS == "implemented",
           f"GATE_C_STATUS 是 implemented（实得 {rs.GATE_C_STATUS}）")

    def row(wall, kern, pass_):
        return {"status": "ok", "wall_ms": str(wall),
                "kernel_wall_ms": str(kern), "gate_c_pass": pass_}

    v, ratio, unacc, frac, detail = rs.gate_c_attribution(
        [row(100.0, 99.9, "1"), row(50.0, 49.9, "1")])
    expect(v == "pass" and abs(ratio - 149.8 / 150.0) < 1e-9,
           f"全部记账时 Gate C 通过（ratio={ratio:.4f}）")
    expect(abs(frac - 1.0) < 1e-12, "逐案通过率 1.0")

    # 未记账成本超过 5% 且绝对量可观 → 必须失败。这正是 §8.2 引的
    # GARAgent 教训：成本被挪进不计费的桶，而对着归因错误的指标做优化的
    # 自改进循环会演化出这种策略，不需要 agent 有任何恶意。
    v, ratio, unacc, frac, detail = rs.gate_c_attribution(
        [row(100.0, 60.0, "0"), row(50.0, 30.0, "0")])
    expect(v == "fail" and abs(ratio - 0.6) < 1e-9 and abs(unacc - 60.0) < 1e-9,
           f"40%（60 ms）墙钟未记账 → Gate C 失败（ratio={ratio:.4f}）")
    expect(abs(frac - 0.0) < 1e-12, "逐案通过率 0.0")

    # 聚合比例作判据，不是逐案比例的均值：小案的总墙钟只有几毫秒，
    # 时钟分辨率会让逐案比例剧烈抖动（实装前实测 0.773–0.966）。
    v, ratio, _, _, _ = rs.gate_c_attribution(
        [row(1.0, 0.5, "0"), row(1000.0, 999.0, "1")])
    expect(v == "pass" and abs(ratio - 999.5 / 1001.0) < 1e-9,
           "一个小案比例很差但聚合仍达标 → 通过（判据是聚合，不是逐案均值）")

    # 绝对量下限：比例难看但未记账的绝对量微不足道 → 通过，且详情说明理由。
    # 实测负对照 58 案总墙钟 0.1684 ms、比例 0.5115，那是微秒量级的时钟噪声。
    # 若按比例判失败，负对照会被闸门挡掉，G3 就成了空洞通过。
    v, ratio, unacc, _, detail = rs.gate_c_attribution(
        [row(0.10, 0.05, "0"), row(0.07, 0.03, "0")])
    expect(v == "pass" and unacc < rs.GATE_C_MIN_UNACCOUNTED_MS,
           f"未记账 {unacc:.4f} ms 低于下限 → 通过（不是按比例判的）")
    expect("无可藏成本" in detail,
           "详情说明是「无可藏成本」而不是「归因良好」——两者必须可区分")

    # 总墙钟为 0 → inconclusive，既不淘汰也不当通过。
    v, ratio, unacc, frac, detail = rs.gate_c_attribution([row(0.0, 0.0, "1")])
    expect(v == "inconclusive" and "无法判定" in detail,
           "总墙钟为 0 → inconclusive 并说明是无法判定（不是静默通过）")
    v, _, _, _, _ = rs.gate_c_attribution([])
    expect(v == "inconclusive", "没有任何行 → inconclusive（不淘汰）")
    expect(rs.GATE_C_MIN_UNACCOUNTED_MS > 0.0,
           "绝对量下限为正（为 0 就等于没有下限，微秒噪声会判失败）")

    # --- 5. 跨语言核对：compare_key vs C++ CompareFitness ----------------
    cxx = os.environ.get("CXX", "g++-14")
    if shutil.which(cxx) is None:
        print(f"  SKIP  找不到 {cxx}，跳过跨语言核对")
        return 2
    probe, tmp = build_probe(cxx)
    if probe is None:
        print("  SKIP  C++ 探针编译失败，跳过跨语言核对")
        return 2
    try:
        stdin = "".join(f"{a} {b} {c} {d} {e} {f}\n"
                        for a, b, c, d, e, f in PAIRS)
        proc = subprocess.run([probe], input=stdin, capture_output=True,
                              text=True, timeout=60)
        cpp = [int(x) for x in proc.stdout.split()]
        expect(len(cpp) == len(PAIRS),
               f"C++ 探针对 {len(PAIRS)} 组输入都给了结果（实得 {len(cpp)}）")
        mismatches = []
        for pair, c_sign in zip(PAIRS, cpp):
            py = ck(rs.CaseScore(pair[0], pair[1], pair[2]),
                    rs.CaseScore(pair[3], pair[4], pair[5]))
            py_sign = -1 if py < 0 else (1 if py > 0 else 0)
            if py_sign != c_sign:
                mismatches.append((pair, py_sign, c_sign))
        expect(not mismatches,
               f"Python compare_key 与 C++ CompareFitness 在 {len(PAIRS)} 组上逐对一致")
        for pair, py_sign, c_sign in mismatches[:5]:
            print(f"        {pair}: python={py_sign} cpp={c_sign}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print()
    print("全部通过" if g_failures == 0 else "存在失败", end="")
    print(f"（{g_checks} 项断言，失败 {g_failures} 项）")
    return 0 if g_failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
