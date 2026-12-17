#include "engine/syllable.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <unordered_map>

namespace mo::engine {

namespace {

// ---- 声母字符串 ----
const char * const kInitialText[] = {
    "",   "b", "p", "m", "f", "d", "t", "n", "l", "g", "k", "h",
    "j", "q", "x", "zh", "ch", "sh", "r", "z", "c", "s", "y", "w",
};

// ---- 韵母字符串 ----
// 顺序必须与 Final 枚举一致。I_ 是 zhi/chi/shi/ri/zi/ci/si 的那个 i，
// 单独记一个以免和齐齿呼的 i 混淆。
const char * const kFinalText[] = {
    "a", "o", "e", "i", "u", "v",                      // A O E I U V
    "ai", "ei", "ao", "ou",                            // Ai Ei Ao Ou
    "an", "en", "in", "un",                            // An En In Un
    "ang", "eng", "ing", "ong",                        // Ang Eng Ing Ong
    "er",                                              // Er
    "ia", "ie", "iao", "iou", "ian", "iang",           // Ia Ie Iao Iou Ian Iang
    "ua", "uo", "uai", "uei", "uan", "uen", "uang", "ueng",  // Ua Uo Uai Uei Uan Uen Uang Ueng
    "ve", "van", "vn",                                 // Ve Van Vn
    "i_",                                              // I_
};

// 拼写归一：iou → iu、uei → ui、uen → un、v → v（词库里也用 v）
const char * spelling(const char * fin) {
    if (std::strcmp(fin, "i_") == 0) return "i";   // zhi/chi/shi/ri/zi/ci/si 写出来就是 i
    if (std::strcmp(fin, "iou") == 0) return "iu";
    if (std::strcmp(fin, "uei") == 0) return "ui";
    if (std::strcmp(fin, "uen") == 0) return "un";
    return fin;
}

const char * final_text(Final f) { return kFinalText[static_cast<int>(f)]; }
const char * initial_text(Initial i) { return kInitialText[static_cast<int>(i)]; }

// ---- 合法组合表 ----
// 每个声母能配哪些韵母。用「韵母分组 + 例外」表达，比列 400 项好维护。
//
// 分组：
//   开口呼  a o e ai ei ao ou an en ang eng er
//   齐齿呼  i ia ie iao iu ian in iang ing
//   合口呼  u ua uo uai ui uan un uang ueng
//   撮口呼  v ve van vn
//   特殊    ong 只配非零声母且不含 j/q/x；i_ 只配 zh/ch/sh/r/z/c/s

// 各声母的韵母白名单（bitmask，1 << Final）
using Mask = unsigned long long;
constexpr Mask bit(Final f) { return 1ULL << static_cast<int>(f); }

// 开口呼韵母集合
//
// 注意这里刻意不含 o：汉语拼音里能单独接 o 的只有 b/p/m/f（bo po mo fo）
// 和零声母（o 哦）、lo/yo（走 kExtra）。以前把 o 放进通用开口呼，
// 于是 zh/ch/sh/r/z/c/s/d/t/n/g/k/h/j/q/x 全都凭空造出了 zho、cho、sho、
// do、to、zo 这类不存在的音节 —— 后果是敲 "zho" 被当成一个完整音节切掉，
// 永远补全不到 "zhong"，用户打「中」必须先敲够五个字母。
const Mask kOpen = bit(Final::A) | bit(Final::E) | bit(Final::Ai) | bit(Final::Ei) |
                   bit(Final::Ao) | bit(Final::Ou) | bit(Final::An) | bit(Final::En) |
                   bit(Final::Ang) | bit(Final::Eng);
// 齐齿呼
const Mask kQi = bit(Final::I) | bit(Final::Ia) | bit(Final::Ie) | bit(Final::Iao) | bit(Final::Iou) |
                 bit(Final::Ian) | bit(Final::In) | bit(Final::Iang) | bit(Final::Ing);
// 合口呼
const Mask kHe = bit(Final::U) | bit(Final::Ua) | bit(Final::Uo) | bit(Final::Uai) | bit(Final::Uei) |
                 bit(Final::Uan) | bit(Final::Uen) | bit(Final::Uang) | bit(Final::Ueng);
// 撮口呼
const Mask kCuo = bit(Final::V) | bit(Final::Ve) | bit(Final::Van) | bit(Final::Vn);

struct Rule { Initial ini; Mask finals; };

const Rule kRules[] = {
    // 零声母：开口呼（除 o 外都要 y/w 改写，见下面的 y/w 特殊处理）+ er
    // o 单独列出：零声母的「哦」就是 o 本身
    {Initial::Zero, kOpen | bit(Final::O) | bit(Final::Er)},
    // 双唇音 + 唇齿音（bo/po/mo 的 o 要显式给，kOpen 里已不含 o）
    {Initial::B, kOpen | bit(Final::O) | bit(Final::I) | bit(Final::Ie) | bit(Final::In) |
                 bit(Final::Ing) | bit(Final::U) | bit(Final::Iao) | bit(Final::Ian) |
                 bit(Final::Iang)},
    {Initial::P, kOpen | bit(Final::O) | bit(Final::I) | bit(Final::Ie) | bit(Final::In) |
                 bit(Final::Ing) | bit(Final::U) | bit(Final::Iao) | bit(Final::Ian) |
                 bit(Final::Iang)},
    {Initial::M, kOpen | bit(Final::O) | bit(Final::I) | bit(Final::Ie) | bit(Final::In) |
                 bit(Final::Ing) | bit(Final::U) | bit(Final::Iao) | bit(Final::Ian) |
                 bit(Final::Iang)},
    {Initial::F, kOpen | bit(Final::U) | bit(Final::O) | bit(Final::Ong) | bit(Final::Un)},
    // 舌尖中音
    {Initial::D, kOpen | bit(Final::I) | bit(Final::Ie) | bit(Final::Iao) | bit(Final::Iou) |
                 bit(Final::Ian) | bit(Final::In) | bit(Final::Ing) | bit(Final::U) |
                 bit(Final::Uo) | bit(Final::Uei) | bit(Final::Uan) | bit(Final::Uen) |
                 bit(Final::Uang) | bit(Final::Ong)},
    {Initial::T, kOpen | bit(Final::I) | bit(Final::Ie) | bit(Final::Iao) | bit(Final::Iou) |
                 bit(Final::Ian) | bit(Final::In) | bit(Final::Ing) | bit(Final::U) |
                 bit(Final::Uo) | bit(Final::Uei) | bit(Final::Uan) | bit(Final::Uen) |
                 bit(Final::Uang) | bit(Final::Ong)},
    {Initial::N, kOpen | bit(Final::I) | bit(Final::Ie) | bit(Final::Iao) | bit(Final::Iou) |
                 bit(Final::Ian) | bit(Final::In) | bit(Final::Iang) | bit(Final::Ing) |
                 bit(Final::U) | bit(Final::Uo) | bit(Final::Uei) | bit(Final::Uan) |
                 bit(Final::Uen) | bit(Final::Uang) | bit(Final::Ong) | bit(Final::V) |
                 bit(Final::Ve)},
    {Initial::L, kOpen | bit(Final::I) | bit(Final::Ia) | bit(Final::Ie) | bit(Final::Iao) |
                 bit(Final::Iou) | bit(Final::Ian) | bit(Final::In) | bit(Final::Iang) |
                 bit(Final::Ing) | bit(Final::U) | bit(Final::Uo) | bit(Final::Uei) |
                 bit(Final::Uan) | bit(Final::Uen) | bit(Final::Uang) | bit(Final::Ong) |
                 bit(Final::V) | bit(Final::Ve)},
    // 舌根音
    {Initial::G, kOpen | bit(Final::U) | bit(Final::Ua) | bit(Final::Uo) | bit(Final::Uai) |
                 bit(Final::Uei) | bit(Final::Uan) | bit(Final::Uen) | bit(Final::Uang) |
                 bit(Final::Ong)},
    {Initial::K, kOpen | bit(Final::U) | bit(Final::Ua) | bit(Final::Uo) | bit(Final::Uai) |
                 bit(Final::Uei) | bit(Final::Uan) | bit(Final::Uen) | bit(Final::Uang) |
                 bit(Final::Ong)},
    {Initial::H, kOpen | bit(Final::U) | bit(Final::Ua) | bit(Final::Uo) | bit(Final::Uai) |
                 bit(Final::Uei) | bit(Final::Uan) | bit(Final::Uen) | bit(Final::Uang) |
                 bit(Final::Ong)},
    // 舌面音：只配齐齿呼与撮口呼
    {Initial::J, kQi | kCuo | bit(Final::Ong)},
    {Initial::Q, kQi | kCuo | bit(Final::Ong)},
    {Initial::X, kQi | kCuo | bit(Final::Ong)},
    // 翘舌音
    {Initial::Zh, kOpen | bit(Final::I_) | bit(Final::U) | bit(Final::Ua) | bit(Final::Uo) |
                  bit(Final::Uai) | bit(Final::Uei) | bit(Final::Uan) | bit(Final::Uen) |
                  bit(Final::Uang) | bit(Final::Ong)},
    {Initial::Ch, kOpen | bit(Final::I_) | bit(Final::U) | bit(Final::Ua) | bit(Final::Uo) |
                  bit(Final::Uai) | bit(Final::Uei) | bit(Final::Uan) | bit(Final::Uen) |
                  bit(Final::Uang) | bit(Final::Ong)},
    {Initial::Sh, kOpen | bit(Final::I_) | bit(Final::U) | bit(Final::Ua) | bit(Final::Uo) |
                  bit(Final::Uai) | bit(Final::Uei) | bit(Final::Uan) | bit(Final::Uen) |
                  bit(Final::Uang) | bit(Final::Ong)},
    {Initial::R, kOpen | bit(Final::I_) | bit(Final::U) | bit(Final::Ua) | bit(Final::Uo) |
                 bit(Final::Uei) | bit(Final::Uan) | bit(Final::Uen) | bit(Final::Ong)},
    // 平舌音
    {Initial::Z, kOpen | bit(Final::I_) | bit(Final::U) | bit(Final::Uo) | bit(Final::Uei) |
                 bit(Final::Uan) | bit(Final::Uen) | bit(Final::Uang) | bit(Final::Ong)},
    {Initial::C, kOpen | bit(Final::I_) | bit(Final::U) | bit(Final::Uo) | bit(Final::Uei) |
                 bit(Final::Uan) | bit(Final::Uen) | bit(Final::Uang) | bit(Final::Ong)},
    {Initial::S, kOpen | bit(Final::I_) | bit(Final::U) | bit(Final::Uo) | bit(Final::Uei) |
                 bit(Final::Uan) | bit(Final::Uen) | bit(Final::Uang) | bit(Final::Ong)},
    // y/w：零声母的齐齿呼/合口呼/撮口呼写法，规则上等价于零声母
    {Initial::Y, kQi | kCuo | bit(Final::Ong) | bit(Final::O)},
    {Initial::W, kHe},
};

Mask allowed(Initial ini) {
    for (const auto & r : kRules) if (r.ini == ini) return r.finals;
    return 0;
}

struct Built {
    // 所有合法音节串 → (声母, 韵母)。按长度降序排列便于最长匹配。
    std::vector<std::pair<std::string, std::pair<Initial, Final>>> by_text;

    // 非规范写法 → 规范写法（目前只有 n/l 的 ü：lue→lve、nue→nve 等）。
    // 见生成循环里的注释：切出来的 Syllable.text 必须是规范形式，
    // 否则和词库内容比对上。
    std::unordered_map<std::string, std::string> alt_to_text;

    // 把「表里实际拼写」统一成规范写法。
    // 所有构造 Syllable.text 的地方都必须走这里 —— 漏一处就会出现
    // 「输入 lue 切出 text=lue，词库存 lve，比对失败」这种隐性 bug。
    std::string canonical(const std::string & text) const {
        const auto it = alt_to_text.find(text);
        return it == alt_to_text.end() ? text : it->second;
    }
    std::unordered_map<std::string, std::pair<Initial, Final>> map;

    // 按首字节分组的 by_text —— match_syllable 的加速索引。
    //
    // 为什么要这个：match_syllable 每次都要找「以 s[pos] 开头的最长音节」。
    // 原来线性扫全部 by_text（460 条），而它在 fuzzy_syllables / 切分 / 候选
    // 生成里被调用几十万次。实测单字母输入 z 要 1286µs，a 只要 7.7µs ——
    // 差 167 倍，根子就在这里：展开出 200 个音节，每个都冷扫 460 条。
    //
    // 分组后只扫同首字节的那一批（最大的是 'z'，约 75 条），少一个数量级。
    // 每组内部仍按长度降序，最长匹配语义不变。
    //
    // 用 256 个槽的数组而不是 unordered_map：首字节是 unsigned char，
    // 数组直接下标，没有哈希开销。空槽是空 vector，查不到就直接返回。
    std::array<std::vector<std::pair<std::string, std::pair<Initial, Final>>>, 256> by_initial;

    void rebuild_index() {
        for (auto & v : by_initial) v.clear();
        for (const auto & e : by_text) {
            if (e.first.empty()) continue;
            const auto c = static_cast<unsigned char>(e.first[0]);
            by_initial[c].push_back(e);
        }
        // by_text 已经按长度降序，逐组 push 后组内顺序就继承了这一性质，
        // 不必再排一次。
    }

    Built() {
        for (int i = 0; i <= static_cast<int>(Initial::W); i++) {
            const Initial ini = static_cast<Initial>(i);
            const Mask m = allowed(ini);
            for (int f = 0; f < static_cast<int>(Final::Count); f++) {
                const Final fin = static_cast<Final>(f);
                if (!(m & bit(fin))) continue;
                std::string t = std::string(initial_text(ini)) + spelling(final_text(fin));
                // j/q/x/y 后面的 ü 拼写作 u（ju/qu/xu/yu），但韵母仍记 V/Ve/Van/Vn，
                // 这样模糊音 v_u 才能正确匹配；n/l 后面的 ü 拼写作 v（nv/lv）。
                const bool umlaut = fin == Final::V || fin == Final::Ve ||
                                    fin == Final::Van || fin == Final::Vn;
                const bool juqx = ini == Initial::J || ini == Initial::Q ||
                                  ini == Initial::X || ini == Initial::Y;
                if (umlaut && juqx) {
                    // v 换成 u，不是删掉——删掉会生成 j/q/x/y 这种单字符假音节
                    for (auto & ch : t) if (ch == 'v') ch = 'u';
                }
                by_text.push_back({t, {ini, fin}});
                map[t] = {ini, fin};

                // n/l 后面的 ü，同时接受写成 u 的形式（lue / nue / luan / lun）。
                //
                // 标准拼音写作 lüe（键盘上 lve），但**绝大多数人打 lue** ——
                // 微软拼音、搜狗都接受，用户已经形成了肌肉记忆。
                // 实测：用户打 sheng lu e 想要「省略」，结果出「生路」，
                // 因为引擎只认 lve，lu 之后剩个 e 成了残渣。
                //
                // 只在 n/l 后面加。j/q/x/y 后面本来就写 u（ju/qu/xu/yu），
                // 已经在上面处理过了；其他声母根本不跟 ü 相拼。
                //
                // ⚠️ lue 有歧义：可能是 lüe（略），也可能是 lu+e（路+额）。
                // 但 n/l 组合的实际词里前者远多于后者，接受它是对的取舍 ——
                // 真要是「路额」那种罕见组合，用户还能继续打字。
                if (umlaut && !juqx && (ini == Initial::N || ini == Initial::L)) {
                    std::string alt = t;
                    bool replaced = false;
                    for (auto & ch : alt) {
                        if (ch == 'v') { ch = 'u'; replaced = true; }
                    }
                    if (replaced) {
                        // 🔴 别把 alt 当成独立音节 push 进去。
                        //
                        // 第一次写成了 by_text.push_back({alt, {ini, fin}})，
                        // 结果是：输入 "lue" 能切出来，但切出来的 Syllable 的
                        // text 是 "lue"，而词库里存的是 "lve" —— lookup_syllable
                        // 拿字符串直接比对，两者不等，候选为空。
                        //
                        // 正确做法：只加进「输入侧可识别」的集合，
                        // 并让 match_syllable 把 alt 认作 t（规范文本）。
                        // 这样切出来的 Syllable.text 永远是 "lve"，
                        // 和词库、和 pinyin_of 的输出全部一致。
                        alt_to_text[alt] = t;
                        by_text.push_back({alt, {ini, fin}});
                        map[alt] = {ini, fin};
                    }
                }
            }
        }
        // y/w 的改写：yi→i、wu→u、yu→v、ye→ie、yue→ve、yuan→van、yun→vn、
        // ya→ia、yao→iao、you→iou、yan→ian、yin→in、yang→iang、ying→ing、
        // wa→ua、wo→uo、wai→uai、wei→uei、wan→uan、wen→uen、wang→uang、weng→ueng
        struct YW { const char * from; Initial ini; Final fin; };
        static const YW kYW[] = {
            {"yi", Initial::Zero, Final::I},   {"wu", Initial::Zero, Final::U},
            {"yo", Initial::Zero, Final::O},
            {"yu", Initial::Zero, Final::V},   {"ye", Initial::Zero, Final::Ie},
            {"yue", Initial::Zero, Final::Ve}, {"yuan", Initial::Zero, Final::Van},
            {"yun", Initial::Zero, Final::Vn}, {"ya", Initial::Zero, Final::Ia},
            {"yao", Initial::Zero, Final::Iao},{"you", Initial::Zero, Final::Iou},
            {"yan", Initial::Zero, Final::Ian},{"yin", Initial::Zero, Final::In},
            {"yang", Initial::Zero, Final::Iang},{"ying", Initial::Zero, Final::Ing},
            {"wa", Initial::Zero, Final::Ua},  {"wo", Initial::Zero, Final::Uo},
            {"wai", Initial::Zero, Final::Uai},{"wei", Initial::Zero, Final::Uei},
            {"wan", Initial::Zero, Final::Uan},{"wen", Initial::Zero, Final::Uen},
            {"wang", Initial::Zero, Final::Uang},{"weng", Initial::Zero, Final::Ueng},
        };
        for (const auto & y : kYW) {
            const std::string t = y.from;
            if (map.count(t)) continue;   // 已在表里就不覆盖
            by_text.push_back({t, {y.ini, y.fin}});
            map[t] = {y.ini, y.fin};
        }
        // j/q/x + ong 实际写作 iong；dia、miu、nun、nou 等零散音节
        struct Extra { const char * from; Initial ini; Final fin; };
        static const Extra kExtra[] = {
            {"jiong", Initial::J, Final::Ong}, {"qiong", Initial::Q, Final::Ong},
            {"xiong", Initial::X, Final::Ong},
            {"dia", Initial::D, Final::Ia},   {"miu", Initial::M, Final::Iou},
            {"nun", Initial::N, Final::Uen},  {"fiao", Initial::F, Final::Iao},
            {"rua", Initial::R, Final::Ua},   {"zhei", Initial::Zh, Final::Ei},
            {"shei", Initial::Sh, Final::Ei}, {"sei", Initial::S, Final::Ei},
            {"cei", Initial::C, Final::Ei},   {"tei", Initial::T, Final::Ei},
            {"kei", Initial::K, Final::Ei},   {"gei", Initial::G, Final::Ei},
            {"lo", Initial::L, Final::O},     {"yo", Initial::Y, Final::O},
        };
        for (const auto & x : kExtra) {
            const std::string t = x.from;
            if (map.count(t)) continue;
            by_text.push_back({t, {x.ini, x.fin}});
            map[t] = {x.ini, x.fin};
        }
        std::sort(by_text.begin(), by_text.end(), [](const auto & a, const auto & b) {
            if (a.first.size() != b.first.size()) return a.first.size() > b.first.size();
            return a.first < b.first;
        });
        rebuild_index();
    }
};

const Built & built() {
    static const Built b;
    return b;
}

}  // namespace

std::string syllable_text(Initial ini, Final fin) {
    return std::string(initial_text(ini)) + spelling(final_text(fin));
}

std::string pinyin_of(const Syllable & s) { return s.text; }

size_t match_syllable(const std::string & s, size_t pos, Syllable * out) {
    const auto & b = built();
    if (pos >= s.size()) return 0;

    // 走首字节索引，不扫全表。
    // 组内顺序继承 by_text 的长度降序，所以第一个命中的就是最长音节 ——
    // 这正是「zh+ang 而不是 z+hang」所需要的最长匹配语义。
    const auto c = static_cast<unsigned char>(s[pos]);
    const auto & group = b.by_initial[c];
    for (const auto & e : group) {
        const size_t n = e.first.size();
        if (n > s.size() - pos) continue;
        if (std::memcmp(s.data() + pos, e.first.data(), n) != 0) continue;
        if (out) {
            out->initial = e.second.first;
            out->fin = e.second.second;
            // 非规范写法（lue）统一成规范写法（lve）：
            // 词库里存的是规范形式，Syllable.text 必须和它一致，
            // 否则 lookup_syllable 的字符串比对永远失败。
            const auto alt = b.alt_to_text.find(e.first);
            out->text = alt != b.alt_to_text.end() ? alt->second : e.first;
        }
        return n;
    }
    return 0;
}

std::vector<Span> segment_greedy(const std::string & input) {
    std::vector<Span> out;
    size_t pos = 0;
    while (pos < input.size()) {
        if (input[pos] == '\'') { pos++; continue; }   // 分隔符
        Syllable syl;
        size_t n = match_syllable(input, pos, &syl);
        if (n == 0) return {};   // 切不出
        out.push_back({pos, n, syl});
        pos += n;
    }
    return out;
}

PrefixSeg segment_prefix(const std::string & input) {
    PrefixSeg out;
    size_t pos = 0;
    while (pos < input.size()) {
        if (input[pos] == '\'') { pos++; continue; }
        Syllable syl;
        const size_t n = match_syllable(input, pos, &syl);
        if (n == 0) {
            // 剩下的是半个音节：只要它是某个音节的前缀就当未完成尾巴
            const std::string rest = input.substr(pos);
            for (const auto & e : built().by_text) {
                if (e.first.size() > rest.size() && e.first.compare(0, rest.size(), rest) == 0) {
                    out.tail = rest;
                    return out;
                }
            }
            return PrefixSeg{};   // 连半个音节都不是
        }
        out.done.push_back({pos, n, syl});
        pos += n;
    }
    return out;
}

std::vector<Span> segment_tolerant(const std::string & input, int * dropped) {
    if (dropped) *dropped = 0;

    std::vector<Span> out;
    size_t pos = 0;
    int drops = 0;
    // 最多容忍 2 个坏字符。再多就不是「打错一个」而是「打了别的词」，
    // 硬猜出来的候选比不给候选更烦人。
    constexpr int kMaxDrop = 2;

    while (pos < input.size()) {
        if (input[pos] == '\'') { pos++; continue; }   // 分隔符

        Syllable syl;
        const size_t n = match_syllable(input, pos, &syl);
        if (n > 0) {
            out.push_back({pos, n, syl});
            pos += n;
            continue;
        }

        // 切不出：跳过一个字符
        if (++drops > kMaxDrop) {
            if (dropped) *dropped = drops;
            return {};   // 错太多，放弃
        }
        pos++;
    }

    // 一个音节都没有 = 全被跳过了，没意义
    if (out.empty()) {
        if (dropped) *dropped = drops;
        return {};
    }
    if (dropped) *dropped = drops;
    return out;
}

std::vector<std::string> syllables_with_prefix(const std::string & prefix, size_t limit) {
    std::vector<std::string> out;
    if (prefix.empty()) return out;
    if (limit > 0) out.reserve(limit < 64 ? limit : 64);
    for (const auto & e : built().by_text) {
        if (e.first.size() > prefix.size() && e.first.compare(0, prefix.size(), prefix) == 0) {
            out.push_back(e.first);
            if (limit > 0 && out.size() >= limit) break;
        }
    }
    return out;
}

size_t syllable_count() { return built().by_text.size(); }

std::vector<std::vector<Span>> segment(const std::string & input) {
    std::vector<std::vector<Span>> results;
    std::vector<Span> cur;
    const size_t n = input.size();

    // 回溯枚举所有切法。上限 8 条，避免长串爆炸。
    std::function<void(size_t)> walk = [&](size_t pos) {
        if (results.size() >= 8) return;
        if (pos >= n) {
            if (!cur.empty()) results.push_back(cur);
            return;
        }
        if (input[pos] == '\'') { walk(pos + 1); return; }
        const size_t remain = n - pos;
        for (const auto & e : built().by_text) {
            const size_t len = e.first.size();
            if (len > remain) continue;
            if (input.compare(pos, len, e.first) != 0) continue;
            Syllable syl;
            syl.initial = e.second.first;
            syl.fin = e.second.second;
            syl.text = built().canonical(e.first);
            cur.push_back({pos, len, syl});
            walk(pos + len);
            cur.pop_back();
        }
    };
    walk(0);

    // 音节数少的优先（更长的词），其次按总长度（等长时无所谓）
    std::sort(results.begin(), results.end(), [](const auto & a, const auto & b) {
        return a.size() < b.size();
    });
    return results;
}

std::vector<std::vector<Span>> segment_with_tail(const std::string & input) {
    // 「切到能切的地方，末尾剩一个未完成的音节」。
    //
    // 这是输入法最常态的样子：打 jintiantianqizenmey 时，末尾的 y
    // 正是正在敲的 yang 的第一个字母。
    //
    // 🔴 不能改 segment() 的语义来做这件事。segment() 的契约是「整串
    // 切成合法音节」，候选生成、commit_partial 的音节计数都依赖它。
    // 试过直接在 segment() 里收零头方案，结果零头方案音节数最少、
    // 排到最前，generate 拿到的是被截断的音节序列，
    // 「今天」「今天天气」直接查不到 —— 6 个用例当场挂掉。
    //
    // 所以单独一个函数：先按前缀逐段切，每切出一段就记一个方案，
    // 直到切不动为止。最后一个方案是「最长可切前缀」。
    //
    // 返回值按切除的字符数降序：最长的在前，上层直接取 front()。
    std::vector<std::vector<Span>> out;
    const size_t n = input.size();
    std::vector<Span> cur;
    size_t pos = 0;
    while (pos < n) {
        if (input[pos] == '\'') { pos++; continue; }
        // 在当前位置试最长匹配（贪心）。输入法里不需要歧义枚举 ——
        // 这里只需要知道「能切到哪」，不用精确。
        size_t best_len = 0;
        Syllable best_syl{};
        for (const auto & e : built().by_text) {
            const size_t len = e.first.size();
            if (len > n - pos) continue;
            if (input.compare(pos, len, e.first) != 0) continue;
            if (len > best_len) {
                best_len = len;
                best_syl.initial = e.second.first;
                best_syl.fin = e.second.second;
                best_syl.text = built().canonical(e.first);
            }
        }
        if (best_len == 0) break;   // 切不动了，剩下的都是零头
        cur.push_back({pos, best_len, best_syl});
        pos += best_len;
        out.push_back(cur);         // 每切一个音节就记一个前缀方案
    }
    // 最长的在前
    std::reverse(out.begin(), out.end());
    return out;
}

bool fuzzy_equal(const Syllable & a, const Syllable & b, const FuzzyConfig & c) {
    if (a == b) return true;
    auto same_final_group = [&](Final x, Final y) {
        if (x == y) return true;
        if (c.an_ang && ((x == Final::An && y == Final::Ang) || (x == Final::Ang && y == Final::An))) return true;
        if (c.en_eng && ((x == Final::En && y == Final::Eng) || (x == Final::Eng && y == Final::En))) return true;
        if (c.in_ing && ((x == Final::In && y == Final::Ing) || (x == Final::Ing && y == Final::In))) return true;
        if (c.ian_iang && ((x == Final::Ian && y == Final::Iang) || (x == Final::Iang && y == Final::Ian))) return true;
        if (c.uan_uang && ((x == Final::Uan && y == Final::Uang) || (x == Final::Uang && y == Final::Uan))) return true;
        if (c.v_u && ((x == Final::V && y == Final::U) || (x == Final::U && y == Final::V))) return true;
        return false;
    };
    auto same_initial_group = [&](Initial x, Initial y) {
        if (x == y) return true;
        if (c.z_zh && ((x == Initial::Z && y == Initial::Zh) || (x == Initial::Zh && y == Initial::Z))) return true;
        if (c.c_ch && ((x == Initial::C && y == Initial::Ch) || (x == Initial::Ch && y == Initial::C))) return true;
        if (c.s_sh && ((x == Initial::S && y == Initial::Sh) || (x == Initial::Sh && y == Initial::S))) return true;
        if (c.n_l && ((x == Initial::N && y == Initial::L) || (x == Initial::L && y == Initial::N))) return true;
        if (c.f_h && ((x == Initial::F && y == Initial::H) || (x == Initial::H && y == Initial::F))) return true;
        if (c.r_l && ((x == Initial::R && y == Initial::L) || (x == Initial::L && y == Initial::R))) return true;
        return false;
    };
    return same_initial_group(a.initial, b.initial) && same_final_group(a.fin, b.fin);
}

bool partial_cut(const std::string & input, const std::vector<Span> & spans, size_t consume,
                 size_t * cut, std::string * rest) {
    if (input.empty() || spans.empty() || consume == 0) return false;
    if (consume > spans.size()) return false;

    // 前缀覆盖到第几个字符
    const size_t covered = spans.back().start + spans.back().len;
    const bool has_tail = covered < input.size();   // 末尾还有零头

    size_t pos;
    if (consume < spans.size()) {
        pos = spans[consume].start;
    } else {
        // consume 正好等于全部前缀音节。
        // 有零头时必须切在 covered，把零头留给用户继续打；
        // 没零头就是全覆盖，不该部分上屏（走完整 commit）。
        if (!has_tail) return false;
        pos = covered;
    }

    if (pos == 0 || pos >= input.size()) return false;

    if (cut) *cut = pos;
    if (rest) *rest = input.substr(pos);
    return true;
}

}  // namespace mo::engine
