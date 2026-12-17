# 从 Unicode Unihan 提取汉字拼音与读音词频，生成 mo 词库的单字 TSV。
#
# 数据源：Unihan_Readings.txt（Unicode 官方，BSD 许可）
#
# 拼音来源按「现代性」排序，这是排序不是并列 —— 前一个字段有数据就不再
# 看后面的：
#
#   1. kHanyuPinlu   —— 《现代汉语频率词典》读音 + 真实词频，只有 3799 字
#   2. kXHC1983      —— 《现代汉语词典》1983 版，11072 字，现代读音，权威
#   3. kTGHZ2013     —— 《通用规范汉字表》2013，8105 字，国家标准读音
#   4. kMandarin     —— Unicode 主读音，44355 字，覆盖最广的兜底
#
# 🔴 kHanyuPinyin 被彻底排除。
#
# 它是《汉语大字典》的注音，包含古音、又音、方言音、地名音 —— 用来查
# 字典很好，用来做输入法就是灾难。实测：
#   唬  kHanyuPinyin = xiāo,guó,xià,hǔ,háo   ← guó 是古音
#       造成打 guo 时候选里冒出「唬」
#   划  kHanyuPinyin = huá,huà,guǒ           ← guǒ 是「划」的古读
#       造成打 guo 时冒出「划」
# 这些古音现代人一辈子不会用，出现在候选里就是噪声。
#
# 原来的优先级是 kHanyuPinlu → kHanyuPinyin → kMandarin，正好把最脏的
# 那个字段放在了第二顺位。
#
# 产出 data/char.tsv：词<TAB>拼音<TAB>权重（权重按词频归一到 1000 以内）
# 声调去掉、ü 写作 v。
#
# 用法：python3 tools/gen_char.py <Unihan_Readings.txt> <out.tsv> [Unihan_Variants.txt]
import math
import re
import statistics
import sys

TONE = {
    'ā': 'a', 'á': 'a', 'ǎ': 'a', 'à': 'a',
    'ē': 'e', 'é': 'e', 'ě': 'e', 'è': 'e',
    'ī': 'i', 'í': 'i', 'ǐ': 'i', 'ì': 'i',
    'ō': 'o', 'ó': 'o', 'ǒ': 'o', 'ò': 'o',
    'ū': 'u', 'ú': 'u', 'ǔ': 'u', 'ù': 'u',
    'ǖ': 'v', 'ǘ': 'v', 'ǚ': 'v', 'ǜ': 'v', 'ü': 'v',
    'ń': 'n', 'ň': 'n', 'ǹ': 'n', 'ḿ': 'm',
}


def strip_tone(s):
    return ''.join(TONE.get(c, c) for c in s).lower()


# Unihan 里的方言/古音标注，不是普通话拼音，直接丢弃
# 注意 o 是合法音节（哦），不能丢
BAD = {'r', 'm', 'n', 'ng', 'hng', 'hm', 'ê'}

# 繁简处理：默认直接剔除繁体字，不再靠折扣权重排在后面。
#
# 0.9 的折扣只让简体「稍微」靠前，一旦词频有别的差异就翻车：
# 实测「怎麼样」「黃」照样被选中。用户要的是「不要繁体」，
# 那就别留 —— 繁体字在简体输入法里属于噪声，不是选择项。
#
# 但 Unihan 的 kSimplifiedVariant 是无脑二分：只要指向的简体码位不同
# 就判成繁体。有一批字在简体文本里照样在用（著/於/藉/覆…），
# 剔除会让它们彻底打不出来。下面白名单兜住这批。
TRAD_WHITELIST = set('著於藉覆後徵摺麽夥幺吒瑙阪麴軎瀵')


def gb_level(ch):
    """字的常用度分级，按 GB2312 编码区判断。

    1 = GB2312 一级汉字（0xB0A1-0xD7F9，3755 字，按拼音排序的最常用字）
    2 = GB2312 二级汉字（0xD8A1-0xF7FE，3008 字，次常用）
    0 = 表外（生僻字，以及 Unicode 里收录但没有国标编码的字）

    为什么用 GB2312 而不是别的表：它是「中国用户日常会不会见到这个字」的
    最直接判据，且编码区本身就分了常用/次常用两档，不用另外找分级数据。
    现代 GBK/GB18030 收录范围太大（含大量生僻字），反而不适合做频度分层。
    """
    try:
        b = ch.encode('gb2312')
    except UnicodeEncodeError:
        return 0
    if len(b) != 2:
        return 0
    hi = b[0]
    if 0xB0 <= hi <= 0xD7:
        return 1
    if 0xD8 <= hi <= 0xF7:
        return 2
    return 0


def main():
    if len(sys.argv) < 3:
        print('usage: python3 gen_char.py <Unihan_Readings.txt> <out.tsv> [Unihan_Variants.txt]')
        return 1
    src, dst = sys.argv[1], sys.argv[2]
    variants = sys.argv[3] if len(sys.argv) > 3 else ''

    pinlu = {}     # kHanyuPinlu：带词频的现代读音（最准，但只 3799 字）
    xhc = {}       # kXHC1983：《现代汉语词典》，现代读音
    tghz = {}      # kTGHZ2013：《通用规范汉字表》，规范读音
    mandarin = {}  # kMandarin：主读音兜底（覆盖最广）

    with open(src, encoding='utf-8') as f:
        for line in f:
            if line.startswith('#'):
                continue
            parts = line.rstrip('\n').split('\t')
            if len(parts) < 3:
                continue
            field = parts[1]
            if field not in ('kHanyuPinlu', 'kXHC1983', 'kTGHZ2013', 'kMandarin'):
                continue
            try:
                cp = int(parts[0][2:], 16)
            except ValueError:
                continue
            if not (0x4E00 <= cp <= 0x9FFF):
                continue
            ch = chr(cp)
            val = parts[2]

            if field == 'kHanyuPinlu':
                d = pinlu.setdefault(ch, {})
                for m in re.finditer(r'([^\s()]+)\((\d+)\)', val):
                    py = strip_tone(m.group(1))
                    if py and py.isalpha() and py not in BAD:
                        d[py] = d.get(py, 0) + int(m.group(2))
            elif field == 'kXHC1983':
                # 格式：0476.020:hǔ 1243.040:xià —— 页码.序号:读音，空格分隔
                d = xhc.setdefault(ch, set())
                for tok in val.split():
                    if ':' not in tok:
                        continue
                    for r in tok.split(':', 1)[1].split(','):
                        py = strip_tone(r.strip())
                        if py and py.isalpha() and py not in BAD:
                            d.add(py)
            elif field == 'kTGHZ2013':
                # 格式：141.130:hǔ —— 同上
                d = tghz.setdefault(ch, set())
                for tok in val.split():
                    if ':' not in tok:
                        continue
                    for r in tok.split(':', 1)[1].split(','):
                        py = strip_tone(r.strip())
                        if py and py.isalpha() and py not in BAD:
                            d.add(py)
            else:
                d = mandarin.setdefault(ch, set())
                for r in val.split():
                    py = strip_tone(r)
                    if py and py.isalpha() and py not in BAD:
                        d.add(py)

    # 繁体字集合：kSimplifiedVariant 指向的简体与自身不同，说明这个字是繁体。
    # 简体字本身没有 kSimplifiedVariant（或指向自己），不会被误伤。
    trad = set()
    if variants:
        with open(variants, encoding='utf-8') as f:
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
                # 值可能是「U+8F6C」或「U+8F6C<kMatthews,...」，取第一个码位
                tgt = p[2].split()[0].split('<')[0]
                try:
                    tcp = int(tgt[2:], 16)
                except ValueError:
                    continue
                if tcp != cp:
                    trad.add(chr(cp))

    # 合并读音：按优先级「取第一个有数据的来源」，不再取并集。
    #
    # 取并集是原来 kHanyuPinyin 污染的直接原因 —— 把古音和现代音混在一起
    # 当同等读音处理（唬 的 guó、划 的 guǒ 都进了候选）。
    #
    # 现在的顺序（每个字只用一个来源，前面的有数据就不看后面的）：
    #   kHanyuPinlu（有词频，最准）→ kXHC1983（现代汉语词典）→
    #   kTGHZ2013（通用规范汉字表）→ kMandarin（Unicode 主读音）
    #
    # 为什么要「只用一个来源」而不是「并集 + 分数区分」：多个来源的读音
    # 集合本来就不一致（词典收 2 个、规范表收 3 个），并起来必然包含
    # 某些来源都不认的孤音。只取最权威那一份，才和「现代汉语里这个字
    # 怎么读」这个事实对齐。
    chars = {}
    src_name = {}
    for ch in set(pinlu) | set(xhc) | set(tghz) | set(mandarin):
        d = chars.setdefault(ch, {})
        pl = pinlu.get(ch, {})
        # 保留 kHanyuPinlu 的绝对词频，归一化留到最后全局做。
        #
        # 以前是「每个字内部归一到 1000」（1000 * fq / mx），于是每个字最常用的
        # 那个读音都拿满分 —— 「的」de 是 1000，「丈」zhàng 也是 1000，
        # 跨字完全不可比。排序退化成 Unicode 码点，敲 "z" 首项是「丈」不是「在」。
        if pl:
            src_name[ch] = 'pinlu'
            for py, fq in pl.items():
                d[py] = float(fq)
            # 🔴 不能在这里 continue！
            #
            # kHanyuPinlu 虽然带词频最准，但它和 kMandarin 一样只收主读音。
            # 「单」的 kHanyuPinlu 只有 dān(603)，一旦 continue 就丢掉了
            # 姓单的 shàn —— 那正是「打不出人名」的根源。
            #
            # 所以 pinlu 覆盖的字也要并进 kXHC1983 / kTGHZ2013 的读音，
            # 只是那些读音没有词频，归一化后落最低档（排在主读音后面）。
            for extra in (xhc.get(ch, set()) | tghz.get(ch, set())):
                if extra not in d:
                    d[extra] = 0.0
            continue
        # 主来源定「以谁为准」，但 kXHC1983 / kTGHZ2013 的读音要并进来。
        #
        # 为什么必须并：kMandarin 只给一个主读音，而姓氏、地名、象棋术语
        # 这类读音不体现在主读音里 —— 实测只取 kMandarin 时：
        #   单 → 只有 dan，丢了 shan（姓单）
        #   解 → 只有 jie，丢了 xie（姓解）
        #   车 → 只有 che，丢了 ju（象棋）
        #   石 → 只有 shi，丢了 dan（姓氏、容量单位）
        #   区 → 只有 qu，丢了 ou（姓区）
        # 这些不是古音，是现代汉语里真实存在的读法，丢了就打不出人名。
        #
        # 并进来是安全的：这两个来源本身就是现代读音（词典 / 国家标准）。
        # 唯一不能要的是 kHanyuPinyin —— 那个是《汉语大字典》全量古音，
        # 正是 唬 guó / 划 guǒ 这种污染的来源，已经彻底排除。
        primary = None
        for name, table in (('xhc', xhc), ('tghz', tghz), ('mandarin', mandarin)):
            if ch in table and table[ch]:
                primary = name
                break
        if primary is None:
            continue
        src_name[ch] = primary
        modern = set()
        modern |= xhc.get(ch, set())
        modern |= tghz.get(ch, set())
        if primary == 'mandarin':
            modern |= mandarin.get(ch, set())
        # 没有词频的读音记 0，归一化后落到最低档
        for py in modern:
            d[py] = 0.0

    # 归一化用 log 缩放，不是线性。
    #
    # 词频跨度太大：「的」75596 而中位数只有 83，线性归一到 [0,1000] 时
    # 除了最前面几十个字，其余全挤在 1~2 分，等于没区分 —— 实测「债」(36) 和
    # 完全没词频的「亝」同为 1 分，稀有字反而排前面。log 压缩后整个区间都有梯度。
    # 上限仍取 1000，与旧格式同量级，免得影响引擎里 log(1+weight) 的基准分。
    gmax = max((v for d in chars.values() for v in d.values()), default=1.0)
    if gmax <= 0:
        gmax = 1.0
    lmax = math.log1p(gmax)
    for d in chars.values():
        for py in d:
            d[py] = max(1.0, 1000.0 * math.log1p(d[py]) / lmax)

    # ---- 修正「无词频 = 极低频」这个假设 ----
    #
    # kHanyuPinlu 只覆盖 3800 个常用字，其余字的频次是 0，上面会被归一化
    # 到 1 —— 等于宣判「这个字几乎不用」。这是错的：没有数据 ≠ 发生率为零。
    # 后果实测：京、川 的频次都是 1，于是
    #   geo("北京") = sqrt(587 × 1) = 24   → 被「背景」(531) 压死
    # 修法：把「没有词频数据」的字提到中位数。
    #
    # 🔴 但这里原来一刀切，把所有无数据字都提到中位数 —— 于是 11732 个
    # GB2312 表外的生僻字（偟/兤/喤/堭/塃…）和常用字拿到同样的 406，
    # 敲 huang 会看到「黄 慌 偟 兤 喤 堭 塃 墴 奛 媓」—— 后面全是没人
    # 用的字，翻页体验极差。
    #
    # 现在按 GB2312 分级给不同基线：
    #   GB1（一级 3755 字，最常用）→ 中位数，和常用字平起平坐
    #   GB2（二级 3008 字，次常用）→ 中位数的 0.55，排常用字之后
    #   表外（11746 条生僻字）      → 中位数的 0.15，只在没别的候选时露头
    #
    # 为什么表外不给 1（极低）：Unicode 里确实有 GB 表外但在用的字
    #（囧/槑/各类人名用字）。0.15 让它们排得靠后但仍打得出来。
    sized = [d[py] for d in chars.values() for py in d if d[py] > 1.0]
    if sized:
        mid = statistics.median(sized)
        base = {1: mid, 2: mid * 0.55, 0: mid * 0.15}
        for ch, d in chars.items():
            lv = gb_level(ch)
            for py in d:
                if d[py] <= 1.0:
                    d[py] = base[lv]

    # 繁体剔除。
    #
    # 不再打折 —— 折扣只让简体「稍微」优先，词频稍有差异就翻车：
    # 实测「怎麼样」「黃」照样被选中。用户要的是不要繁体，那就直接删。
    #
    # 白名单之外的繁体字一律从字库消失，于是：
    #   - 输入 pinyin 只会出简体
    #   - 不会出现「時」「國」这类同码同音抢首位
    dropped = 0
    if trad:
        for ch in trad:
            if ch in TRAD_WHITELIST:
                continue
            if chars.pop(ch, None) is not None:
                dropped += 1

    n = 0
    with open(dst, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# 由 tools/gen_char.py 从 Unicode Unihan 生成\n')
        f.write('# 数据源: Unihan_Readings.txt (Unicode 官方, BSD 许可)\n')
        f.write('# 词<TAB>拼音<TAB>权重\n')
        for ch in sorted(chars):
            for py, w in sorted(chars[ch].items(), key=lambda x: -x[1]):
                f.write(f'{ch}\t{py}\t{w:.0f}\n')
                n += 1
    multi = sum(1 for c in chars.values() if len(c) > 1)
    from collections import Counter
    c = Counter(src_name.values())
    print(f'生成 {len(chars)} 个汉字, {n} 条读音, 其中多音字 {multi} 个, '
          f'剔除繁体 {dropped} 个（白名单保留 {len(TRAD_WHITELIST & trad)} 个）-> {dst}')
    print(f'  读音来源: 词频 {c["pinlu"]} / 现代汉语词典 {c["xhc"]} / '
          f'通用规范表 {c["tghz"]} / Unicode主音 {c["mandarin"]}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
