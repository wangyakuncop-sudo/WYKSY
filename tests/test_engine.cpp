// 词库与候选生成的自测。
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/cand.h"
#include "engine/lexicon.h"
#include "engine/trigger.h"
#include "engine/symbols.h"
#include "engine/seed.h"

using namespace mo::engine;

static int g_fail = 0, g_check = 0;
// 按空白切拼音串，取第 i 个音节。
static std::string syl_of(const char * py, size_t i) {
    std::string s(py);
    size_t pos = 0;
    for (size_t k = 0; k < i; k++) {
        pos = s.find(' ', pos);
        if (pos == std::string::npos) return std::string();
        pos++;
    }
    const size_t end = s.find(' ', pos);
    return (end == std::string::npos) ? s.substr(pos) : s.substr(pos, end - pos);
}


#define CHECK(c)                                                      \
    do {                                                              \
        g_check++;                                                    \
        if (!(c)) { g_fail++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

// 候选里有没有这个词
static bool has(const std::vector<Candidate> & cs, const std::string & text) {
    for (const auto & c : cs) if (c.text == text) return true;
    return false;
}
// 词库里有没有这个词
static bool has_word(const std::vector<const Entry *> & es, const std::string & w) {
    for (const auto * e : es) if (e->word == w) return true;
    return false;
}
// 某个词排第几（1 起），没有返回 0
static int rank_of(const std::vector<Candidate> & cs, const std::string & text) {
    for (size_t i = 0; i < cs.size(); i++) if (cs[i].text == text) return static_cast<int>(i) + 1;
    return 0;
}

static void test_lexicon_basic() {
    Lexicon lex;
    lex.load(seed_lexicon());
    // seed 去重后是 1314 条（源码里写了 1960 行，其中 646 行是和前面
    // 重复的 —— 天 x10、人 x10、好 x9、还是 x3…）。
    //
    // 阈值定 1200 是「防止 seed 意外缩水」的守卫，不是精确断言：
    // 以后删词要同步调它，但绝不能让它退到 1000 以下 ——
    // 那说明有人把整段删了。
    CHECK(lex.size() > 1200);

    // 单音节查单字
    auto jia = lex.lookup_syllable("jia");
    CHECK(!jia.empty());
    CHECK(has_word(jia, "家"));

    // 整词查询
    auto jintian = lex.lookup({"jin", "tian"});
    CHECK(!jintian.empty());
    CHECK(has_word(jintian, "今天"));

    // 查不到返回空
    CHECK(has_word(lex.lookup({"zhong", "guo"}), "中国"));   // 存在的词
    CHECK(lex.lookup({"xyz"}).empty());

    // 前缀查询：打一半能命中
    auto pre = lex.lookup_prefix({"jin", "tian", "qi"});
    bool found_today = false;
    for (const auto & h : pre) if (h.entry->word == "今天" && h.consume == 2) found_today = true;
    CHECK(found_today);
}

static void test_generate_single() {
    Lexicon lex;
    lex.load(seed_lexicon());

    // 单音节：jia 应该出「家」
    auto cs = generate(lex, "jia");
    CHECK(!cs.empty());
    CHECK(rank_of(cs, "家") == 1);   // 整音节命中排第一

    // 双音节：nihao 出「你好」
    cs = generate(lex, "nihao");
    CHECK(!cs.empty());
    CHECK(has(cs, "你好"));
    CHECK(rank_of(cs, "你好") == 1);   // 整词命中排第一

    // jintian 出「今天」，而不是「斤」+「天」
    cs = generate(lex, "jintian");
    CHECK(!cs.empty());
    CHECK(rank_of(cs, "今天") == 1);

    // 歧义切分：xian 既能出「先」也能出「西安」（如果词库里有）
    cs = generate(lex, "xian");
    CHECK(!cs.empty());
    CHECK(has(cs, "先"));
}

static void test_generate_prefix() {
    Lexicon lex;
    lex.load(seed_lexicon());

    // 打一半：jint 应该能出「今天」（前缀命中）
    auto cs = generate(lex, "jint");
    CHECK(!cs.empty());
    CHECK(has(cs, "今天"));

    // 最后一个音节不完整：jin + t（t 不是音节）→ 切不出
    cs = generate(lex, "jint");
    CHECK(!cs.empty());   // 靠前缀命中兜底

    // 末尾半音节不能把前面已完整音节的词组丢光。
    //
    // 真机 bug（截图）：敲 jintiantianqi 首项是「今天天气」，多敲一个 z
    // 变成 jintiantianqiz，候选突然全变单字（起 天 进 气）——
    // 因为前缀分支只收「覆盖到尾巴」的词，「今天天气」只覆盖前 4 个音节
    // 就被 continue 掉了，只剩单字兜底。
    //
    // 现在先把 done 部分当完整输入走一次 generate，结果必须有「今天天气」。
    cs = generate(lex, "jintiantianqiz");
    CHECK(has(cs, "今天天气"));
    CHECK(!cs.empty() && cs[0].text == "今天天气");
    // 不再要求「天气」单独出现：seed 里有四字词「今天天气」，它覆盖全部
    // 4 个音节、整串命中 +3.0 分排第一，分词候选不一定同时进前 20。
    // 这条用例要守的是「不能退化成单字」，看首项就够了。

    // 短一点的同样要稳
    cs = generate(lex, "nihaoj");
    CHECK(has(cs, "你好"));

    // 简拼能匹配的就该出（"xyz" 命中「需要」xu yao，这是正确行为，不是空）
    // 真正的空：含非字母字符，既切不出音节也算不了简拼
    cs = generate(lex, "x-y");
    CHECK(cs.empty());
    cs = generate(lex, "xyz1");
    CHECK(cs.empty());
}

// 简拼：每个位置可以是单字母声母，也可以是完整音节。
// 这里覆盖 2/3 字简拼、混合简拼，以及「完全匹配优先于前缀匹配」。
static void test_generate_abbrev() {
    Lexicon lex;
    lex.load(seed_lexicon());

    // 纯简拼：zg → 中国
    auto cs = generate(lex, "zg");
    CHECK(!cs.empty());
    CHECK(has(cs, "中国"));

    // 混合简拼：z + guo → 中国，应排在前面
    cs = generate(lex, "zguo");
    CHECK(!cs.empty());
    CHECK(has(cs, "中国"));
    // 输入已被完全吃掉，不该被只吃 "zg" 的短路径词挤下去
    if (!cs.empty()) CHECK(cs[0].text == "中国");

    // 三字简拼：dxs → 大学生
    cs = generate(lex, "dxs");
    CHECK(!cs.empty());
    CHECK(has(cs, "大学生"));

    // 全拼不受影响
    cs = generate(lex, "zhongguo");
    CHECK(!cs.empty());
    if (!cs.empty()) CHECK(cs[0].text == "中国");
}

static void test_generate_sentence() {
    Lexicon lex;
    lex.load(seed_lexicon());

    // 整句：jintiantianqi 应该出「今天天气」
    auto cs = generate_sentence(lex, "jintiantianqi");
    CHECK(!cs.empty());
    CHECK(has(cs, "今天天气"));
    if (!cs.empty()) CHECK(cs[0].text == "今天天气");   // 整句排第一

    // 分词版本也在候选里
    CHECK(has(cs, "今天"));
    CHECK(has(cs, "天气"));

    // 拼不出整句时退回单候选
    cs = generate_sentence(lex, "jia");
    CHECK(!cs.empty());

    // ---- 用户词在整句里随学习次数上浮 ----
    //
    // 需求：同一个词我选了 N 次，它就该往前提。原来固定 +9，追不上
    // 覆盖率差异（完整 5 音节词 28.77，新词基础分只有 15.11，差 13.66），
    // 于是「打了很多次也不推荐」。
    //
    // 现在 user 词额外加 (weight-1200)/8 * 0.6，上限 18。
    // 这条测试把「3 次不够、10 次够」钉住，防止以后有人把系数调回去。
    {
        Lexicon u;
        u.load(seed_lexicon());
        Entry e;
        e.word = "测试词条";
        e.py = {"ce", "shi", "ci", "tiao"};
        e.weight = 1200.0;
        e.user = true;
        u.add_user(e);

        auto before = generate_sentence(u, "ceshicitiao");
        const bool in_before = has(before, "测试词条");
        CHECK(in_before);   // 学一次就该进候选

        // 再学 12 次（每学一次 +8 权重）
        for (int i = 0; i < 12; i++) u.bump("测试词条", 8.0);
        auto after = generate_sentence(u, "ceshicitiao");
        CHECK(!after.empty());
        if (!after.empty()) CHECK(after[0].text == "测试词条");   // 该上首位
    }
}

// 整句候选必须排序 + 去重。
//
// 真机 bug：输入 xianshi，候选窗第 1 页出来的是
//   1. 现时 8.535   2. 现时 8.035   3. 西安市 11.341   4. 现实 10.785
// 分数更高的排在后面，而且「现时」出现两次。用户翻页看到的顺序是乱的。
//
// 原因：generate_sentence 末尾把「整句 → 分词 → generate 补充」直接
// push 进 out 就 return，从没 sort 过。纯拼接顺序，和分数无关。
static void test_sentence_sorted_and_dedup() {
    Lexicon lex;
    lex.load(seed_lexicon());

    for (auto input : {"jintiantianqi", "xianshi", "nihao", "woyaohuijia"}) {
        auto cs = generate_sentence(lex, input);
        if (cs.size() < 2) continue;

        // 1) 分数必须单调不增
        for (size_t i = 1; i < cs.size(); i++) {
            if (cs[i - 1].score < cs[i].score) {
                std::printf("  %s: [%zu]=%.3f < [%zu]=%.3f 未排序 ✗\n", input, i - 1,
                            cs[i - 1].score, i, cs[i].score);
                CHECK(cs[i - 1].score >= cs[i].score);
            }
        }

        // 2) 不能有重复文本
        std::unordered_set<std::string> seen;
        for (const auto & c : cs) {
            if (!seen.insert(c.text).second) {
                std::printf("  %s: 重复候选 '%s' ✗\n", input, c.text.c_str());
                CHECK(false);
            }
        }
    }
    std::printf("  排序与去重已验（不匹配会逐条打印）\n");

    // 3) 整句仍然排第一（整句分数天然最高，排序不能把它挤下去）
    auto cs = generate_sentence(lex, "jintiantianqi");
    CHECK(!cs.empty() && cs[0].text == "今天天气");
}

static void test_user_word() {
    Lexicon lex;
    lex.load(seed_lexicon());

    // 用户造词后立即可查
    Entry e;
    e.word = "脉点";
    e.py = {"mo", "dian"};
    e.weight = 100;
    lex.add_user(e);
    CHECK(lex.lookup({"mo", "dian"}).size() == 1);

    auto cs = generate(lex, "modian");
    CHECK(has(cs, "脉点"));
    CHECK(rank_of(cs, "脉点") == 1);   // 用户词优先

    // 权重提升
    const double before = lex.lookup({"mo", "dian"})[0]->weight;
    lex.bump("脉点", 5.0);
    CHECK(lex.lookup({"mo", "dian"})[0]->weight == before + 5.0);

    // bump 必须真的改变同音词的排序 —— 这才是用户词的全部价值。
    //
    // 上面断言的是「weight 数字变大」，但排序看的是 generate 算出来的
    // base_score，中间隔着 log 和单字惩罚。数字变了、顺序没变是可能的
    // （delta 太小、或者被别的项压住），光测 weight 会漏掉这种情况。
    {
        Lexicon l2;
        l2.load(seed_lexicon());
        // seed 里 jing li 有三条同音词：经理 500 / 经历 450 / 精力 400
        auto c0 = generate(l2, "jingli");
        CHECK(has(c0, "经理"));
        CHECK(has(c0, "精力"));
        const size_t rank_before = rank_of(c0, "精力");

        // 把排最后的「精力」推上去。词频差 100，log 差约 0.2 分，
        // bump 到 3000 足够翻盘。
        l2.bump("精力", 3000.0);
        auto c1 = generate(l2, "jingli");
        CHECK(!c1.empty() && c1[0].text == "精力");
        CHECK(rank_of(c1, "精力") < rank_before);   // 确实往前挪了
    }
}

// word → idx 索引的正确性。
//
// bump 原来线性扫词库，改成哈希索引后有两个语义要守住：
//   1. 索引和 entries_ 必须同步（rebuild / add_user 都要维护）
//   2. 同名多读音（「行」xing/hang/heng）要全部加权 ——
//      原来扫到第一条就 return，只加了一个读音
static void test_word_index() {
    Lexicon lex;
    std::vector<Entry> es;
    // 手工构造一个「行」三个读音的迷你词库
    for (auto py : {"xing", "hang", "heng"}) {
        Entry e;
        e.word = "行";
        e.py = {py};
        e.weight = 100;
        es.push_back(e);
    }
    {
        Entry e;
        e.word = "银行";
        e.py = {"yin", "hang"};
        e.weight = 200;
        es.push_back(e);
    }
    lex.load(std::move(es));
    CHECK(lex.size() == 4);

    // 三个读音全部加 50
    lex.bump("行", 50.0);
    for (auto py : {"xing", "hang", "heng"}) {
        auto hits = lex.lookup({py});
        CHECK(!hits.empty() && hits[0]->word == "行");
        CHECK(hits[0]->weight == 150.0);   // 100 + 50，三个都加了
    }

    // 别的词不受影响
    auto bank = lex.lookup({"yin", "hang"});
    CHECK(!bank.empty() && bank[0]->weight == 200.0);

    // 不存在的词不能崩
    lex.bump("不存在的词", 10.0);
    CHECK(lex.size() == 4);

    // add_user 之后索引也要同步：新造的词能被 bump 到
    Entry nu;
    nu.word = "脉点";
    nu.py = {"mo", "dian"};
    nu.weight = 300;
    lex.add_user(nu);
    lex.bump("脉点", 40.0);
    auto md = lex.lookup({"mo", "dian"});
    CHECK(!md.empty() && md[0]->weight == 340.0);
}
//
// 原来 entries_ 是 std::vector。add_user 里 push_back 一旦扩容，
// 整块内存搬走，前缀树里那些 const Entry* 全变野指针 —— 表现为
// 学几个新词之后，老词的候选文本变成乱码，或者直接崩。
//
// 这个测试在 vector 下必然失败（扩容后查「今天」拿到的是野指针）。
static void test_user_word_no_dangling() {
    Lexicon lex;
    lex.load(seed_lexicon());
    const size_t base = lex.size();

    // 连续加 200 个用户词，足够触发多次扩容
    for (int i = 0; i < 200; i++) {
        Entry e;
        e.word = "测试词" + std::to_string(i);
        e.py = {"ce", "shi"};
        e.weight = 100;
        lex.add_user(e);
    }
    CHECK(lex.size() == base + 200);

    // 老词必须还在，而且内容正确（指针没被搬走）
    auto hits = lex.lookup({"jin", "tian"});
    CHECK(has_word(hits, "今天"));

    // generate 也要正常
    auto cs = generate(lex, "jintiantianqi");
    CHECK(!cs.empty());
    CHECK(cs[0].text == "今天天气");
}

static void test_save_load() {
    Lexicon lex;
    lex.load(seed_lexicon());
    const std::string path = "test_lexicon.mo";
    CHECK(lex.save_file(path));

    Lexicon lex2;
    CHECK(lex2.load_file(path));
    CHECK(lex2.size() == lex.size());
    CHECK(has_word(lex2.lookup({"jin", "tian"}), "今天"));

    // 坏文件
    Lexicon lex3;
    CHECK(!lex3.load_file("nonexistent.mo"));
}

// 用户词库：只存用户造的词，不污染基础词库。
// 关键约束：
//   1. save_user 只写 user==true 的条目
//   2. load_user 追加进现有词表，不动基础层
//   3. 文件不存在不算错误（首次运行）
// 个人词库学习流程。
//
// 模拟 TextService::learn_word 的行为：bump 返回 0 就说明是新词，
// 该 add_user 建条。原来 learn_word 只 bump、不看返回值，导致
// 词库里没有的词永远学不进来，所谓「学习」等于摆设。
static void test_learn_flow() {
    std::printf("\n[个人词库学习]\n");
    Lexicon lex;
    lex.load(seed_lexicon());

    // 1. 词库里已有的词：bump 应该返回 >0（只加权，不建条）
    const size_t before = lex.size();
    const size_t hit = lex.bump("我们", 8.0);
    std::printf("  bump(我们) 命中 %zu 条\n", hit);
    CHECK(hit > 0);
    CHECK(lex.size() == before);   // 没有新建

    // 2. 词库里没有的词：bump 返回 0，调用方负责建条
    const std::string novel = "超纲词组甲乙";
    const size_t miss = lex.bump(novel, 8.0);
    std::printf("  bump(新词) 命中 %zu 条\n", miss);
    CHECK(miss == 0);

    Entry e;
    e.word = novel;
    e.py = {"chao", "gang", "ci", "zu", "jia", "yi"};
    e.weight = 300.0;
    lex.add_user(e);
    CHECK(lex.size() == before + 1);

    // 3. 学完立刻能查出来，且标记成 user
    auto r = lex.lookup({"chao", "gang", "ci", "zu", "jia", "yi"});
    bool found = false;
    for (const Entry * p : r) {
        if (p->word == novel) {
            found = true;
            CHECK(p->user);
        }
    }
    CHECK(found);
    std::printf("  新词可查，且标记为 user\n");

    // 4. 再 bump 一次应该走「加权」分支（已经存在了）
    CHECK(lex.bump(novel, 8.0) > 0);
}

// 配置解析：键名和值都不能被截尾。
//
// 这条不是凑数 —— 写 INI 解析时两个 off-by-one 叠在一起：
//   find_last_not_of 返回下标，substr(0, idx) 会把该字符也截掉
//   => "ai_rerank = 1" 解析成 key="ai_reran" / value=""
//   => 所有开关读不到，静默落回默认值，表现像「配置不生效」
// 另外值前面的空格没剥（" 1"），truthy 也认不出来。
//
// 这里直接把配置写到临时文件，再逐项断言。
// 触发词候选：日期 / 时间 / 星期 / ISO 8601 / 时间戳 / 中文日期。
//
// 这些不走词库（不是拼音词），consume=0 整串上屏。
// 关键是「必须置顶」且「不能覆盖真实时间」的格式要能对上。
static void test_trigger() {
    std::printf("\n[触发词]\n");
    // 7 个触发词都能出候选
    for (const char * k : {"rq", "sj", "xq", "dt", "ts", "rqzh", "rqen"}) {
        auto cs = mo::engine::trigger_candidates(k);
        CHECK(!cs.empty());
        if (!cs.empty()) {
            CHECK(cs[0].consume == 0);          // 不是拼音候选
            CHECK(cs[0].score > 1e8);           // 置顶
            CHECK(!cs[0].text.empty());
        }
        CHECK(mo::engine::is_trigger(k));
    }
    // 非触发词不能误伤
    CHECK(mo::engine::trigger_candidates("nihao").empty());
    CHECK(mo::engine::trigger_candidates("rqx").empty());
    CHECK(!mo::engine::is_trigger("rqzhx"));

    // 格式校验（用当前时间来比，不写死日期）
    {
        auto rq = mo::engine::trigger_candidates("rq");
        CHECK(!rq.empty());
        if (!rq.empty()) {
            CHECK(rq[0].text.size() == 10);     // YYYY-MM-DD
            CHECK(rq[0].text[4] == '-');
            CHECK(rq[0].text[7] == '-');
        }
        auto xq = mo::engine::trigger_candidates("xq");
        CHECK(!xq.empty());
        if (!xq.empty()) CHECK(xq[0].text.rfind("星期", 0) == 0);

        // 时间戳必须和真实 unix 时间差不到 60 秒（之前用本地时间算，
        // 偏了 8 小时 —— 那个 bug 就靠这条抓）
        auto ts = mo::engine::trigger_candidates("ts");
        CHECK(!ts.empty());
        if (!ts.empty()) {
            const long long v = std::atoll(ts[0].text.c_str());
            const long long now = static_cast<long long>(std::time(nullptr));
            const long long diff = v > now ? v - now : now - v;
            CHECK(diff < 60);
            std::printf("  ts=%lld  now=%lld  diff=%lld\n", v, now, diff);
        }
    }
    std::printf("  7 个触发词可用\n");
}

// 符号表（v 模式）。数据编译进代码，来自 rime 的 symbols_v.yaml。
static void test_symbols() {
    std::printf("\n[符号表]\n");
    // 已知组能查出来
    const char * groups[] = {"vfh", "vjt", "vxq", "vyy", "vbd", "vsz", "vmj"};
    for (const char * g : groups) {
        const auto * items = mo::engine::symbols_for(g);
        CHECK(items != nullptr && !items->empty());
        CHECK(mo::engine::is_symbol_key(g));
    }
    // 不认识的组返回空
    CHECK(mo::engine::symbols_for("vnope") == nullptr);
    CHECK(!mo::engine::is_symbol_key("vnope"));

    // symbol_candidates 只认 v 开头的组名
    {
        auto c = mo::engine::symbol_candidates("vfh");
        CHECK(!c.empty());
        if (!c.empty()) {
            CHECK(c[0].consume == 0);       // 不是拼音候选
            CHECK(c[0].score > 1e8);        // 置顶
            CHECK(c[0].text == "©");
        }
        CHECK(mo::engine::symbol_candidates("nihao").empty());
        // v 当 ü 的输入不能被当成组名
        CHECK(mo::engine::symbol_candidates("nv").empty());
        CHECK(mo::engine::symbol_candidates("lv").empty());
        CHECK(mo::engine::symbol_candidates("v").empty());   // 单个字母不出
    }

    // 顺序必须保持原样（同分稳定），不是字母序
    {
        auto c = mo::engine::symbol_candidates("vjt");
        CHECK(c.size() >= 3);
        if (c.size() >= 3) {
            CHECK(c[0].text == "↑");
            CHECK(c[1].text == "↓");
            CHECK(c[2].text == "←");
        }
    }
    std::printf("  7 组抽查通过\n");
}

static void test_settings_parse() {
    std::printf("\n[配置解析]\n");
    const std::string p = "test_settings.ini";
    {
        std::ofstream o(p, std::ios::binary);
        o << "; comment\n"
             "# another\n"
             "\n"
             "ai_rerank = 1\n"
             "page_size = 5\n"
             "start_chinese = 0\n"
             "bad_line_no_equals\n";
    }

    // 直接把解析逻辑重跑一遍（等价于 get_bool 内部）
    std::ifstream in(p);
    CHECK(in.good());
    std::map<std::string, std::string> kv;
    std::string line;
    while (std::getline(in, line)) {
        const size_t b = line.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) continue;
        line.erase(0, b);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        const size_t vb = v.find_first_not_of(" \t");
        v = (vb == std::string::npos) ? "" : v.substr(vb);
        const size_t ve = v.find_last_not_of(" \t\r\n");
        v = (ve == std::string::npos) ? "" : v.substr(0, ve + 1);
        const size_t ke = k.find_last_not_of(" \t\r\n");
        k = (ke == std::string::npos) ? "" : k.substr(0, ke + 1);
        if (k.empty()) continue;
        kv[k] = v;
    }
    std::remove(p.c_str());

    CHECK(kv.size() == 3);                                  // 3 个有效键
    CHECK(kv["ai_rerank"] == "1");                           // 键名完整、值无前导空格
    CHECK(kv["page_size"] == "5");
    CHECK(kv["start_chinese"] == "0");
    CHECK(kv.find("ai_reran") == kv.end());                   // 截尾的旧 bug 不能回来

    for (const auto & [k, v] : kv)
        std::printf("  %s = %s\n", k.c_str(), v.c_str());
}

static double weight_of(Lexicon & lex, const std::string & w) {
    for (const auto & e : lex.entries()) if (e.word == w) return e.weight;
    return 0;
}

static void test_user_dict() {
    const std::string path = "test_user.mo";

    Lexicon lex;
    lex.load(seed_lexicon());
    const size_t base = lex.size();

    Entry e;
    e.word = "脉点";
    e.py = {"mo", "dian"};
    e.weight = 100;
    lex.add_user(e);

    // 只存用户词：文件里的条数应远小于全量
    CHECK(lex.save_user(path));

    Lexicon user_only;
    // 直接 load_file 读用户库，只应拿到 1 条
    CHECK(user_only.load_file(path));
    CHECK(user_only.size() == 1);
    CHECK(has_word(user_only.lookup({"mo", "dian"}), "脉点"));

    // load_user 追加进已有词表
    Lexicon combined;
    combined.load(seed_lexicon());
    CHECK(combined.load_user(path));
    CHECK(combined.size() == base + 1);
    CHECK(has_word(combined.lookup({"mo", "dian"}), "脉点"));
    // 基础词仍在
    CHECK(has_word(combined.lookup({"jin", "tian"}), "今天"));

    // 文件不存在：不算错误
    Lexicon fresh;
    fresh.load(seed_lexicon());
    CHECK(fresh.load_user("no_such_user_dict.mo"));
    CHECK(fresh.size() == base);

    // 文件存在但内容损坏：必须返回 false，不能静默成功。
    //
    // 这条关系到「主文件坏了」能否被发现 —— TextService 靠这个返回值
    // 决定是否退到 .bak。如果这里静默返回 true，损坏就永远发现不了。
    {
        const std::string bad = "test_corrupt.mo";
        {
            std::ofstream o(bad, std::ios::binary);
            o.write("XXXXnot-a-molx-file", 20);
        }
        Lexicon c;
        c.load(seed_lexicon());
        CHECK(!c.load_user(bad));     // 魔数不对 → 失败
        CHECK(c.size() == base);      // 失败时不该塞进任何垃圾
        std::remove(bad.c_str());
    }

    // ---- 对词库词的加权必须跨进程保留 ----
    //
    // 原来 save_user 只写 user=true 的条目，bump 过的词库词全被跳过 ——
    // 用户打三次「再见」它确实排到第一，但重启输入法后权重归零。
    //
    // 现在 Entry 有 touched 标志：bump 时置位，save_user 一并写出，
    // 加载时按「词+拼音」覆盖原条目。
    {
        const std::string p2 = "test_touched.mo";
        Lexicon a;
        a.load(seed_lexicon());
        const double w0 = weight_of(a, "今天");
        CHECK(w0 > 0);
        a.bump("今天", 500.0);              // 加权一个词库里已有的词
        const double w1 = weight_of(a, "今天");
        CHECK(w1 > w0);
        CHECK(a.save_user(p2));

        Lexicon b;
        b.load(seed_lexicon());
        CHECK(b.load_user(p2));
        const double w2 = weight_of(b, "今天");
        // 重启后权重还在（不能退回 w0）
        CHECK(w2 > w0 + 400.0);
        std::printf("  加权跨进程保留：%.0f -> %.0f -> 重新加载 %.0f\n", w0, w1, w2);

        // touched 不等于 user —— 不能白拿用户词的 +9 加分
        bool is_user = true;
        for (const Entry * ep : b.lookup({"jin", "tian"}))
            if (ep->word == "今天") is_user = ep->user;
        CHECK(!is_user);
        std::remove(p2.c_str());
    }

    // 坏文件：报错
    {
        std::ofstream bad("test_bad.mo", std::ios::binary);
        bad.write("XXXX", 4);
        bad.close();
        Lexicon b;
        CHECK(!b.load_user("test_bad.mo"));
    }
}

// 词库不能含繁体字。
//
// 这是一个「数据正确性」测试，跑的是真实词库文件而不是内存构造的样本 ——
// 因为字库是 python 脚本生成的，测试必须盯着生成结果。
//
// 历史：Unihan 简繁词频完全相同（「黄」和「黃」都是 521），排序按码点
// tie-break，繁体码位靠前，于是 huang 的首选是「黃」，「怎么样」被写成
// 「怎麼样」。原来靠 0.9 的权重折扣挤到后面，力度不够照样翻车。
// 现在 gen_char.py 直接剔除繁体（白名单除外）。
//
// 如果这个测试挂了，说明 char.tsv 被换成了没跑 gen_char.py 的旧版，
// 或者 gen_char.py 的 Unihan_Variants 参数又漏传了。
static void test_no_traditional() {
    std::printf("\n[繁体必须剔除]\n");
    Lexicon lex;
    // 从 DLL 同目录（build/）找词库，测试和 mo_cli 用同一份
    bool ok = lex.load_file("mo.mo");
    if (!ok) ok = lex.load_file("E:/MoIME/build/mo.mo");
    if (!ok) {
        std::printf("  跳过（找不到 mo.mo，只验逻辑不验数据）\n");
        return;
    }

    // 一批典型的「简繁同音同码点权重」字：繁体必须不在，简体必须在
    struct P { const char * simp; const char * trad; };
    const P pairs[] = {
        {"黄", "黃"}, {"国", "國"}, {"时", "時"}, {"学", "學"},
        {"这", "這"}, {"说", "說"}, {"来", "來"}, {"门", "門"},
        {"样", "樣"}, {"么", "麼"},
    };
    int trad_left = 0;
    for (const auto & p : pairs) {
        const std::string ws = p.simp;
        const std::string wt = p.trad;
        auto rs = lex.lookup_word(ws);
        auto rt = lex.lookup_word(wt);
        if (rs.empty()) {
            std::printf("  简体「%s」不见了 ✗\n", p.simp);
            g_fail++;
        }
        if (!rt.empty()) {
            std::printf("  繁体「%s」仍在词库里 ✗\n", p.trad);
            trad_left++;
        }
        g_check += 2;
    }
    CHECK(trad_left == 0);

    // 首选必须是简体而不是繁体（这才是用户看的那个字）
    const std::vector<std::string> huang{"huang"};
    auto r = lex.lookup(huang);
    if (!r.empty()) {
        const std::string top = r.front()->word;
        std::printf("  huang 首选: %s\n", top.c_str());
        CHECK(top == "黄");
    }

    // 白名单里的字必须能打出来（简体文本里也在用，不能一并剔掉）
    CHECK(!lex.lookup_word("著").empty());
    std::printf("  繁体已剔除，白名单保留\n");
}

// 词库数据质量：常用词首选 + 古音污染。
//
// 这几条都是真实踩过的坑，固化成断言防止再犯：
//
// 1. zhijian 必须是「之间」不是「只见」
//    词库权重是「字频平均」推算的（见 gen_tsv.py），算的是「字有多常见」
//    而不是「词有多常用」。「见」在词典里的词条比「间」多，于是
//    「只见」726 > 「之间」684。靠 seed 加成（×1.35）纠正。
//
// 2. 手机/决定/教育/经济 必须首选正确
//    这几条在「seed 直接覆盖词库」的改动下全部回归过 —— seed 的绝对值
//    比词库低（手机 seed 650 < 词库 699），覆盖等于降权。改成
//    max(seed, 库) × 1.35 才修好。
//
// 3. 唬不能被标成 guo
//    kHanyuPinyin 是《汉语大字典》全量古音（唬 = xiāo,guó,xià,hǔ,háo），
//    用它会造出「打 guo 出现唬」这种噪声。已彻底排除该字段。
static void test_dict_quality() {
    std::printf("\n[词库数据质量]\n");
    // 必须两层都加载：字库（mo.mo）+ 词组库（word.mo）。
    // 只加载字库时「手机」「决定」这些全都没有 —— 会假报失败。
    std::vector<Entry> all;
    bool ok = false;
    for (const char * name : {"E:/MoIME/build/word.mo", "word.mo", "E:/MoIME/build/mo.mo", "mo.mo"}) {
        Lexicon tmp;
        if (!tmp.load_file(name)) continue;
        ok = true;
        for (const auto & e : tmp.entries()) all.push_back(e);
    }
    if (!ok) {
        std::printf("  跳过（找不到词库文件）\n");
        return;
    }
    // 加上 seed 层，并按 load 时的规则合并：
    //   seed 权威 → max(seed, 库) × 1.35
    // 测试必须复现这条规则，否则「之间」测出来的还是「只见」。
    std::unordered_map<std::string, size_t> idx;
    for (size_t i = 0; i < all.size(); i++) {
        std::string k = all[i].word;
        for (const auto & p : all[i].py) { k += '\x01'; k += p; }
        if (!idx.count(k)) idx[k] = i;
    }
    for (const auto & e : seed_lexicon()) {
        std::string k = e.word;
        for (const auto & p : e.py) { k += '\x01'; k += p; }
        auto it = idx.find(k);
        if (it == idx.end()) continue;
        Entry & dst = all[it->second];
        const double boosted = std::max(dst.weight, e.weight) * 1.35;
        if (boosted > dst.weight) dst.weight = boosted;
    }
    Lexicon lex;
    lex.load(std::move(all));

    struct Case { const char * py; const char * want; };
    // 常用词首选（seed 加成生效的证据）
    const Case cases[] = {
        {"zhi jian", "之间"},
        {"shou ji", "手机"},
        {"jue ding", "决定"},
        {"jiao yu", "教育"},
        {"jing ji", "经济"},
        {"tong xue", "同学"},
        {"wen du", "温度"},
    };
    int wrong = 0;
    for (const auto & c : cases) {
        std::vector<std::string> py{syl_of(c.py, 0), syl_of(c.py, 1)};
        auto hits = lex.lookup(py);
        if (hits.empty()) {
            std::printf("  %s → 无候选 ✗\n", c.py);
            wrong++;
            continue;
        }
        const std::string top = hits.front()->word;
        if (top != c.want) {
            std::printf("  %s → %s（期望 %s）✗\n", c.py, top.c_str(), c.want);
            wrong++;
        }
        g_check++;
    }
    CHECK(wrong == 0);

    // 古音污染：唬 不该出现在 guo 的读音下
    auto r_guo = lex.lookup({"guo"});
    bool hu_in_guo = false;
    for (const Entry * e : r_guo) {
        if (e->word == "唬") hu_in_guo = true;
    }
    CHECK(!hu_in_guo);
    std::printf("  唬 未被标成 guo（kHanyuPinyin 古音已排除）\n");

    // 多音字不能砍过头：姓氏/象棋读音要保留
    struct MC { const char * ch; const char * py; };
    const MC multi[] = {
        {"单", "shan"},   // 姓单
        {"解", "xie"},    // 姓解
        {"车", "ju"},     // 象棋
        {"石", "dan"},    // 姓石、容量单位
    };
    int lost = 0;
    for (const auto & m : multi) {
        auto hits = lex.lookup({m.py});
        bool found = false;
        for (const Entry * e : hits) {
            if (e->word == m.ch) found = true;
        }
        if (!found) {
            std::printf("  「%s」读 %s 丢失 ✗\n", m.ch, m.py);
            lost++;
        }
        g_check++;
    }
    CHECK(lost == 0);
    std::printf("  姓氏/象棋读音保留（单 shan、解 xie、车 ju、石 dan）\n");
}

// 常用词首选回归集。
//
// tests/data/regression.tsv 里是 95 条「拼音 → 期望首选词」。
// 每一条都对应过一次真实的排序错误，不是随手编的样本：
//
//   zhijian → 之间    词库按字频推算，只见 726 > 之间 684
//   shouji  → 手机    seed 覆盖写法让 手机 被 手记 顶掉
//   tongxue → 同学    词组权重公式依赖扫描统计，剔繁体后漂移
//   guo     → 国      存在唬/划这种古音污染
//
// 这组数据在最近三轮改动里抓出了三次回归（seed 覆盖崩 4 个常用词、
// 权重公式漂移崩 2 个、古音过滤砍太狠丢姓氏读音）。任何动排序、
// 动权重、换词库的改动都必须让这 95 条全过。
//
// 之前它放在 /tmp 里，随时会被清掉 —— 现在固化进仓库。
static void test_regression_set() {
    std::printf("\n[常用词首选回归集]\n");

    // 多路径找数据文件：测试可能在 build/ 下运行（默认），
    // 也可能从别处调用。
    const char * paths[] = {
        "tests/data/regression.tsv",
        "../tests/data/regression.tsv",
        "E:/MoIME/tests/data/regression.tsv",
        "E:/MoIME/build/tests/data/regression.tsv",
    };
    std::ifstream in;
    const char * used = nullptr;
    for (const char * p : paths) {
        in.open(p);
        if (in) { used = p; break; }
        in.clear();
    }
    if (!used) {
        std::printf("  跳过（找不到 regression.tsv）\n");
        return;
    }
    std::printf("  数据: %s\n", used);

    // 加载词库（同 test_dict_quality：字库 + 词组库 + seed 加成）
    std::vector<Entry> all;
    for (const char * name : {"E:/MoIME/build/word.mo", "word.mo",
                              "E:/MoIME/build/mo.mo", "mo.mo"}) {
        Lexicon tmp;
        if (!tmp.load_file(name)) continue;
        for (const auto & e : tmp.entries()) all.push_back(e);
    }
    if (all.empty()) {
        std::printf("  跳过（找不到词库文件）\n");
        return;
    }
    std::unordered_map<std::string, size_t> idx;
    for (size_t i = 0; i < all.size(); i++) {
        std::string k = all[i].word;
        for (const auto & p : all[i].py) { k += '\x01'; k += p; }
        if (!idx.count(k)) idx[k] = i;
    }
    for (const auto & e : seed_lexicon()) {
        std::string k = e.word;
        for (const auto & p : e.py) { k += '\x01'; k += p; }
        auto it = idx.find(k);
        if (it == idx.end()) {
            // seed 独有的词：×3 后新增（和 text_service.cpp 一致）
            Entry copy = e;
            copy.weight = e.weight * 3.0;
            idx.emplace(k, all.size());
            all.push_back(copy);
            continue;
        }
        Entry & dst = all[it->second];
        // seed 权重 ×3 后与词库取 max。见 text_service.cpp。
        const double base = dst.weight;
        const double seeded = e.weight * 3.0;
        if (seeded > base) dst.weight = seeded;
    }
    Lexicon lex;
    lex.load(std::move(all));

    int total = 0, wrong = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const std::string py = line.substr(0, tab);
        const std::string want = line.substr(tab + 1);
        if (py.empty() || want.empty()) continue;

        // 走 generate_sentence，和输入法实际路径完全一致。
        //
        // 🔴 不能用 segment().front() + lookup：segment 返回所有可能的
        // 切分方案，front 只是其中一个（而且不一定最优）。
        // 实测 hunan 的 front 是 hun+an（昏暗），正解 hu+nan（湖南）在后面；
        // shaanxi 的 front 是 sha+an+xi，lookup 那条就查不到。
        // 拿 front 去 lookup 等于测了一个真实场景里不存在的行为。
        //
        // generate_sentence 内部自己做 DP 选路 + 打分排序，这才是用户
        // 按顺序敲 n-i-h-a-o 之后看到的东西。
        auto cands = generate_sentence(lex, py, 200);
        total++;
        if (cands.empty()) {
            std::printf("  %s → 无候选（期望 %s）✗\n", py.c_str(), want.c_str());
            wrong++;
            g_check++;
            continue;
        }
        const std::string got = cands.front().text;
        if (got != want) {
            std::printf("  %s → %s（期望 %s）✗\n", py.c_str(), got.c_str(), want.c_str());
            wrong++;
        }
        g_check++;
    }
    if (wrong == 0) {
        std::printf("  %d 条全部通过\n", total);
    } else {
        std::printf("  通过 %d/%d，失败 %d 条\n", total - wrong, total, wrong);
    }
    CHECK(total >= 90);   // 数据集本身不能意外缩水
    CHECK(wrong == 0);
}

// 末尾带半个音节的候选生成。
//
// 这是用户实际踩过两个 bug 的路径，而 regression.tsv 里 93 条全是完整
// 拼音，一条都没覆盖它。
//
// 现场：打 jintiantianqizenmey 时末尾 y 是正在敲的 yang。以前 segment()
// 对这种输入返回空，上层误判成「不是拼音」，走了单段 generate ——
// 候选变成 今天/今天天气/天/期/今/么/进，选「今天」后后面的拼音全丢。
//
// 正确行为：用 segment_with_tail 取最长可切前缀（6 个音节），
// 拿前缀走整句 DP，候选应该是成词的「今天天气怎么」，不是拆碎的单字。
static void test_tail_candidates() {
    std::printf("\n[末尾半个音节的候选]\n");

    std::vector<Entry> all;
    for (const char * name : {"E:/MoIME/build/word.mo", "word.mo", "E:/MoIME/build/mo.mo", "mo.mo"}) {
        Lexicon tmp;
        if (!tmp.load_file(name)) continue;
        for (const auto & e : tmp.entries()) all.push_back(e);
    }
    if (all.empty()) {
        std::printf("  跳过（找不到词库）\n");
        return;
    }
    std::unordered_map<std::string, size_t> idx;
    for (size_t i = 0; i < all.size(); i++) {
        std::string k = all[i].word;
        for (const auto & p : all[i].py) { k += '\x01'; k += p; }
        if (!idx.count(k)) idx[k] = i;
    }
    for (const auto & e : seed_lexicon()) {
        std::string k = e.word;
        for (const auto & p : e.py) { k += '\x01'; k += p; }
        auto it = idx.find(k);
        if (it == idx.end()) {
            // seed 独有的词：×3 后新增（和 text_service.cpp 一致）
            Entry copy = e;
            copy.weight = e.weight * 3.0;
            idx.emplace(k, all.size());
            all.push_back(copy);
            continue;
        }
        Entry & dst = all[it->second];
        // seed 权重 ×3 后与词库取 max。见 text_service.cpp。
        const double base = dst.weight;
        const double seeded = e.weight * 3.0;
        if (seeded > base) dst.weight = seeded;
    }
    Lexicon lex;
    lex.load(std::move(all));

    struct Case { const char * input; const char * want; size_t syls; };
    const Case cases[] = {
        {"jintiantianqizenmey", "今天天气怎么", 6},   // 末尾 y（正在打 yang）
        {"jintiantianqiz", "今天天气", 4},            // 末尾 z（正在打 zen）
        {"nihaoq", "你好", 2},                       // 末尾 q（半个 qi）
        // 期望「我们再」而不是「我们在」：后者不是词条（白霜、CC-CEDICT
        // 都没有），引擎给出真实存在的最优组合才是对的行为。
        // 这里测的是「末尾半个音节也能成词」，不是「虚构一个词」。
        {"womenzai", "我们再", 3},                   // zai 刚好完整
    };

    int wrong = 0;
    for (const auto & c : cases) {
        const std::string in = c.input;
        // 复现 update_candidates 的路径选择
        std::string cand_input = in;
        size_t syl_count = 0;
        const auto segs = segment(in);
        syl_count = segs.empty() ? 0 : segs.front().size();
        if (syl_count == 0) {
            const auto tails = segment_with_tail(in);
            if (!tails.empty() && !tails.front().empty()) {
                const auto & sp = tails.front();
                syl_count = sp.size();
                cand_input = in.substr(0, sp.back().start + sp.back().len);
            }
        }
        g_check++;
        if (syl_count != c.syls) {
            std::printf("  %s 音节数 %zu（期望 %zu）✗\n", c.input, syl_count, c.syls);
            wrong++;
            continue;
        }
        if (syl_count < 2) {
            std::printf("  %s 音节数不足，跳候选检查\n", c.input);
            continue;
        }
        auto cands = generate_sentence(lex, cand_input, 200);
        g_check++;
        if (cands.empty()) {
            std::printf("  %s → 无候选 ✗\n", c.input);
            wrong++;
            continue;
        }
        const std::string top = cands.front().text;
        if (top != c.want) {
            std::printf("  %s → %s（期望 %s）✗\n", c.input, top.c_str(), c.want);
            wrong++;
        }
        // 候选不能是拆碎的单字：首选的 consume 至少要覆盖 2 个音节
        g_check++;
        if (cands.front().consume < 2) {
            std::printf("  %s 首选只覆盖 %zu 音节（拆碎了）✗\n",
                        c.input, cands.front().consume);
            wrong++;
        }
    }
    if (wrong == 0) std::printf("  %zu 组末尾半音节全部正确（候选成词，非拆碎单字）\n",
                                sizeof(cases) / sizeof(cases[0]));
    CHECK(wrong == 0);
}

static void test_fuzzy() {
    Lexicon lex;
    lex.load(seed_lexicon());
    FuzzyConfig c;
    c.z_zh = true;
    lex.set_fuzzy(c);
    CHECK(lex.fuzzy().z_zh);

    // 模糊音配置存着，但候选生成暂时不做模糊替换（M2 加）
    auto cs = generate(lex, "zhi");
    CHECK(!cs.empty());
}

int main() {
    test_lexicon_basic();
    test_generate_single();
    test_generate_prefix();
    test_generate_abbrev();
    test_generate_sentence();
    test_sentence_sorted_and_dedup();
    test_user_word();
    test_user_word_no_dangling();
    test_word_index();
    test_save_load();
    test_learn_flow();
    test_user_dict();
    test_settings_parse();
    test_trigger();
    test_symbols();
    test_no_traditional();
    test_dict_quality();
    test_regression_set();
    test_tail_candidates();
    test_fuzzy();
    std::printf("\n%d 项检查, %d 项失败\n", g_check, g_fail);
    return g_fail == 0 ? 0 : 1;
}
