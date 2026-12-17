#!/usr/bin/env python3
"""从使用日志里提炼个人词库，回写 user.mo。

思路
----
usage.tsv 每一行是「打某个拼音 → 从 200 个候选里选了第 N 个」。

    rank == 1   首选就是用户想要的 → 引擎猜对了，什么都不用做
    rank  > 1   用户翻页/按数字键去选后面的 → **首选错了**

第二种是最值钱的信号：它记录的是引擎在「这个人的实际用法」上判断失败的
实例。把这些词挑出来提到个人词库前面，下次同样拼音就能直接出。

判定规则（保守，宁可少提也不要污染）
------------------------------------
1. 只看 rank >= 2 的记录 —— 首选正确的词不需要「学习」，它本来就对
2. 同一个 (拼音, 文字) 至少出现 MIN_HITS 次改选 —— 一次可能是手滑
3. 改选次数 / 总次数 >= MIN_RATIO —— 偶尔用一次的词不该顶掉常用词
4. 权重按改选次数线性给，上限 MAX_WEIGHT 防止个别词霸榜

写入格式和 Lexicon::save_user 一致（见 lexicon.cpp）：
    'MOLX' | ver:u32 | n:u32 | [len:u32, word, py_n:u32, (len:u32, py)*, weight:f64, user:u8]*

用法
----
    python mine_usage.py                  # 分析并写入 user.mo
    python mine_usage.py --dry-run        # 只看报告不写
    python mine_usage.py --min-hits 3     # 提高门槛
"""

import argparse
import collections
import os
import struct
import subprocess
import sys

MAGIC = b"MOLX"
VERSION = 1

# 保守阈值。理由见文件头。
MIN_HITS = 2
MIN_RATIO = 0.6
BASE_WEIGHT = 2000.0     # 起点高于多数词库词组，保证一打就出来
PER_HIT = 400.0
MAX_WEIGHT = 6000.0


def usage_path():
    la = os.environ.get("LOCALAPPDATA", "")
    return os.path.join(la, "MoIME", "usage.tsv") if la else ""


def user_dict_path():
    """个人词库路径 —— **必须和 TSF 输入法读的是同一个文件**。

    🔴 之前这里写的是 %LOCALAPPDATA%，而 TextService::user_dict_path()
    读的是 %APPDATA%（漫游）。两个路径不等 → 脚本写的词库
    输入法永远读不到，功能全程空转。

    更难发现的原因：调试时用 mo_cli 验证，而 cli 也被改成读
    LOCALAPPDATA，于是「脚本写完 cli 能看到」看起来完全正常。
    自己搭的测试环路把 bug 一起盖住了。

    %APPDATA%（Roaming）的理由见 text_service.cpp 的注释：DLL 目录
    会被覆盖，用户攒的几百个词不能跟着丢；漫游目录还能换机器带走。
    """
    ad = os.environ.get("APPDATA", "")
    return os.path.join(ad, "MoIME", "user.mo") if ad else ""


def load_usage(path):
    """读日志，返回 [(pinyin, text, rank), ...]。坏行跳过不报错。"""
    rows = []
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if not line.strip() or line.startswith("#"):
                continue
            p = line.rstrip("\n").split("\t")
            if len(p) < 6:
                continue
            try:
                rank = int(p[3])
            except ValueError:
                continue
            py, text = p[1], p[2]
            if py and text:
                rows.append((py, text, rank))
    return rows


def analyse(rows, min_hits, min_ratio):
    """找出「首选被反复改选」的词，返回 [(pinyin, text, promote_weight, hits, total)]。"""
    total = collections.Counter()      # (py, text) -> 出现次数
    missed = collections.Counter()     # (py, text) -> 非首选次数

    for py, text, rank in rows:
        key = (py, text)
        total[key] += 1
        if rank >= 2:
            missed[key] += 1

    out = []
    for key, hits in missed.items():
        tot = total[key]
        if hits < min_hits:
            continue
        if tot <= 0 or hits / tot < min_ratio:
            continue
        py, text = key
        w = min(MAX_WEIGHT, BASE_WEIGHT + PER_HIT * hits)
        out.append((py, text, w, hits, tot))

    out.sort(key=lambda x: -x[3])
    return out


def read_user_mo(path):
    """读现有 user.mo，返回 {(word, tuple(py)): weight}。没有文件返回空。"""
    if not os.path.exists(path):
        return {}
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError:
        return {}

    if len(data) < 12 or data[:4] != MAGIC:
        return {}
    ver, n = struct.unpack_from("<II", data, 4)
    if ver != VERSION:
        return {}

    off = 12
    out = {}
    for _ in range(n):
        if off + 4 > len(data):
            break
        (wl,) = struct.unpack_from("<I", data, off)
        off += 4
        word = data[off:off + wl].decode("utf-8", "replace")
        off += wl
        if off + 4 > len(data):
            break
        (pn,) = struct.unpack_from("<I", data, off)
        off += 4
        pys = []
        for _ in range(pn):
            if off + 4 > len(data):
                break
            (sl,) = struct.unpack_from("<I", data, off)
            off += 4
            pys.append(data[off:off + sl].decode("utf-8", "replace"))
            off += sl
        if off + 9 > len(data):
            break
        (weight,) = struct.unpack_from("<d", data, off)
        off += 8
        off += 1   # user 标志
        out[(word, tuple(pys))] = weight
    return out


def write_user_mo(path, entries):
    """按 Lexicon::save_user 的格式写。entries 是 {(word, py_tuple): weight}。"""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    buf = bytearray()
    buf += MAGIC
    buf += struct.pack("<II", VERSION, len(entries))
    for (word, pys), weight in entries.items():
        wb = word.encode("utf-8")
        buf += struct.pack("<I", len(wb))
        buf += wb
        buf += struct.pack("<I", len(pys))
        for py in pys:
            pb = py.encode("utf-8")
            buf += struct.pack("<I", len(pb))
            buf += pb
        buf += struct.pack("<d", float(weight))
        buf += b"\x01"
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(buf)
    os.replace(tmp, path)     # 原子替换，避免写坏正在用的文件


def find_cli():
    """找 mo_cli.exe。先看脚本同级 build/，再看 PATH。"""
    here = os.path.dirname(os.path.abspath(__file__))
    cand = os.path.join(os.path.dirname(here), "build", "mo_cli.exe")
    if os.path.exists(cand):
        return cand
    for p in os.environ.get("PATH", "").split(os.pathsep):
        c = os.path.join(p, "mo_cli.exe")
        if os.path.exists(c):
            return c
    return None


def segments_of(pinyin):
    """用 mo_cli --segs 拿音节切分。失败返回 []。"""
    cli = find_cli()
    if not cli:
        return []
    try:
        r = subprocess.run([cli, "--segs", pinyin], capture_output=True,
                           text=True, encoding="utf-8", errors="replace", timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        return []
    if r.returncode != 0:
        return []
    return (r.stdout or "").strip().split()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--min-hits", type=int, default=MIN_HITS)
    ap.add_argument("--min-ratio", type=float, default=MIN_RATIO)
    ap.add_argument("--usage", default=None, help="usage.tsv 路径")
    ap.add_argument("--out", default=None, help="user.mo 路径")
    args = ap.parse_args()

    up = args.usage or usage_path()
    if not up or not os.path.exists(up):
        print("找不到使用日志：%s" % up)
        print("先打几个字，日志会自动生成。")
        return 1

    rows = load_usage(up)
    print("日志 %s" % up)
    print("  记录 %d 行" % len(rows))
    if not rows:
        print("  还没有记录，先打几个字再来。")
        return 0

    first = sum(1 for r in rows if r[2] == 1)
    print("  首选命中 %d 行（%.1f%%），改选 %d 行"
          % (first, first * 100.0 / len(rows), len(rows) - first))

    picks = analyse(rows, args.min_hits, args.min_ratio)
    print("\n值得提权的词（首选被反复改选，阈值 hits>=%d ratio>=%.0f%%）："
          % (args.min_hits, args.min_ratio * 100))
    if not picks:
        print("  无。说明当前排序在你实际用法上没出错。")
    for py, text, w, hits, tot in picks[:40]:
        print("  %-24s %-8s 改选 %2d/%2d 次 → 权重 %.0f" % (py, text, hits, tot, w))
    if len(picks) > 40:
        print("  ... 还有 %d 条" % (len(picks) - 40))

    if args.dry_run:
        print("\n--dry-run：不写文件。")
        return 0

    uf = args.out or user_dict_path()
    existing = read_user_mo(uf)
    print("\n现有个人词库 %s：%d 条" % (uf, len(existing)))

    added = updated = 0
    for py, text, w, hits, tot in picks:
        # 已有同名词条：直接提权
        hit = None
        for (word, pys), ow in existing.items():
            if word == text:
                hit = (word, pys)
                break
        if hit is not None:
            if w > existing[hit]:
                existing[hit] = w
                updated += 1
            continue

        # 没有：用 mo_cli --segs 切分后新增。
        #
        # 音节切分不能自己猜 —— 一个拼音串有多种切法（hunan 可以是
        # hu+nan 或 hun+an），切错就建了个打不出来的词条。
        # mo_cli 和输入法引擎用的是同一份切分表，切出来的才可信。
        segs = segments_of(py)
        # 音节数必须和汉字数对上，否则这个词条的拼音是错的
        han = sum(1 for ch in text if '\u4e00' <= ch <= '\u9fff')
        if not segs or len(segs) != han:
            print("  跳过 %s（切分 %s 与 %d 个汉字不匹配）"
                  % (text, " ".join(segs) if segs else "失败", han))
            continue
        existing[(text, tuple(segs))] = w
        added += 1

    write_user_mo(uf, existing)
    print("  更新 %d 条，新增 %d 条" % (updated, added))
    print("完成：%s" % uf)
    return 0


if __name__ == "__main__":
    sys.exit(main())