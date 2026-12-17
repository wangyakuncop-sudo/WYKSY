// 音节表与切分的自测。不依赖任何框架：cmake -S . -B build && cmake --build build && ./build/mo_test
#include <cstdio>
#include <string>
#include <vector>

#include "engine/syllable.h"

using namespace mo::engine;

static int g_fail = 0, g_check = 0;
#define CHECK(c)                                                      \
    do {                                                              \
        g_check++;                                                    \
        if (!(c)) { g_fail++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

static bool is_syllable(const std::string & s) { return match_syllable(s, 0) == s.size(); }

// 常用音节抽样：必须全部合法
static const char * const kValid[] = {
    "a", "ai", "an", "ang", "ao", "ba", "bai", "ban", "bang", "bao", "bei", "ben", "beng", "bi",
    "bian", "biao", "bie", "bin", "bing", "bo", "bu", "ca", "cai", "can", "cang", "cao", "ce",
    "cen", "ceng", "cha", "chai", "chan", "chang", "chao", "che", "chen", "cheng", "chi", "chong",
    "chou", "chu", "chua", "chuai", "chuan", "chuang", "chui", "chun", "chuo", "ci", "cong", "cou",
    "cu", "cuan", "cui", "cun", "cuo", "da", "dai", "dan", "dang", "dao", "de", "dei", "den",
    "deng", "di", "dia", "dian", "diao", "die", "ding", "diu", "dong", "dou", "du", "duan", "dui",
    "dun", "duo", "e", "ei", "en", "eng", "er", "fa", "fan", "fang", "fei", "fen", "feng", "fo",
    "fou", "ga", "gai", "gan", "gang", "gao", "ge", "gei", "gen", "geng", "gong", "gou",
    "gu", "gua", "guai", "guan", "guang", "gui", "gun", "guo", "ha", "hai", "han", "hang", "hao",
    "he", "hei", "hen", "heng", "hong", "hou", "hu", "hua", "huai", "huan", "huang", "hui", "hun",
    "huo", "ji", "jia", "jian", "jiang", "jiao", "jie", "jin", "jing", "jiong", "jiu", "ju",
    "juan", "jue", "jun", "ka", "kai", "kan", "kang", "kao", "ke", "kei", "ken", "keng", "kong",
    "kou", "ku", "kua", "kuai", "kuan", "kuang", "kui", "kun", "kuo", "la", "lai", "lan", "lang",
    "lao", "le", "lei", "leng", "li", "lian", "liang", "liao", "lie", "lin", "ling", "liu",
    "lo", "long", "lou", "lu", "lv", "luan", "lve", "lun", "luo", "ma", "mai", "man", "mang",
    "mao", "me", "mei", "men", "meng", "mi", "mian", "miao", "mie", "min", "ming", "miu", "mo",
    "mou", "mu", "na", "nai", "nan", "nang", "nao", "ne", "nei", "nen", "neng", "ni", "nian",
    "niang", "nie", "nin", "ning", "niu", "nong", "nou", "nu", "nv", "nuan", "nve", "nuo",
    "o", "ou", "pai", "pan", "pang", "pao", "pei", "pen", "peng", "pi", "pian", "piao",
    "pie", "pin", "ping", "po", "pou", "pu", "qi", "qia", "qian", "qiang", "qiao", "qin",
    "qing", "qiong", "qiu", "qu", "quan", "que", "qun", "ran", "rang", "rao", "re", "ren", "reng",
    "ri", "rong", "rou", "ru", "rua", "ruan", "rui", "run", "ruo", "sa", "sai", "san", "sang",
    "sao", "se", "sen", "seng", "sha", "shai", "shan", "shang", "shao", "she", "shei", "shen",
    "sheng", "shi", "shou", "shu", "shua", "shuai", "shuan", "shuang", "shui", "shun", "shuo",
    "si", "song", "sou", "su", "suan", "sui", "sun", "suo", "ta", "tai", "tan", "tang", "tao",
    "te", "tei", "teng", "ti", "tian", "tiao", "tie", "ting", "tong", "tou", "tu", "tuan", "tui",
    "tun", "tuo", "wa", "wai", "wan", "wang", "wei", "wen", "weng", "wo", "wu", "xi", "xia",
    "xian", "xiang", "xiao", "xie", "xin", "xing", "xiong", "xiu", "xu", "xuan", "xue", "xun",
    "ya", "yan", "yang", "yao", "ye", "yi", "yin", "ying", "yo", "yong", "you", "yu", "yuan",
    "yue", "yun", "za", "zai", "zan", "zang", "zao", "ze", "zei", "zen", "zeng", "zha", "zhai",
    "zhan", "zhang", "zhao", "zhe", "zhei", "zhen", "zheng", "zhi", "zhong", "zhou", "zhu",
    "zhua", "zhuai", "zhuan", "zhuang", "zhui", "zhun", "zhuo", "zi", "zong", "zou", "zu", "zuan",
    "zui", "zun", "zuo",
};

// 明确非法的组合：不能因为规则表写错而放行
static const char * const kInvalid[] = {
    "bua", "jua", "xua", "gi", "ki", "hi", "zhii", "rii", "fua", "nia",
    "buo", "pua", "muo", "fuo", "juo", "quo", "xuo", "liua",
    "aa", "ee", "oo", "bb", "zh", "ch", "sh", "ng", "q", "x",
};

static void test_valid() {
    int bad = 0;
    for (const char * s : kValid) {
        if (!is_syllable(s)) { std::printf("  应合法却不是: %s\n", s); bad++; }
    }
    CHECK(bad == 0);
    // 抽样数和表总数是两回事：抽样是手写的用例清单，
    // 以前文档把抽样数（406）当成了音节表大小，是错的。
    std::printf("合法音节抽样: %zu 个, 失败 %d（音节表总数 %zu）\n",
                sizeof(kValid) / sizeof(kValid[0]), bad, syllable_count());
}

static void test_invalid() {
    int bad = 0;
    for (const char * s : kInvalid) {
        if (is_syllable(s)) { std::printf("  应非法却合法: %s\n", s); bad++; }
    }
    CHECK(bad == 0);
    std::printf("非法组合抽样: %zu 个, 误放行 %d\n", sizeof(kInvalid) / sizeof(kInvalid[0]), bad);
}

static void test_segment() {
    // 整串是一个音节
    auto g = segment_greedy("ni");
    CHECK(g.size() == 1 && g[0].syl.text == "ni");

    // 两字
    g = segment_greedy("nihao");
    CHECK(g.size() == 2);
    CHECK(g.size() == 2 && g[0].syl.text == "ni" && g[1].syl.text == "hao");

    // 歧义：xian 可以是 xian 或 xi+an
    auto all = segment("xian");
    CHECK(all.size() >= 2);
    bool has_one = false, has_two = false;
    for (const auto & s : all) {
        if (s.size() == 1 && s[0].syl.text == "xian") has_one = true;
        if (s.size() == 2 && s[0].syl.text == "xi" && s[1].syl.text == "an") has_two = true;
    }
    CHECK(has_one && has_two);
    // 音节数少的排前面
    CHECK(!all.empty() && all[0].size() == 1);

    // 撇号强制断开：xi'an 不切成 xian
    auto forced = segment_greedy("xi'an");
    CHECK(forced.size() == 2);
    CHECK(forced.size() == 2 && forced[0].syl.text == "xi" && forced[1].syl.text == "an");

    // 切不出返回空
    CHECK(segment_greedy("xyz").empty());
    CHECK(segment("qqq").empty());

    // 长串
    g = segment_greedy("jintiantianqizhenhao");
    CHECK(g.size() == 6);
    if (g.size() == 6) {
        CHECK(g[0].syl.text == "jin" && g[1].syl.text == "tian" && g[2].syl.text == "tian");
        CHECK(g[3].syl.text == "qi" && g[4].syl.text == "zhen" && g[5].syl.text == "hao");
    }

    // 音节位置连续且覆盖全串
    for (const auto & s : segment("womenzaizheli")) {
        size_t pos = 0;
        for (const auto & sp : s) {
            CHECK(sp.start == pos);
            pos += sp.len;
        }
        CHECK(pos == 13);   // women(5) + zai(3) + zheli(5)
    }

    // 末尾带半个音节（输入法最常见的状态）。
    //
    // 打 jintiantianqizenmey 的最后一刻，y 是正在打的 yang。
    // segment() 的契约仍是「整串切开」，对这种输入返回空 —— 这是对的，
    // 它不该假装切开。新增的 segment_with_tail 负责这种场景。
    CHECK(segment("jintiantianqizenmey").empty());

    {
        auto tails = segment_with_tail("jintiantianqizenmey");
        CHECK(!tails.empty());
        if (!tails.empty()) {
            const auto & best = tails.front();   // 最长前缀在前
            CHECK(best.size() == 6);             // jin tian tian qi zen me
            size_t pos = 0;
            for (const auto & sp : best) {
                CHECK(sp.start == pos);
                pos += sp.len;
            }
            CHECK(pos == 18);                    // 末尾 y 不在 Span 里
            CHECK(best[0].syl.text == "jin");
            CHECK(best[5].syl.text == "me");
        }
    }

    // 完整串两边都要能切
    CHECK(!segment("jintiantianqizenmeyang").empty());
    CHECK(segment_with_tail("jintiantianqizenmeyang").front().size() == 7);

    // 整串都切不开仍然是空（上层据此判定「不是拼音」）
    CHECK(segment("qqq").empty());
    CHECK(segment("zzzzz").empty());
}

static void test_fuzzy() {
    Syllable a, b;
    match_syllable("zhi", 0, &a);
    match_syllable("zi", 0, &b);
    FuzzyConfig off;
    CHECK(!fuzzy_equal(a, b, off));
    FuzzyConfig on;
    on.z_zh = true;
    CHECK(fuzzy_equal(a, b, on));

    Syllable c, d;
    match_syllable("nan", 0, &c);
    match_syllable("lang", 0, &d);
    FuzzyConfig f2;
    f2.an_ang = true;
    CHECK(!fuzzy_equal(c, d, f2));   // 声母不同
    Syllable e;
    match_syllable("nang", 0, &e);
    CHECK(fuzzy_equal(c, e, f2));    // 声母相同，韵母 an/ang 模糊
}

// 容错切分：拼错一个字符时跳过它继续切。
//
// 需求来源：用户用左右键+退格改错字是能改对的，但改完可能还是错的
//（woyaojiia 多一个 i、xianshii 多一个 i）。这两种 segment() 返回空，
// 候选窗一片空白 —— 用户会觉得「我改了怎么还是没反应」。
static void test_segment_tolerant() {
    // 正常输入：不该丢任何字符
    {
        int dropped = -1;
        const auto sp = segment_tolerant("woyaohuijia", &dropped);
        CHECK(!sp.empty());
        CHECK(dropped == 0);
        CHECK(sp.size() == 4);   // wo / yao / hui / jia
    }

    // 多一个 i：jiia 里第一个 i 切不出音节，跳过去 → ji + a
    {
        int dropped = -1;
        const auto sp = segment_tolerant("woyaojiia", &dropped);
        CHECK(!sp.empty());
        CHECK(dropped == 1);
        std::printf("  woyaojiia: 丢 %d 字符，切出 %zu 音节\n", dropped, sp.size());
    }

    // xianshii：末尾多一个 i
    {
        int dropped = -1;
        const auto sp = segment_tolerant("xianshii", &dropped);
        CHECK(!sp.empty());
        CHECK(dropped == 1);
        std::printf("  xianshii: 丢 %d 字符，切出 %zu 音节\n", dropped, sp.size());
    }

    // 错太多（3 个坏字符）应该放弃，不硬猜
    {
        int dropped = 0;
        const auto sp = segment_tolerant("qqqzzzxxx", &dropped);
        CHECK(sp.empty());
        std::printf("  qqqzzzxxx: 放弃（丢 %d 个）\n", dropped);
    }

    // 全是好字符但一个音节都没切出来（比如单字母），也不能崩
    {
        const auto sp = segment_tolerant("", nullptr);
        CHECK(sp.empty());
    }
}

// 部分上屏的切点计算。
//
// 这是用户实际踩过的两个 bug 的所在：
//   1. jintiantianqizenmey 选「今天」→ 上屏空串，后面 tiqnqizenmeyang 全丢
//   2. 末尾有零头时 consume 等于前缀音节数 → cut 取到串尾，零头被带上屏
//
// 语义三条：
//   consume <  前缀音节数        → 切在第 consume 个音节起点
//   consume == 前缀音节数，有零头  → 切在前缀末尾，零头留下
//   consume == 前缀音节数，无零头  → 全覆盖，不该部分上屏
static void test_partial_cut() {
    std::printf("\n[部分上屏切点]\n");

    auto prep = [](const char * s) {
        auto t = segment_with_tail(s);
        return t.empty() ? std::vector<Span>() : t.front();
    };

    size_t cut = 0;
    std::string rest;

    // ---- 场景 1：完整输入，consume 小于总数 ----
    // jintiantianqizenmeyang = jin tian tian qi zen me yang（7 音节）
    {
        const std::string in = "jintiantianqizenmeyang";
        auto sp = prep(in.c_str());
        CHECK(sp.size() == 7);
        // 选「今天」（2 音节）→ 切在 tian 之后
        CHECK(partial_cut(in, sp, 2, &cut, &rest));
        CHECK(cut == 7);                       // jin(3) + tian(4) = 7
        CHECK(rest == "tianqizenmeyang");
        // 选「今天天气」（4 音节）
        CHECK(partial_cut(in, sp, 4, &cut, &rest));
        CHECK(rest == "zenmeyang");
        // 全覆盖 → 不该部分上屏
        CHECK(!partial_cut(in, sp, 7, &cut, &rest));
        std::printf("  完整串：选2音节留 '%s'，选4音节留 '%s'，全覆盖走完整commit\n",
                    "tianqizenmeyang", "zenmeyang");
    }

    // ---- 场景 2：末尾有零头（y 是正在打的 yang）----
    // 这是「选了今天后面全没了」的现场
    {
        const std::string in = "jintiantianqizenmey";
        auto sp = prep(in.c_str());
        CHECK(sp.size() == 6);                 // 只有 6 个完整音节
        // 选「今天」（2 音节）→ 后面的必须留下，零头也要留
        CHECK(partial_cut(in, sp, 2, &cut, &rest));
        CHECK(rest == "tianqizenmey");         // 含末尾的 y
        // 选「今天天气怎么」（6 音节，等于前缀数）→ 零头 y 必须留下
        CHECK(partial_cut(in, sp, 6, &cut, &rest));
        CHECK(cut == 18);
        CHECK(rest == "y");                    // 只剩正在打的那个字母
        std::printf("  带零头：选6音节后剩 '%s'（零头保住）\n", rest.c_str());
    }

    // ---- 场景 3：单音节输入带零头 ----
    {
        const std::string in = "nihaoq";       // ni hao + q（半个 qi）
        auto sp = prep(in.c_str());
        CHECK(sp.size() == 2);
        CHECK(partial_cut(in, sp, 1, &cut, &rest));
        CHECK(rest == "haoq");
        CHECK(partial_cut(in, sp, 2, &cut, &rest));
        CHECK(rest == "q");
    }

    // ---- 场景 4：非法输入 ----
    {
        const std::string in = "qqq";
        auto sp = prep(in.c_str());
        CHECK(sp.empty());
        CHECK(!partial_cut(in, sp, 1, &cut, &rest));
        // consume = 0 / 超出范围
        auto sp2 = prep("nihao");
        CHECK(!partial_cut("nihao", sp2, 0, &cut, &rest));
        CHECK(!partial_cut("nihao", sp2, 99, &cut, &rest));
        // 空串
        CHECK(!partial_cut("", sp2, 1, &cut, &rest));
    }
}

int main() {
    test_valid();
    test_invalid();
    test_segment();
    test_segment_tolerant();
    test_partial_cut();
    test_fuzzy();
    std::printf("\n%d 项检查, %d 项失败\n", g_check, g_fail);
    return g_fail == 0 ? 0 : 1;
}
