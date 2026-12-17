#!/usr/bin/env python3
"""从白霜/rime-ice 词库生成 MoIME 的 word.tsv。

为什么换词库
------------
原来用 CC-CEDICT 自己生成，三个硬伤：

1. **没有词频。** CC-CEDICT 是词典，只有「有这个词」没有「多常用」。
   结果「天天」「大布」这种假词和真词同权重。
2. **覆盖少。** 10.5 万条，白霜 base 是 37.7 万条，另有 tencent 扩展 11MB。
3. **ü 的写法是 u:**，和我们音节表的 v 不一致 —— 106 条含 ü 的词
   在编译期被静默丢弃（省略/战略/侵略全没了）。

白霜词库（gaboolic/rime-frost）明确约定「nüe 虐 / lüe 略 使用 nve lve」，
和我们的音节表一致；权重是按语料统计的真实词频，跨词比较有意义。

词频缩放
--------
白霜权重跨度 1 ~ 662839，MoIME 的候选算法按 74 ~ 1771 这个尺度调的。
直接搬会让生僻词的权重趋近 0、常用词爆表，排序被单个维度吃死。

用对数映射压到目标区间：

    w' = W_MIN + (ln(w) - ln(w_min)) / (ln(w_max) - ln(w_min)) * (W_MAX - W_MIN)

对数而不是线性：词频本身是长尾分布（齐普夫定律），线性映射会把
前 1% 的词全挤到上限，中间那批全压到下限，等于丢掉区分度。

用法
----
    python tools/import_rime_dict.py --src <词库目录>
    python tools/import_rime_dict.py --src <词库目录> --dry-run
"""

import argparse
import math
import os
import re
import sys

# 目标区间：和现有 MoIME 词库保持一致（74 ~ 1771，中位 456）
# 上限给 1800：单字另有 ×3 的 seed 加成（见 text_service.cpp），
# 这里不预乘，免得两处尺度打架。
W_MIN = 80.0
W_MAX = 1800.0

# 词库文件优先级。base 是主词库，ext/tencent 是扩展（大但更杂）。
# 按顺序合并，同词条取第一次出现的权重（base 的注音更可信）。
DEFAULT_SOURCES = ["cn_dicts/base.dict.yaml"]


def parse_dict_file(path):
    """解析 Rime .dict.yaml，返回 [(词, [音节...], 权重)]。

    Rime 词典格式：
      文件头是 YAML（... --- 之间），正文是 TSV
      正文每行：词<TAB>音节 音节<TAB>权重
      用 # 开头的是注释
    """
    out = []
    started = False
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                line = line.rstrip("\n")
                if not started:
                    # YAML 头以 --- 结束
                    if line.strip() == "...":
                        started = True
                    continue
                if not line or line.startswith("#"):
                    continue
                parts = line.split("\t")
                if len(parts) < 2:
                    continue
                word = parts[0].strip()
                # 白霜里有些词条带大写字母标记（见其安装文档 #356），
                # 那些是内部注音改写用的，不是真词，跳过。
                if not word or any(ch.isascii() and ch.isupper() for ch in word):
                    continue
                py = parts[1].split()
                if not py:
                    continue
                weight = 0.0
                if len(parts) >= 3 and parts[2].strip():
                    try:
                        weight = float(parts[2])
                    except ValueError:
                        weight = 0.0
                out.append((word, py, weight))
    except OSError:
        return []
    return out


def normalize_word(word):
    """只保留纯汉字词条。

    MoIME 的词库是「拼音→汉字」，引擎按汉字出候选。含标点/字母/空格的
    词条（白霜里有 emoji、英文、符号）会让候选窗显示怪东西，
    而且音节数对不上汉字数会导致切分异常。直接排除。
    """
    return all("\u4e00" <= ch <= "\u9fff" for ch in word)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True, help="rime-frost 仓库根目录")
    ap.add_argument("--out", default=None, help="输出 word.tsv")
    ap.add_argument("--extra", action="append", default=[],
                    help="额外词库（相对 src），可多次指定")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--top", type=int, default=12)
    args = ap.parse_args()

    here = os.path.dirname(os.path.abspath(__file__))
    out_path = args.out or os.path.join(os.path.dirname(here), "data", "word.tsv")

    files = list(DEFAULT_SOURCES) + args.extra
    entries = {}
    total_lines = 0

    for rel in files:
        p = os.path.join(args.src, rel)
        if not os.path.exists(p):
            print("跳过（不存在）: %s" % rel)
            continue
        rows = parse_dict_file(p)
        total_lines += len(rows)
        kept = 0
        for word, py, w in rows:
            if not normalize_word(word):
                continue
            # 音节数必须等于汉字数，否则注音是错的（比如多音字合并、
            # 或者带儿化的特殊注音）。错的注音打不出来，只会占地方。
            if len(py) != len(word):
                continue
            key = (word, tuple(py))
            if key in entries:
                continue      # 先出现的优先（base 在 extra 前面）
            entries[key] = w
            kept += 1
        print("%-28s 读 %6d 条，保留 %6d 条" % (rel, len(rows), kept))

    print("\n合计：读 %d 条，去重后 %d 条" % (total_lines, len(entries)))
    if not entries:
        print("没有可用的词条。")
        return 1

    # 对数映射到目标区间
    ws = [w for w in entries.values() if w > 0]
    if not ws:
        print("所有权重都是 0，无法缩放。")
        return 1
    lo, hi = min(ws), max(ws)
    llo = math.log(lo) if lo > 1 else 0.0
    lhi = math.log(hi) if hi > lo else llo + 1.0

    def scale(w):
        if w <= 0:
            return W_MIN
        if lhi <= llo:
            return (W_MIN + W_MAX) / 2
        t = (math.log(max(w, 1.0)) - llo) / (lhi - llo)
        t = max(0.0, min(1.0, t))
        return W_MIN + t * (W_MAX - W_MIN)

    rows = []
    for (word, py), w in entries.items():
        rows.append((word, " ".join(py), scale(w)))

    # 排序：拼音升序、权重降序。和原来 word.tsv 的约定一致
    # （build_dict 不依赖顺序，但人看的时候顺眼）。
    rows.sort(key=lambda r: (r[1], -r[2], r[0]))

    print("\n缩放后权重分布：")
    scaled = sorted(r[2] for r in rows)
    for label, idx in (("最小", 0), ("25%", len(scaled) // 4),
                       ("中位", len(scaled) // 2), ("75%", len(scaled) * 3 // 4),
                       ("最大", -1)):
        print("  %-4s %8.1f" % (label, scaled[idx]))

    print("\n抽查（词 / 拼音 / 缩放后权重）：")
    for r in rows[:args.top]:
        print("  %-8s %-16s %7.1f" % r)

    if args.dry_run:
        print("\n--dry-run：不写文件。")
        return 0

    # 备份原文件
    if os.path.exists(out_path):
        bak = out_path + ".bak"
        try:
            import shutil
            shutil.copy2(out_path, bak)
            print("\n原文件已备份到 %s" % bak)
        except OSError:
            pass

    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        for word, py, w in rows:
            f.write("%s\t%s\t%d\n" % (word, py, int(round(w))))
    print("写出 %s（%d 条）" % (out_path, len(rows)))
    return 0


if __name__ == "__main__":
    sys.exit(main())