#!/usr/bin/env python3
# 从 CC-CEDICT 生成 Mo 词库源（TSV）：词<TAB>拼音空格分隔<TAB>权重
# CC-CEDICT: CC BY-SA 4.0
import os
import math, re, sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IN = os.path.join(ROOT, 'data', 'raw', 'cc_cedict.txt')
OUT = os.path.join(ROOT, 'data', 'word.tsv')
SUBTLEX = os.path.join(ROOT, 'data', 'raw', 'subtlex_wf.txt')

# 没有 SUBTLEX 词频的词，字频兜底要打折。见权重计算处的注释。
NO_FREQ_FACTOR = 0.30

# 行政区划白名单：这些词在字幕语料里天然低频（剧情不聊地名），
# 但在输入法场景非常常用 —— 用户打 shandong 就是想打「山东」。
#
# 实测偏差：
#   山东   6 次      山洞 151 次   → 打 shandong 出「山洞」
#   四川  13 次      四处 744 次   → 打 sichuan 出「四处」
#   广东  21 次      广洞（无意义） → 这个反而是对的
#   浙江   0 次（不在表里）
#
# 不靠猜：省级行政区 + 省会 + 直辖市，这是固定清单。
# 权重给 BASE + 400，压过字幕语料里的一般同音词，但仍低于
# 「继续」「决定」这类顶级高频词 —— 地名不该霸占所有首选。
PLACE_WEIGHT = 1400.0
PLACES = set("""
北京 上海 天津 重庆 河北 山西 辽宁 吉林 黑龙江 江苏 浙江 安徽 福建
江西 山东 河南 湖北 湖南 广东 海南 四川 贵州 云南 陕西 甘肃 青海
台湾 内蒙古 广西 西藏 宁夏 新疆 香港 澳门
石家庄 太原 沈阳 长春 哈尔滨 南京 杭州 合肥 福州 南昌 济南 郑州
武汉 长沙 广州 海口 成都 贵阳 昆明 西安 兰州 西宁 呼和浩特
南宁 拉萨 银川 乌鲁木齐 深圳 珠海 厦门 青岛 大连 苏州 无锡 宁波
温州 佛山 东莞 中山 惠州 汕头 湛江 洛阳 开封 徐州 常州 南通 扬州
""".split())

# 声调元音 -> 基本元音
TONE = {
    'ā':'a','á':'a','ǎ':'a','à':'a',
    'ē':'e','é':'e','ě':'e','è':'e',
    'ī':'i','í':'i','ǐ':'i','ì':'i',
    'ō':'o','ó':'o','ǒ':'o','ò':'o',
    'ū':'u','ú':'u','ǔ':'u','ù':'u',
    'ǖ':'v','ǘ':'v','ǚ':'v','ǜ':'v','ü':'v',
}
NUM_TONE = re.compile(r'([a-zü]+)([1-5])')

def clean_syllable(s):
    # 🔴 先把 ü 的各种写法归一成 v，再做别的。
    #
    # CC-CEDICT 里 ü 写成 u:（「省略」是 [sheng3 lu:e4]）。不处理的话：
    #   NUM_TONE 正则 ([a-zü]+)([1-5]) 匹配不到含冒号的串，
    #   整个音节没被清洗，冒号原样留在词库里 → 音节表匹配不上
    #   → 整条词在 build_dict 阶段被丢弃。
    #
    # 实测后果：「省略」根本不在词库里，打 shenglue 出「生路」。
    # 受影响的词共 106 条（所有含 ü 的：略/掠/女/吕/驴/律…）。
    #
    # 三种写法都要认：u:（CC-CEDICT）、ü（带音符的）、v（我们的标准）。
    s = s.replace('u:', 'v').replace('u\u0308', 'v').replace('ü', 'v')
    # 数字声调形式: hao3 -> hao
    s = s.lower()
    out = []
    for ch in s:
        if ch in TONE:
            out.append(TONE[ch])
        elif ch.isdigit():
            continue
        else:
            out.append(ch)
    return ''.join(out)

def is_han(w):
    return all('\u4e00' <= ch <= '\u9fff' for ch in w)


def load_trad(path):
    """Unihan 的繁体字集合。

    kSimplifiedVariant 指向的简体码位与自身不同 = 这个字是繁体。
    和 gen_char.py 用同一个判据、同一份白名单，两边必须一致 ——
    否则字库剔除了一批字，词组库还留着含这些字的词，
    打出来的词组里会夹着字库里根本不存在的字。
    """
    trad = set()
    try:
        with open(path, encoding='utf-8') as f:
            for line in f:
                if line.startswith('#'):
                    continue
                p = line.rstrip('\n').split('\t')
                if len(p) < 3 or p[1] != 'kSimplifiedVariant':
                    continue
                try:
                    cp = int(p[0][2:], 16)
                except ValueError:
                    continue
                if not (0x4E00 <= cp <= 0x9FFF):
                    continue
                tgt = p[2].split()[0].split('<')[0]
                try:
                    tcp = int(tgt[2:], 16)
                except ValueError:
                    continue
                if tcp != cp:
                    trad.add(chr(cp))
    except FileNotFoundError:
        pass
    return trad - TRAD_WHITELIST


# 和 gen_char.py 保持完全一致
TRAD_WHITELIST = set('著於藉覆後徵摺麽夥幺吒瑙阪麴軎瀵')

def load_subtlex(path):
    """读 SUBTLEX-CH 词频表，返回 {词: logW}。

    文件是 GB18030（不是 UTF-8）—— 原始发布就是这样，别改成 utf-8 读，
    会得到一堆乱码且词一个都匹配不上。

    格式（tab 分隔）：
        Word  WCount  W/million  logW  W-CD  W-CD%  logW-CD
    前两行是统计摘要，第三行是表头，之后才是数据。
    """
    out = {}
    try:
        raw = open(path, 'rb').read().decode('gb18030', 'replace')
    except OSError:
        print('警告: 找不到 %s，全部退回字频推算' % path)
        return out

    for line in raw.split('\n'):
        if not line or line.startswith('"'):
            continue
        p = line.split('\t')
        if len(p) < 4:
            continue
        if p[0] == 'Word':      # 表头
            continue
        word = p[0].strip()
        if not word:
            continue
        try:
            logw = float(p[3])
        except ValueError:
            continue
        # 同词取最大（表里有大小写/词性变体）
        if logw > out.get(word, -1):
            out[word] = logw
    return out


def main():
    # 繁体集合：含繁体字的词组直接丢弃。
    #
    # 为什么必须过滤：字库（char.tsv）已经剔掉 4699 个繁体字，
    # 词组库若还留着「傢具」「剋架」这种，打出来会在屏幕上出现
    # 字库里根本不存在的字 —— 用户看到的是一串乱码。
    #
    # 实测只有 64 条（0.06%），但都是真繁体，留着没好处。
    TRAD = load_trad(os.path.join(ROOT, 'data', 'raw', 'Unihan_Variants.txt'))

    rows = []
    seen = set()
    dropped_trad = 0
    for line in open(IN, encoding='utf-8', errors='ignore'):
        if not line or line[0] == '#':
            continue
        # 格式: 繁体 简体 [pin1 yin1] /释义/
        m = re.match(r'^\S+\s+(\S+)\s+\[([^\]]+)\]\s+/', line)
        if not m:
            continue
        word = m.group(1)
        pinyin = m.group(2)
        if not is_han(word):
            continue
        if any(ch in TRAD for ch in word):
            dropped_trad += 1
            continue
        n = len(word)
        if n < 2 or n > 4:
            continue
        sylls = [clean_syllable(x) for x in pinyin.split()]
        sylls = [x for x in sylls if x]
        if len(sylls) != n:
            continue
        py = ' '.join(sylls)
        key = (word, py)
        if key in seen:
            continue
        seen.add(key)
        rows.append((word, py, n))

    # ---- 词组权重：用字库里的字权重推算，不用本次词表的字频 ----
    #
    # 🔴 原来是用「这个字在本词表里出现在多少条词中」来推算 ——
    # freq[ch] 统计的是本次扫描到的 rows。后果是权重完全不稳定：
    # 只要词表少几百条（比如剔繁体丢了 624 条），每个字的 freq 都变，
    # 105047 条词的权重全部漂移。
    #
    # 实测过：剔繁体后重建，手机/决定/教育/经济 恢复了，但
    # 同学被「通学」压过、温度被「文读」压过 —— 纯粹是统计基准变了。
    # 这种「改 A 崩 B」的设计没法用。
    #
    # 改用 char.tsv 里的字权重（那份由 Unihan + GB2312 分级生成，稳定）。
    # 取组成字权重的几何平均：几何平均对「一个字很常见、另一个字很生僻」
    # 敏感，正好符合直觉 —— 「同学」两个都是常用字，得分高；
    # 「通学」的「通」也不差，但作为词组它远不如「同学」常用，
    # 这一层差异交给 seed 兜（seed 里有「同学」）。
    char_w = {}
    try:
        with open(os.path.join(ROOT, 'data', 'char.tsv'), encoding='utf-8') as f:
            for line in f:
                if line.startswith('#'):
                    continue
                p2 = line.rstrip('\n').split('\t')
                if len(p2) >= 3:
                    ch, wv = p2[0], float(p2[2])
                    # 同字多音取最高那个
                    if wv > char_w.get(ch, 0):
                        char_w[ch] = wv
    except FileNotFoundError:
        pass
    FALLBACK = 300.0   # 字库里没有这个字时的兜底（不该发生）

    # ---- 真实词频（SUBTLEX-CH）----
    #
    # 字频几何平均的根本缺陷是：它算「组成某些字的常见程度」，不是
    # 「这个词有多常用」。两者经常完全脱节 —— 实测：
    #
    #   继续 13221 次（字幕语料）   几许 1 次      → 差 13000 倍
    #   执行 1497 次               直行 0 次      → 直行根本没在用
    #   手机 3634 次               手记 3 次      → 差 1200 倍
    #   决定 10318 次              绝顶 46 次     → 差 224 倍
    #
    # 但按字频几何平均算，这几对的权重几乎一样（都由中等频字组成）,
    # 于是「几许」「直行」排到「继续」「执行」前面 —— 用户得翻页。
    # 日志里 jixu 那条 rank=2 就是这么来的。
    #
    # SUBTLEX-CH（Cai & Brysbaert 2010）：4700 万字的影视字幕语料，
    # 33.5M 词次。为什么选字幕而不是新闻语料：人打字说的是日常话，
    # 字幕比人民日报更接近实际输入场景。
    #
    # 映射：logW 是对数词频（0-6.2 量级）。乘 300 后 0→100（生僻词下限），
    # 6.2→1960（最高频词）。这个区间正好落在原先字频公式的量级上，
    # 所以不用重新调 seed 的 ×3 系数。
    sub = load_subtlex(SUBTLEX)

    lines = ['# 数据来源: CC-CEDICT (CC BY-SA 4.0) + SUBTLEX-CH 词频',
             '# 词\t拼音\t权重']
    hit_freq = 0
    for word, py, n in rows:
        freq = sub.get(word)
        if freq is not None and freq > 0:
            # 有真实词频：以它为准
            w = 100.0 + 300.0 * freq
            hit_freq += 1
        else:
            # 没有词频 —— 注意这**不等于**「不用这个词」。
            #
            # 两种可能：
            #   a) 专业名词、地名、人名、古语：语料里确实少见
            #   b) 字幕语料偶然没覆盖到的正常词
            #
            # 但兜底给高分是错的。实测「直行」不在 SUBTLEX 里，走字频兜底
            # 得 1716，反而压过有真实词频的「执行」（1497 次，得 1053）——
            # 一个语料里零出现的词排在 1497 次的词前面，逻辑上是荒谬的。
            #
            # 所以兜底打折到 0.45：让「没词频」的默认处在低频区间，
            # 只有真正高频才有资格排前面。宁可让生僻词沉底（用户翻一页
            # 就能找到），也不要让它霸占首选（每次都得翻页）。
            acc = 0.0
            for ch in word:
                acc += math.log(max(1.0, char_w.get(ch, FALLBACK)))
            w = (100.0 + 2.4 * math.exp(acc / n)) * NO_FREQ_FACTOR
        if word in PLACES:
            w = max(w, PLACE_WEIGHT)
        if n == 3:
            w *= 1.15
        elif n >= 4:
            w *= 1.25
        lines.append(f'{word}\t{py}\t{int(w + 0.5)}')

    with open(OUT, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines) + '\n')
    print(f'输出 {len(rows)} 条 -> {OUT}（丢弃含繁体字 {dropped_trad} 条，'
          f'命中 SUBTLEX 词频 {hit_freq} 条 / {hit_freq * 100 // max(1, len(rows))}%）')

main()