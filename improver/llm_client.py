#!/usr/bin/env python3
"""LLM 调用点的公共小工具：按 base_url 选 API key。

## 为什么需要它（而不是各脚本自己 `A or B`）

诊断器（`diagnose.py`）与作者（`llm_author.py`）是**两个独立调用点**，
架构上允许、且实验上需要它们用**不同的模型**——同一模型既出诊断又执行诊断时，
让它质疑自己上一轮的输出既没动机也没新信息（实测第 1 代 LLM 臂正是把诊断
原样复述再实现，产出字面 no-op）。

而不同模型往往在不同服务商上。原先两个脚本各写了一份
`os.environ.get("DEEPSEEK_API_KEY") or os.environ.get("DASHSCOPE_API_KEY")`：
固定优先级、**不跟随 base_url**。一旦把作者指到 DashScope，它会把 DeepSeek 的
key 发过去 → 401，而报错看起来像「模型不可用」，排查方向直接错。

两份同逻辑的副本还会各自漂移（本项目已在 Gate C 的绝对下限上踩过：
C++ 逐案口径与 Python 聚合口径不同值，而没有任何一处报错）。所以这里只写一份。
"""

import os

# base_url 里的宿主特征 → 该服务商的环境变量名。
# 顺序有意义：先匹配更具体的。命中即停。
_KEY_BY_HOST = (
    ("deepseek", "DEEPSEEK_API_KEY"),
    ("dashscope", "DASHSCOPE_API_KEY"),
    ("aliyuncs", "DASHSCOPE_API_KEY"),
)


def env_var_for_base_url(base_url):
    """返回该 base_url 应当使用的环境变量名；认不出宿主时返回 None。"""
    low = (base_url or "").lower()
    for needle, var in _KEY_BY_HOST:
        if needle in low:
            return var
    return None


def resolve_api_key(base_url, explicit_env=None):
    """按 base_url 选出 API key。

    返回 (key, 说明字符串)；取不到时返回 (None, 原因)，由调用方决定怎么报错
    ——不在这里 sys.exit，否则单测没法覆盖失败分支。

    explicit_env 非空时优先用它（接其他服务商时不必改本文件）：
    例如 `--api-key-env MY_KEY`。
    """
    if explicit_env:
        key = os.environ.get(explicit_env)
        if key:
            return key, f"${explicit_env}（--api-key-env 显式指定）"
        return None, (f"--api-key-env 指定了 ${explicit_env}，但环境里没有它。"
                      f"base_url={base_url}")

    var = env_var_for_base_url(base_url)
    if var is None:
        # 认不出宿主就**不猜**：随便挑一个 key 发过去会得到 401，
        # 而 401 看起来像「模型/服务不可用」，把排查引向错误的方向。
        known = "、".join(sorted({v for _, v in _KEY_BY_HOST}))
        return None, (f"base_url={base_url} 的宿主认不出，不知道该用哪个 key。"
                      f"已知映射：{known}；其他服务商请用 --api-key-env 指定。")

    key = os.environ.get(var)
    if not key:
        return None, (f"base_url={base_url} 需要 ${var}，但环境里没有。"
                      f"（key 必须跟随 base_url，不能拿别家的顶替）")
    return key, f"${var}（由 base_url 宿主推出）"
