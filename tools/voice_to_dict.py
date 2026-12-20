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

import mo_dict_io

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
#
# 与打字学习同一尺度：打字一次上屏 +8（text_service.cpp kLearnDelta），
# 一句「已确认且跨句重复」的语音 ≈ 3 次选词 = +24；上限 30 次 = +240。
# 旧值 300/3000（≈375 次选词）会让语音长期压过打字证据。
BASE_DELTA = 24.0
MAX_TOTAL = 240.0
MIN_HAN = 2
# 新建词条的基准权重（与 C++ 学习路径一致：1200 起步），语音信用另加。
NEW_BASE = 1200.0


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


def state_path(user_mo_path=None):
    """已处理信用状态（与 mo_dict_sync.exe 共用同一文件）。

    记录每个词已经计入的语音信用；重复运行最多把信用补到目标值，
    不会再加一遍。用户词库路径被 --out 改掉时，状态也跟着放旁边。
    """
    if user_mo_path:
        return user_mo_path + ".voice.state"
    ad = os.environ.get("APPDATA", "")
    return os.path.join(ad, "MoIME", "voice_sync.state") if ad else ""


def read_state(path):
    """读状态：返回 ({word: credit}, meta dict)。坏行跳过，不抛。"""
    credits = {}
    meta = {}
    if not path or not os.path.exists(path):
        return credits, meta
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                line = line.rstrip("\n")
                if line.startswith("#"):
                    body = line.lstrip("#").strip()
                    if "=" in body:
                        k, v = body.split("=", 1)
                        meta[k.strip()] = v.strip()
                    continue
                p = line.split("\t")
                if len(p) >= 2:
                    try:
                        credits[p[0]] = float(p[1])
                    except ValueError:
                        pass
    except OSError:
        pass
    return credits, meta


def write_state(path, credits, meta=None):
    """原子写状态。只是状态，不需要加 user.mo 锁以外的锁（调用方已持锁）。"""
    lines = ["# MoIME voice sync state v1"]
    for k, v in (meta or {}).items():
        lines.append("# %s=%s" % (k, v))
    for word in sorted(credits):
        lines.append("%s\t%.6f" % (word, credits[word]))
    mo_dict_io.atomic_write_text(path, "\n".join(lines) + "\n")


def parse_since(text):
    """--since：支持 1d / 12h / 30m，或 YYYY-MM-DD（从当天 00:00 起）。"""
    s = (text or "").strip().lower()
    if not s:
        return None
    now = datetime.datetime.now()
    if s[-1:] in ("d", "h", "m"):
        try:
            n = int(s[:-1])
        except ValueError:
            raise ValueError("--since 格式不对：%s" % text)
        if n < 0:
            raise ValueError("--since 不能为负数")
        if s[-1] == "d":
            return now - datetime.timedelta(days=n)
        if s[-1] == "h":
            return now - datetime.timedelta(hours=n)
        return now - datetime.timedelta(minutes=n)
    for fmt in ("%Y-%m-%d", "%Y-%m-%d %H:%M:%S", "%Y-%m-%dT%H:%M:%S"):
        try:
            return datetime.datetime.strptime(s, fmt)
        except ValueError:
            pass
    raise ValueError("--since 格式不对：%s（例：1d / 12h / 30m / 2026-12-19）" % text)


def load_voice_lines(path=None, since=None):
    """读 YY 的已确认短语，返回 [(日期, 文本)]；since 给出时只取该时间之后。

    数据源是 %LOCALAPPDATA%/YY/phrases/YYYY-MM-DD.txt，一行
        HH:MM:SS<TAB>文本[<TAB>pid[<TAB>app]]
    后两列是新增的（只用于拼音 AI 上下文），本脚本读第 2 列文本即可。
    时间过滤按「文件日期 + 行内时间」得到本地时间，不依赖文件 mtime ——
    文件复制/同步会改 mtime，行内时间才是真实发生时间。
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
            dday = datetime.datetime.strptime(day, "%Y-%m-%d").date()
        except ValueError:
            dday = None
        try:
            with open(os.path.join(d, name), "r", encoding="utf-8", errors="replace") as f:
                for line in f:
                    parts = line.rstrip("\n").split("\t")
                    # 格式：HH:MM:SS<TAB>文本[<TAB>pid[<TAB>app]]
                    if len(parts) < 2 or not parts[1].strip():
                        continue
                    text = parts[1].strip()
                    if since is not None and dday is not None:
                        try:
                            t = datetime.datetime.strptime(parts[0], "%H:%M:%S").time()
                            when = datetime.datetime.combine(dday, t)
                            if when < since:
                                continue
                        except ValueError:
                            pass
                    out.append((day, text))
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
                # cur[1] 是「-词数」：同覆盖下词数越少它越大，所以用 >。
                # 之前写成 <，恰好偏好拆成更多词，把「下午三点」拆成
                # 「下午」+「三点」；C++ 同步工具按正确规则选整词，两边
                # 结果会不一致。这里统一成「覆盖最多、词数最少」。
                if cur[0] > best[0] or (cur[0] == best[0] and cur[1] > best[1]):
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
    ap.add_argument("--state", default=None)
    ap.add_argument("--since", default=None,
                    help="只处理该时间之后的短语：1d / 12h / 30m / YYYY-MM-DD")
    ap.add_argument("--top", type=int, default=30)
    args = ap.parse_args()

    try:
        since = parse_since(args.since)
    except ValueError as e:
        print(e)
        return 2

    d = args.log or phrases_dir()
    if not os.path.isdir(d):
        print("找不到 %s" % d)
        print("用 YY 说几句话（要真的写进输入框）才会生成。")
        return 1

    lines = load_voice_lines(d, since)
    print("YY 已确认短语目录 %s" % d)
    if args.since:
        print("  只处理 %s 之后的短语（--since %s）" % (since, args.since))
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

    uf = args.out or user_dict_path()
    sp = args.state or (state_path(args.out) if args.out else state_path())
    if not uf:
        print("错误: 取不到 APPDATA / --out，无法定位 user.mo")
        return 1
    if not sp:
        print("错误: 取不到状态文件路径")
        return 1

    # 先无锁读一次现有词库，只为决定哪些词需要反查拼音；真正写盘前会
    # 在锁内重新读最新版本（另一个进程可能刚刚加了词）。
    try:
        preview = mo_dict_io.read_user_mo(uf)
    except ValueError as e:
        print("\n错误: %s 损坏或不是 MOLX v1：%s" % (uf, e))
        print("  为防止把现有词库覆盖成空，本次不写入。")
        return 1

    existing_words = {e.word for e in preview.values()}
    need_py = [w for w in cnt if w not in existing_words]
    readings = batch_readings(need_py) if need_py else {}

    print("\n现有个人词库 %s：%d 条" % (uf, len(preview)))
    print("同步状态 %s" % sp)

    if args.dry_run:
        credits, _ = read_state(sp)
        print("\n--dry-run：不写文件。以下为相对已计信用的增量：")
        for w, n in sorted(cnt.items(), key=lambda x: -x[1])[: args.top]:
            target = min(MAX_TOTAL, BASE_DELTA * n)
            old = credits.get(w, 0.0)
            if target > old:
                print("  %-10s 信用 %.0f → %.0f（+%.0f）" % (w, old, target, target - old))
        print("--dry-run：不写文件。")
        return 0

    # 关键段：锁住 user.mo，重新读磁盘最新版本 + 状态，再按「目标信用 -
    # 已计信用」的增量写入。重复运行 target 不变 → 增量 0 → 文件不变。
    try:
        with mo_dict_io.lock_user_mo(uf):
            try:
                existing = mo_dict_io.read_user_mo(uf)
            except ValueError as e:
                print("\n错误: %s 损坏或不是 MOLX v1：%s" % (uf, e))
                print("  为防止把现有词库覆盖成空，本次不写入。")
                return 1

            credits, meta = read_state(sp)
            updated = added = skipped = changed = 0
            for w, n in cnt.items():
                target = min(MAX_TOTAL, BASE_DELTA * n)
                old = credits.get(w, 0.0)
                if target <= old:
                    continue
                delta = target - old

                hit = None
                for (word, pys), e in existing.items():
                    if word == w:
                        hit = (word, pys)
                        break
                if hit is not None:
                    e = existing[hit]
                    e.weight += delta
                    # 只有 touched 的条目也要持久化；这里补上标志，不能把
                    # 原来 user 的位清掉（flags 保留）。
                    e.touched = True
                    credits[w] = target
                    updated += 1
                    changed += 1
                    continue

                pys = readings.get(w)
                if not pys:
                    skipped += 1   # 基础词库也没有 → 多半是识别噪声
                    continue
                han = sum(1 for ch in w if "\u4e00" <= ch <= "\u9fff")
                if len(pys) != han:
                    skipped += 1
                    continue
                existing[(w, tuple(pys))] = mo_dict_io.Entry(
                    w, pys, NEW_BASE + target, user=True, touched=False)
                credits[w] = target
                added += 1
                changed += 1

            print("  加权 %d 条，新建 %d 条，跳过 %d 条（词库无拼音/切分不符）"
                  % (updated, added, skipped))
            if changed:
                mo_dict_io.write_user_mo(uf, existing)
                meta["last_sync"] = datetime.datetime.now().isoformat(timespec="seconds")
                meta["last_check"] = meta["last_sync"]
                meta["last_result"] = "phrases=%d,add=%d,update=%d,skip=%d" % (
                    len(lines), added, updated, skipped)
                write_state(sp, credits, meta)
                print("完成：%s" % uf)
            else:
                # 幂等：目标信用都已经计入，没有词需要改。仍刷新状态时间，
                # 避免自动同步把它当成「还没同步过」反复跑。
                meta["last_check"] = datetime.datetime.now().isoformat(timespec="seconds")
                write_state(sp, credits, meta)
                print("没有需要更新的词（已计信用 = 目标信用，重复运行不会重复加权）")
    except OSError as e:
        print("\n错误: 锁定/写入 %s 失败：%s" % (uf, e))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())