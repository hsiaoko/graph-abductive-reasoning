#!/usr/bin/env python3
"""建立 FinReflectKG-MultiHopQA 的 provenance → 三元组索引。

为什么需要这一步：QA 的 `entities` 字段是**给人看的展示名**，与图里的实体名
不是同一套东西。实测 808 个不同展示名对全量图（2,477,375 个实体）的命中率：
原样小写 60.4%，加去标点 61.4%，再加单复数归一后 end 槽的上限也只有 67.1%。
更糟的是子串匹配会产生**语义反转**的错误绑定，例如
`'Accrued Balance'` → `'non-accrued balance'`，且不报错。

正解是按 provenance join：`path_data.hop_N_rel` 带 source_file / page_id /
chunk_id，而 parquet 正好有这三列。全量扫描 103 个分片后，555 案引用的
826 个 key 中 814 个命中（98.5%），缺失 12 个。缺失案例必须显式排除并计数，
不得用模糊匹配兜底（见 docs/architecture.md §15.2 ④）。

用法：
    python3 tools/build_provenance_index.py

输出（默认写 /tmp，属派生数据，不入库）：
    /tmp/provenance_index.json   "source_file|page_id|chunk_id" → 三元组列表
    /tmp/hop_keys.json           question_id → 各跳的 provenance key

耗时约 10 分钟（全量扫 1.6 GB parquet）。只读 555 案实际引用的 key，
因此内存占用与命中行数成正比，而不是与 17.5M 三元组成正比。
"""
import json, glob, os, collections, sys
import pyarrow.parquet as pq

QA = "/home/zhuxk/project/graph/GraphRAG/data/FinReflectKG-MultiHopQA/final_master_dataset.json"
DATA = "/ssd_data/zhuxk/graphs/KG/FinReflectKG/data"
OUT = "/tmp/provenance_index.json"

qs = json.load(open(QA))["questions"]

# 只收集 555 案实际引用的 provenance key，避免把 17.5M 行全load进内存
need = set()
hop_keys = {}
for q in qs:
    pd = q.get("path_data", {}) or {}
    ks = []
    for i in (1, 2, 3):
        r = pd.get(f"hop_{i}_rel")
        if isinstance(r, dict) and r.get("source_file"):
            k = (r["source_file"], r.get("page_id"), r.get("chunk_id"))
            need.add(k); ks.append(k)
        else:
            ks.append(None)
    hop_keys[q["question_id"]] = ks
print(f"555 案共引用 {len(need)} 个不同 provenance key", flush=True)

COLS = ["entity","entity_type","relationship","target","target_type",
        "source_file","page_id","chunk_id","year","ticker"]
index = collections.defaultdict(list)
shards = sorted(glob.glob(os.path.join(DATA, "train-*.parquet")))
for i, s in enumerate(shards):
    t = pq.read_table(s, columns=COLS)
    sf = t.column("source_file").to_pylist()
    pg = t.column("page_id").to_pylist()
    ck = t.column("chunk_id").to_pylist()
    ent = t.column("entity").to_pylist(); ety = t.column("entity_type").to_pylist()
    rel = t.column("relationship").to_pylist()
    tgt = t.column("target").to_pylist(); tty = t.column("target_type").to_pylist()
    yr = t.column("year").to_pylist(); tk = t.column("ticker").to_pylist()
    hit = 0
    for j in range(len(sf)):
        k = (sf[j], pg[j], ck[j])
        if k in need:
            index[k].append([ent[j], ety[j], rel[j], tgt[j], tty[j], yr[j], tk[j]])
            hit += 1
    if hit:
        print(f"  shard {i:3d} {os.path.basename(s)}: 命中 {hit} 行，累计 key {len(index)}", flush=True)
    del t

missing = need - set(index.keys())
print(f"\n=== 结果 ===")
print(f"需要的 key: {len(need)}   找到: {len(index)}   缺失: {len(missing)}")
if missing:
    for m in list(missing)[:8]: print(f"  缺失样本: {m}")
json.dump({f"{k[0]}|{k[1]}|{k[2]}": v for k, v in index.items()}, open(OUT, "w"))
json.dump({str(qid): ks for qid, ks in hop_keys.items()}, open("/tmp/hop_keys.json", "w"))
print(f"已写 {OUT}")
