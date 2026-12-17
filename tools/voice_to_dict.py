#!/usr/bin/env python3
"""把 YY 语音说过的话喂进 MoIME 个人词库。

思路
----
YY 每次识别完成会写一行：

    VOICE_TEXT<TAB>qianfan<TAB>我们明天下午三点开会

这行是纯增量，不改变 YY 的任何现有行为（注入照旧走 UIA/打字）。

MoIME 这边读这行，把**说过的词**在个人词库里加权。效果：
语音说过「我们明天下午三点开会」，以后打 womenmingtian 时
「我们明天」会比以前更靠前。

为什么不实时读、直接在 DLL 里干
------------------------------
MoIME 的 DLL 被加载进**每个有输入框的应用**（记事本、浏览器、Word…）。
如果每个实例都去读日志、都去写 user.mo，会：

  1. 同一个词被加权 N 次（N = 同时开着的进程数），权重直接失控
  2. 多个进程同时写 user.mo，互相覆盖，文件损坏

所以这件事必须**单点执行**。做成离线脚本是最简单可靠的方式：
跑一次，所有实例下次加载词库时自然看到新权重。

和 mine_usage.py 的关系
----------------------
两个脚本互补，都往 user.mo 里写：

  mine_usage.py  读「候选被改选」的记录 → 修正排错的词
  voice_to_dict.py 读「语音说过的话」   → 加权常用的词

后者有个前者没有的优势：语音说的是**整句**，能顺带发现
「这两个字常连在一起说」—— 词组搭配的依据。

用法
----
    python tools/voice_to_dict.py --dry-run    # 看报告
    python tools/voice_to_dict.py              # 写入 user.mo
    python tools/voice_to_dict.py --since 1d   # 只处理最近一天
"""

import argparse
import collections
import datetime
import os
import re
import struct
import sys

MAGIC = b"MOLX"
VERSION = 1

# 权重策略（保守）
#
# 语音是个强信号：人不会对着麦克风念自己用不到的词。但也不能一次就
# 给到最高 —— 试音、念错、重复说同一句都会虚增。
#
#   BASE          每次说到的词 +这个
#   MAX_TOTAL     单个词累计上限（防止一段演讲里刷同一个词）
#   只处理 >= 2 字的词（单字无所谓排序，加权没意义）
BASE_DELTA = 300.0
MAX_TOTAL = 3000.0
MIN_HAN = 2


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


def phrases_dir():
    la = os.environ.get("LOCALAPPDATA", "")
    return os.path.join(la, "YY", "phrases") if la else ""


def load_voice_lines(path=None):
    """读 YY 的已确认短语，返回 [(日期, 文本)]。

    🔴 数据源从日志换成了 %LOCALAPPDATA%/YY/phrases/YYYY-MM-DD.txt。

    原来读 yy.log 里的 VOICE_TEXT 行，两个问题：

    1. **隐私**：YY 自己有条规矩「口述内容不落明文日志」（见
       SpeechInput 里写不进窗口那段注释）。那一行是我加的，直接
       违反了它 —— 而 yy.log 是 8MB 滚动、不加密、任何进程可读。

    2. **记错了对象**：日志那行写在**识别完成**处，但识别出来不等于
       写进了输入框。注入失败时 YY 明确不落地（宁可不插也不插错窗口），
       那种文本根本没出现在任何地方，却被当成「用户说过」加了权。

    phrases 目录只收**已成功写进输入框**的短语，记录点在注入成功之后。
    """
    d = path or phrases_dir()
    out = []
    if not os.path.isdir(d):
        return out
    for name in sorted(os.listdir(d)):
        if not name.endswith(".txt"):
            continue
        day = name[:-4]
        try:
            with open(os.path.join(d, name), "r", encoding="utf-8", errors="replace") as f:
                for line in f:
                    parts = line.rstrip("\n").split("\t")
                    # 格式：HH:MM:SS<TAB>文本
                    if len(parts) >= 2 and parts[1].strip():
                        out.append((day, parts[1].strip()))
        except OSError:
            continue
    return out


def segment_sentence(seg, in_dict):
    """把一句话切成词，只用词库里真实存在的词。

    🔴 滑窗会造假词，必须用动态规划选最优切分。

    实测「我们明天下午三点开会」的滑窗产出里有：
        下午   ← 真词
        天下   ← 假词（跨了「明天」和「下午」的边界）
        点开   ← 假词（跨了「三点」和「开会」）
    这些假词在词库里都存在（「天下」是个词，只是这里不该出现），
    光靠「词库里有」过滤不掉。

    关键观察：真词能**互相不重叠地覆盖整句**，假词不能。
    「明天」+「下午」+「三点」+「开会」正好铺满，
    而「天下」一旦选中就和「明天」或「下午」冲突 —— 它必然落选。

    所以用 DP 求「覆盖字数最多、词数最少」的切分：
      优先整句铺满（covered 最大），同样覆盖下选词数少的
      （「我们明天」作为一个 4 字词优于「我们」+「明天」）。

    in_dict 是判定函数，返回该词在词库里是否存在。
    """
    n = len(seg)
    # dp[i] = (covered, -words, [词...]) 从 i 开始的最优解
    # covered 是覆盖的字符数，-words 是为了「同覆盖下词少优先」取负
    dp = [None] * (n + 1)
    dp[n] = (0, 0, [])

    for i in range(n - 1, -1, -1):
        best = None
        # 单字跳过：单字不参与加权，但必须能跨过去才能铺满整句
        cand = dp[i + 1]
        if cand is not None:
            # 跳过一个字：covered 不增加，视为「没覆盖」
            best = cand

        for size in (2, 3, 4):
            if i + size > n:
                continue
            w = seg[i:i + size]
            if not in_dict(w):
                continue
            nxt = dp[i + size]
            if nxt is None:
                continue
            covered = nxt[0] + size
            words = nxt[1] - 1
            cur = (covered, words, [w] + nxt[2])
            if best is None:
                best = cur
            else:
                # 覆盖多者优先；覆盖相同则词少者优先
                if cur[0] > best[0] or (cur[0] == best[0] and cur[1] < best[1]):
                    best = cur
        dp[i] = best

    if dp[0] is None:
        return []
    return dp[0][2]


# 至少要在这么多**不同的句子**里出现过，才认为可信。
#
# 实测依据（用户 18 分钟的真实语音，18 条短语）：
#
#   跨多句出现：文件 7 句、内容 4 句、注意/填充/放入/天气/怎么样 各 3 句
#     —— 全是真实主题词
#   只出现 1 句：威力、名为、大布、编号、奇图片
#     —— 全是语音识别错出来的字（「助威力家」「那个名为临时文件」
#        「奇图片也放入大布编号」）
#
# 语音识别会产出大量同音错字，而这些错字基本不会在别处重现。
# 真词会。所以「跨句重复」是区分真词和噪声最省事也最准的判据。
#
# 代价：只说一次的新词进不来。但说错的词进词库比漏掉新词危害大得多 ——
# 错词会被永久加权，而且用户不知道为什么候选变得奇怪。
MIN_SENTENCES = 2

# 太短的句子不参与分词。
#
# 实测踩过：说一半松手，ASR 出「今天天。」—— 三个字里唯一能覆盖
# 两个字的词是「天天」，于是「天天」被当成用户说过的词加了权。
# 这不是分词的错，是输入本身残缺。
#
# 单句少于 MIN_SENT_HAN 个汉字直接丢弃：残缺句的切分不可信，
# 而正常说话很少只有两三个字。宁可漏加，也不要加错。
MIN_SENT_HAN = 4


def extract_words(text, in_dict):
    """从一句里抽出词。in_dict 是词库存在性判定。

    先粗切（正则拿连续汉字段），再对每段做 DP 最优分词。
    见 segment_sentence 的注释：滑窗会造假词，必须靠 DP 排掉。
    """
    segs = re.findall(r"[\u4e00-\u9fff]+", text)
    total_han = sum(len(x) for x in segs)
    if total_han < MIN_SENT_HAN:
        return []   # 残缺句，见 MIN_SENT_HAN 的注释

    out = []
    for seg in segs:
        if len(seg) < 2:
            continue
        out.extend(segment_sentence(seg, in_dict))
    return out


def read_user_mo(path):
    if not os.path.exists(path):
        return {}
    try:
        data = open(path, "rb").read()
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
        off += 1
        out[(word, tuple(pys))] = weight
    return out


def write_user_mo(path, entries):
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
    os.replace(tmp, path)


def find_cli():
    here = os.path.dirname(os.path.abspath(__file__))
    cand = os.path.join(os.path.dirname(here), "build", "mo_cli.exe")
    return cand if os.path.exists(cand) else None


def batch_readings(words):
    """批量反查拼音，返回 {词: [音节...]}。查不到的不在结果里。"""
    cli = find_cli()
    if not cli or not words:
        return {}
    try:
        import subprocess
        inp = "\n".join(words) + "\n"
        r = subprocess.run([cli, "--py"], input=inp, capture_output=True,
                           text=True, encoding="utf-8", errors="replace", timeout=60)
    except Exception:
        return {}
    out = {}
    for line in (r.stdout or "").splitlines():
        parts = line.split("\t")
        if len(parts) == 2 and parts[1].strip():
            out[parts[0]] = parts[1].split()
    return out


def batch_has(words):
    """一次查一批词在不在词库，返回 set。

    🔴 必须批量。逐个调 mo_cli --word 时，每次都要重载 12 万条词库
    （约 100ms），四句日志 42 个候选词就要 8 秒以上 —— 而 DP 分词是
    逐词询问的，串起来更慢。改用 --has 走一次 stdin/stdout，全部
    查询在 100ms 内完成。
    """
    cli = find_cli()
    if not cli or not words:
        return set()
    try:
        import subprocess
        inp = "\n".join(words) + "\n"
        r = subprocess.run([cli, "--has"], input=inp, capture_output=True,
                           text=True, encoding="utf-8", errors="replace", timeout=60)
    except Exception:
        return set()
    out = set()
    for line in (r.stdout or "").splitlines():
        parts = line.split("\t")
        if len(parts) == 2 and parts[1] == "1":
            out.add(parts[0])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--log", default=None)
    ap.add_argument("--out", default=None)
    ap.add_argument("--top", type=int, default=30)
    args = ap.parse_args()

    d = args.log or phrases_dir()
    if not os.path.isdir(d):
        print("找不到 %s" % d)
        print("用 YY 说几句话（要真的写进输入框）才会生成。")
        return 1

    lines = load_voice_lines(d)
    print("YY 已确认短语目录 %s" % d)
    print("  短语 %d 条" % len(lines))
    if not lines:
        print("  还没有记录。")
        print("  注意：只收**成功写进输入框**的，注入失败的不记。")
        return 0

    cli = find_cli()
    if not cli:
        print("\n错误: 找不到 mo_cli.exe，无法查询词库。")
        print("  这一步必须做 —— 没有词库做裁判，滑窗会造出大量假词。")
        return 1

    # 先粗拆出所有可能的候选，一次批量查完在不在词库，再跑 DP。
    #
    # 顺序很重要：DP 需要「某个词在不在」的答案，而一次批量查询
    # 比 DP 过程中逐词询问快两个数量级。所以先扫一遍所有 2-4 字窗口
    # 收集候选集，查完再让 DP 用现成的结果。
    raw_cands = set()
    for _, text in lines:
        if sum(1 for ch in text if "\u4e00" <= ch <= "\u9fff") < MIN_SENT_HAN:
            continue
        for seg in re.findall(r"[\u4e00-\u9fff]+", text):
            for size in (2, 3, 4):
                if len(seg) < size:
                    continue
                for i in range(len(seg) - size + 1):
                    raw_cands.add(seg[i:i + size])

    have = batch_has(sorted(raw_cands))
    print("  候选片段 %d 个，词库存在 %d 个" % (len(raw_cands), len(have)))

    def in_dict(w):
        return w in have

    # 统计每个词出现在多少个不同句子里（不是出现总次数）。
    #
    # 按「句子数」而不是「次数」的理由：一句话里重复同一个词（「文件
    # 的文件」）不该让它的权重翻倍，那不是独立证据。见 MIN_SENTENCES。
    cnt = collections.Counter()
    for _, text in lines:
        for w in set(extract_words(text, in_dict)):
            cnt[w] += 1

    # 丢掉只在 1 句里出现的
    dropped_noise = sum(1 for n in cnt.values() if n < MIN_SENTENCES)
    cnt = collections.Counter({w: n for w, n in cnt.items() if n >= MIN_SENTENCES})

    if not cnt:
        print("\n没有可用词。")
        return 0

    if dropped_noise:
        print("  丢弃 %d 个只在 1 句里出现的（多为识别同音错字）" % dropped_noise)

    print("\n值得加权的词（跨 ≥%d 句出现，按句数）：" % MIN_SENTENCES)
    for w, n in sorted(cnt.items(), key=lambda x: -x[1])[: args.top]:
        print("  %-10s 出现 %d 句 → +%.0f" % (w, n, min(MAX_TOTAL, BASE_DELTA * n)))

    if args.dry_run:
        print("\n--dry-run：不写文件。")
        return 0

    uf = args.out or user_dict_path()
    existing = read_user_mo(uf)
    print("\n现有个人词库 %s：%d 条" % (uf, len(existing)))

    # 已有词条 → 加权；没有 → 用词库反查到的拼音建条。
    #
    # 🔴 第一版只加权不新建，结果个人词库是空的，等于什么都没做 ——
    # 语音说的词永远进不来。这个功能的核心就是「新建」。
    #
    # 拼音从基础词库反查（mo_cli --py），不自己猜。猜会切错：
    # 「西安」是 xi an 还是 xian、「会议」是 hui yi 还是 hui i，
    # 切错建出来的条目打不出来，只会污染词库。
    #
    # 反查不到拼音的词直接跳过 —— 说明它在基础词库里也没有，
    # 属于语音识别造出来的假词（比如把「今天天」切成「天天」）。
    need_py = [w for w in cnt if not any(word == w for (word, _) in existing)]
    readings = batch_readings(need_py) if need_py else {}

    updated = 0
    added = 0
    skipped = 0
    for w, n in cnt.items():
        delta = min(MAX_TOTAL, BASE_DELTA * n)
        hit = None
        for (word, pys) in existing:
            if word == w:
                hit = (word, pys)
                break
        if hit is not None:
            existing[hit] = existing[hit] + delta
            updated += 1
            continue

        pys = readings.get(w)
        if not pys:
            skipped += 1   # 基础词库也没有 → 多半是识别噪声
            continue
        # 音节数必须和汉字数对上，否则这条拼音是错的
        han = sum(1 for ch in w if "\u4e00" <= ch <= "\u9fff")
        if len(pys) != han:
            skipped += 1
            continue
        # 起始权重：比语音累积量高一点，保证下次一打就靠前
        existing[(w, tuple(pys))] = max(BASE_DELTA, delta) + 500.0
        added += 1

    write_user_mo(uf, existing)
    print("  加权 %d 条，新建 %d 条，跳过 %d 条（词库无拼音/切分不符）"
          % (updated, added, skipped))
    print("完成：%s" % uf)
    return 0


if __name__ == "__main__":
    sys.exit(main())