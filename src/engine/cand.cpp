#include "engine/cand.h"
#include <cstdlib>
#include <cstdio>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <string>
#include <unordered_set>

namespace mo::engine {

namespace {

// 把切分结果转成音节字符串序列
std::vector<std::string> syllables_of(const std::vector<Span> & seg) {
    std::vector<std::string> out;
    out.reserve(seg.size());
    for (const auto & s : seg) out.push_back(s.syl.text);
    return out;
}

// 预编辑串：音节之间加空格，撇号保留
std::string preedit_of(const std::vector<Span> & seg, size_t from, size_t count) {
    std::string out;
    for (size_t i = from; i < from + count && i < seg.size(); i++) {
        if (!out.empty()) out += ' ';
        out += seg[i].syl.text;
    }
    return out;
}

// 单个词的基础分：权重取对数（防止高频词碾压一切），长度给奖励。
// len==1 的单字要额外扣分：整句搜索是累加的，两个单字各拿一份长度奖励，
// 会比一个双字词总分高（"天"+"家" 13.6 > "天气" 7.95），把整句拆碎。
// 整句 DP 专用评分：长词优先。
//
// 不能和 generate() 共用 base_score —— 两者要求正好相反：
//   generate（单段）：用户敲 "jiao" 就该出「叫」，单字不能重罚，
//                     否则「骥骜」这种拆 ${ji}+ao 的生僻词会顶掉它。
//   generate_sentence：句子要成词，必须优先长词，否则
//                     qingwenzhelishinali 会切成「情 问 这 里 是 那 里」。
//
// 共用一套分数时，两者只能二选一 —— 之前把单字罚到 -12 让整句对了，
// 单段就崩了（jiao → 骥骜）。这里给整句单独一份。
double sentence_score(const Entry & e, size_t consume) {
    double s = std::log(1.0 + e.weight);

    // 音节数线性奖励。
    //
    // 不要用平方：4 音节词会拿到 16×1.5=24 的巨额奖励，
    // seed 里的四字词「今天天气」(500) 就会一次整词命中，DP 不再切分，
    // 分词候选「今天」「天气」全都消失（自测 [jintiantianqi] 就是这么挂的）。
    const double c = static_cast<double>(consume);
    s += c * 2.2;

    // 用户词优先 —— 和 base_score 里同一个理由。
    //
    // 原来 +2.0，不够：词库词组权重能到 160 万（log 后 14.29），
    // 个人词库新学的词权重 1200 只有 7.09，差 7 分加 2 分还是排在后面。
    // 实测「我们之间」学完仍排第 3（14.891 对 16.692）。
    //
    // 整句路径的分数尺度更大（音节奖励 2.2/音节），所以 +9 在 4 音节词
    // 上是 7.09 + 8.8 + 9 = 24.9，能压过「我们只见」的 16.69 + 8.8。
    // 优先级是对的：用户明确上屏过一次的词，比语料库统计出来的搭配更该优先。
    // 用户词加分：随学习次数增长，而不是固定值。
    //
    // 原来固定 +9。实测「输入测试词」（词库无此词，学进来的）基础分
    // 15.11，而完整覆盖 5 音节的「输入测试次」是 28.77 —— **差 13.66，
    // +9 追不上**。用户反复选中自己的词 2000 次也没用，因为
    // log(1+weight) 从 7.09 涨到 9.75 只多 2.66 分。
    //
    // 需求很朴素：**同一个词我选了 N 次，它就该往前提**。
    //
    // 改法：把「选过几次」作为独立信号加进去。
    // 个人词库的 weight 约定是 新词 1200、每选一次 +8
    //（见 TextService::kNewWordWeight / kLearnDelta），所以
    //   (weight - 1200) / 8  ≈ 选过的次数
    // 每次给 +0.6 —— 选 3 次 +1.8，选 20 次 +12，能追上覆盖率的差距；
    // 而选一次的 0.6 不会让生词乱冒头。
    //
    // 上限 +18：防止一个被误学的高频词永久霸榜。
    // 18 + 9 = 27 已经足以压过绝大多数覆盖率组合，再高就会盖掉
    // 「今天+天气」这类明显更合理的整句切分。
    if (e.user) {
        s += 9.0;
        const double learned = (e.weight - 1200.0) / 8.0;
        if (learned > 0) s += std::min(18.0, learned * 0.6);
    }

    // 单字惩罚：整句里单字只是拼不成长词时的兜底。
    if (consume == 1) s -= 6.0;

    // 每词固定成本：防止「词越多分越高」的不对等累加。
    //
    // 这个值是校准出来的：每个词都能拿 log(weight)+c*2.2，词越多累加越高，
    // 「是」+「那里」两个词会压过「是哪里」整词，疑问句就出「那里」。
    // 实测 -3.0 能同时满足：
    //   是哪里(1 词) 10.4 > 是+那里(2 词) 8.1
    //   今天+天气 16.35 > 今天天气(1 词) 12.0
    s -= 3.0;

    return s;
}

// 单字在「多音节输入」里是拆碎的兜底，要罚；但在「单音节输入」里
// 它就是正确答案，罚它就等于让「李敖」压过「聊」、「提案」压过「天」。
//
// 所以惩罚从 base_score 里挪出来了 —— 这里只算「这个词自身值多少分」，
// 那 3 分罚不罚由调用方看着整串输入有几个音节决定（见 generate）。
double base_score(const Entry & e, size_t consume) {
    double s = std::log(1.0 + e.weight) * 1.0;
    s += static_cast<double>(consume) * 0.6;
    // 用户词优先。
    //
    // 原来是 +2.0，远远不够：词库里的词组权重能到 160 万（「我们只见」
    // log 后是 14.29 分），而个人词库新学的词权重 1200 只有 7.09 分。
    // 差 7 分，加 2 分还是排在后面 —— 学了个寂寞。
    //
    // 给 +9.0：足够让「我自己打过这个词」压过词库里的任何组合词
    //（160 万权重也才 14.29，新词 1200 + 9 = 16.09）。
    //
    // 这是对的优先级：用户明确上屏过一次的词，比语料库统计出来的
    // 任何搭配都更该优先。而且只影响「同拼音下」的顺序，不会污染别的输入。
    if (e.user) s += 9.0;
    (void)consume;
    return s;
}

// 去重：同文字、同覆盖音节数只留最高分那条（调用前已按分数降序排过）。
//
// 必须用哈希表，不能两层循环：敲单个字母时会展开该字母下所有音节的所有单字，
// 候选能到几千条，O(n²) 的字符串比较直接把一次查询拖到 10ms 以上，
// 输入法每按一个键都这么卡是没法用的。
void dedup(std::vector<Candidate> & v) {
    std::unordered_set<std::string> seen;
    seen.reserve(v.size() * 2 + 16);
    std::vector<Candidate> out;
    out.reserve(v.size());
    for (auto & c : v) {
        std::string k = c.text;
        k += '\x01';
        k += std::to_string(c.consume);
        if (seen.insert(std::move(k)).second) out.push_back(std::move(c));
    }
    v = std::move(out);
}

}  // namespace

// 容错兜底：输入里确实有拼错的字符时，跳过去再查。
//
// 只在「全拼切不出」且「前缀也救不回」之后才调用 —— 见 generate 里的
// 调用点注释：正常打一半（jint）必须优先于「猜测用户打错了」。
//
// 返回的候选预编辑仍然是原始 input 的形态（由调用方处理），
// 这里只管把候选查出来。
std::vector<Candidate> tolerant_pick(const Lexicon & lex, const std::string & input,
                                     int max_cands) {
    std::vector<Candidate> out;
    if (input.empty()) return out;

    const auto spans = segment_tolerant(input);
    if (spans.empty()) return out;

    // 跳过坏字符，拼出「用户大概想打的东西」
    std::string clean;
    for (const auto & sp : spans) clean += sp.syl.text;
    // clean == input 说明一个字符都没丢（不可能走到这里，但要防）
    if (clean.empty() || clean == input) return out;

    // 直接调 generate：clean 全由合法音节拼成，segment 必定切得开，
    // 不会再进 tolerant_pick（那条路要求 segment 返回空）。
    return generate(lex, clean, max_cands);
}

std::vector<Candidate> generate(const Lexicon & lex, const std::string & input, int max_cands) {
    std::vector<Candidate> out;
    if (input.empty()) return out;

    // 简拼路径：整串不是合法全拼时先试一次。
    //
    // 触发条件有两个，缺一不可：
    //   1. 全拼切不出完整音节（否则是正常全拼，不许简拼插手）
    //   2. 剩余的尾巴也扩展不出任何音节 —— 也就是「彻底不像拼音」
    //
    // 第 2 条不能省：敲 "zh" 的人要的是 zha/zhan/zhong 这些音节候选，
    // 不是「z 开头 + h 开头」两字词的简拼。只有 "zguo"/"zgrm"/"bjdx"
    // 这种连音节前缀都凑不出来的串才该走简拼。
    //
    // 匹配交给词库前缀树回溯（Lexicon::lookup_abbrev），不再枚举音节组合
    // —— 枚举正是旧版四字简拼打不出来的原因。
    {
        const auto full = segment(input);
        bool prefix_viable = false;
        if (full.empty()) {
            const auto ps = segment_prefix(input);
            if (!ps.tail.empty()) {
                prefix_viable = !syllables_with_prefix(ps.tail).empty();
            }
        }
        if (full.empty() && input.size() >= 2 && !prefix_viable) {
            const auto hits = lex.lookup_abbrev(input);
            if (!hits.empty()) {
                for (const Hit & h : hits) {
                    Candidate c;
                    c.text = h.entry->word;
                    // 预编辑显示用户真正敲的，不是展开后的全拼
                    c.preedit = input;
                    c.consume = h.consume;
                    // 输入没吃完的部分要扣分：否则 "zguo" 里只吃掉 "zg" 的
                    // 「子规」会顶掉完全匹配的「中国」。
                    const size_t leftover =
                        input.size() > h.matched ? input.size() - h.matched : 0;
                    c.score = base_score(*h.entry, h.consume) - 0.5 -
                              0.8 * static_cast<double>(leftover);   // 简拼略降，全拼优先
                    c.user = h.entry->user;
                    c.start = 0;
                    c.len = h.consume;
                    out.push_back(std::move(c));
                }
                std::sort(out.begin(), out.end(), [](const Candidate & a, const Candidate & b) {
                    if (a.score != b.score) return a.score > b.score;
                    return a.text < b.text;
                });
                if (static_cast<int>(out.size()) > max_cands) out.resize(max_cands);
                if (!out.empty()) return out;
            }
        }
    }

    // 所有可能的切法都试，取候选并集（歧义切分要都能出候选）
    std::vector<std::vector<Span>> segs = segment(input);

    // 输入整体就是一个合法音节时，把它排到最前，其余切法整体降权。
    //
    // 🔴 为什么必须这样：liao / shuo / xian / jian / tian 这些串同时存在
    // 两种切法 ——「一个音节」和「两个音节」（li+ao、shu+o、xi+an …）。
    // 两个音节那条会拿到「整串命中 +3.0」和「音节数 ×0.6」的双重奖励，
    // 于是「李敖」压过「聊」、「哦」压过「说」、「提案」压过「天」。
    //
    // 实测受害者几乎是全部「声母字+韵母字成词」的组合：
    //   xian → 西安（应为 先/现）    jian → 吉安（应为 见/间）
    //   lian → 李安（应为 联/连）    qian → 奇案（应为 钱/前）
    //   tian → 提案（应为 天）       liao → 李敖（应为 聊/了）
    //
    // 用户敲完一个完整音节就停下，要的是这个音节的字。拆成两个音节
    // 再组词是反向推测，不该压过直读。
    //
    // 处理：把「音节数更少的切法」调到前面并给固定加成。不是删除多音节
    // 切法 —— 「西安」「提案」这些词本身也要能打出来，只是不该抢首选。
    if (segs.size() > 1) {
        std::stable_sort(segs.begin(), segs.end(),
                         [](const std::vector<Span> & a, const std::vector<Span> & b) {
                             return a.size() < b.size();
                         });
    }

    // 切不出完整音节序列时，走前缀路径：末尾是半个音节（"jint" = jin + "t"）
    if (segs.empty()) {
        const PrefixSeg ps = segment_prefix(input);
        // 注意：done 为空不等于没戏。敲第一个字母时（"z"）一个完整音节都没有，
        // 但 tail 非空，仍然要把 tail 展开成 za/zai/zhan/… 出候选。
        // 以前这里只判 done 直接返回，导致单字母输入毫无反应。
        if (ps.done.empty() && ps.tail.empty()) {
            // 前缀路径也没戏 = 输入里确实有拼错的字符，这时候才容错。
            //
            // 🔴 容错不能放在前缀路径之前。第一版放在前面，结果 jint
            // （jin + 半个音节 t）被当成「t 是坏字符，跳过」→ 切成 jin，
            // 只出单字，前缀候选「今天」全没了。正常的「打一半」场景
            // 必须优先于「拼错了」的猜测 —— 前者是常态，后者是例外。
            return tolerant_pick(lex, input, max_cands);
        }

        // ---- 先把「已完成的完整音节」当作一次完整输入走正常生成 ----
        //
        // 这是 jintiantianqiz 塌成「起 天 进 气」的真因：
        // 之前直接拿 done + 尾巴展开后的音节拼成 5 音节去 lookup_prefix，
        // 又要求 h.consume == 5（必须覆盖到尾巴），于是「今天天气」这种
        // 只覆盖前 4 个音节的词被 continue 掉 —— 敲完 jintiantianqi 时
        // 首项还是「今天天气」，多敲一个 z 就只剩单字兜底了。
        //
        // 正确做法：done 部分本身就是一个完整输入（"jin tian tian qi"），
        // 让它走完整的 generate，结果照收；尾巴展开的候选另外补充。
        if (!ps.done.empty()) {
            const size_t done_chars = ps.done.back().start + ps.done.back().len;
            const std::string done_input = input.substr(0, done_chars);
            auto done_cands = generate(lex, done_input, max_cands);
            for (auto & c : done_cands) {
                // 预编辑要带上正在打的半个音节，否则用户看不到自己敲了 z
                c.preedit = preedit_of(ps.done, 0, ps.done.size());
                if (!ps.tail.empty()) {
                    c.preedit += ' ';
                    c.preedit += ps.tail;
                }
                out.push_back(std::move(c));
            }
        }

        const std::vector<std::string> done_py = syllables_of(ps.done);
        if (!ps.tail.empty()) {
            // 尾巴展开成所有可能的完整音节（"t" → ta/tan/tang/tian/…），
            // 逐个拼到已完成音节后面查词库。
            //
            // 🔴 原来用 lookup_prefix 再过滤 consume == py.size()，这是错的
            // 做法：lookup_prefix 会遍历树上**所有深度**的分支，把沿途每个
            // 完整词都收进来，然后我们丢掉除最后一层以外的全部。实测单字母
            // z 要 1210µs —— 展开 75 个音节，每个都做一次全树遍历，
            // 99% 的结果被立刻丢掉。
            //
            // lookup 是「精确查整串」，直接走到目标深度只看那一层，
            // 语义完全等价（我们要的就是覆盖到尾巴的词），代价低一个数量级。
            // 展开数量按候选上限收敛。
            //
            // by_text 按长度降序，所以先出现的音节更长、对应的词往往更常用
            //（zhang 比 za 常见得多）。取前 max_cands*2 个已经够凑满一屏
            // 甚至几十屏，没必要把 75 个全展开再排序 —— 那也是 75 次树遍历。
            //
            // 下限 24 保证短输入也能出够候选；上限 120 防止 max_cands 被设得
            // 很大时又退化回全展开。
            const size_t expand_cap =
                max_cands > 0
                    ? static_cast<size_t>(std::min(std::max(max_cands, 20), 40))
                    : static_cast<size_t>(0);   // 0 = 调用方没限候选数，允许全展开

            // py 缓冲复用：整个循环只构造一次，每次只改最后一个元素。
            // 原来每个音节都 `std::vector<std::string> py = done_py; py.push_back(...)`
            // —— 展开 60 个音节就是 60 次 vector 拷贝 + 60 次分配。
            std::vector<std::string> py = done_py;
            py.push_back(std::string());   // 占位，循环里只改它

            // 收集阶段的软上限：超过这个数就停止继续收。
            //
            // 为什么要它：jie 这种音节下挂着几千个词条，全收进 vector
            // 再 sort + dedup + resize(200)，前面 95% 白干。实测
            // jie 要 424µs 而 ni 只要 60µs，就差在这。
            //
            // 取 max_cands * 8：排序后前 200 名基本都在这 1600 个里，
            // 丢掉的是本来就翻不到的尾巴。max_cands <= 0 时不设限。
            const size_t collect_cap =
                max_cands > 0 ? static_cast<size_t>(max_cands) * 8 : SIZE_MAX;

            for (const auto & full : syllables_with_prefix(ps.tail, expand_cap)) {
                if (out.size() >= collect_cap) break;
                py.back() = full;   // 覆盖上一个音节的字节，不重新分配 vec
                for (const Entry * e : lex.lookup_exact_raw(py)) {
                    if (out.size() >= collect_cap) break;
                    Candidate c;
                    c.text = e->word;
                    c.preedit = preedit_of(ps.done, 0, ps.done.size());
                    if (!c.preedit.empty()) c.preedit += ' ';
                    c.preedit += ps.tail;
                    c.consume = py.size();
                    c.score = base_score(*e, py.size());
                    c.user = e->user;
                    c.start = 0;
                    c.len = py.size();
                    out.push_back(std::move(c));
                }
            }
        }
        // 单字兜底：已完成的音节至少能出单字
        for (size_t i = 0; i < ps.done.size(); i++) {
            for (const Entry * e : lex.lookup_syllable(ps.done[i].syl.text)) {
                Candidate c;
                c.text = e->word;
                c.preedit = ps.done[i].syl.text;
                c.consume = 1;
                c.score = base_score(*e, 1);
                c.user = e->user;
                c.start = i;
                c.len = 1;
                out.push_back(std::move(c));
            }
        }
        std::sort(out.begin(), out.end(), [](const Candidate & a, const Candidate & b) {
            if (a.score != b.score) return a.score > b.score;
            if (a.text != b.text) return a.text < b.text;
            return a.consume > b.consume;
        });
        dedup(out);
        if (static_cast<int>(out.size()) > max_cands) out.resize(max_cands);
        return out;
    }

    for (const auto & seg : segs) {
        const auto py = syllables_of(seg);
        // 收集软上限：和前缀路径同理。jie 这种音节下几千个词条，
        // 全收再排序，前面 95% 白干。
        const size_t collect_cap =
            max_cands > 0 ? static_cast<size_t>(max_cands) * 8 : SIZE_MAX;

        // 整串命中：整词候选
        for (const Entry * e : lex.lookup_exact_raw(py)) {
            if (out.size() >= collect_cap) break;
            Candidate c;
            c.text = e->word;
            c.preedit = preedit_of(seg, 0, py.size());
            c.consume = py.size();
            // 整串命中加成按「本切法的音节数」递减：
            // 1 音节（直读）给满 3.0，多音节（拆开重组的）只给 1.0。
            // 配合上面 segs 的排序，保证直读永远压过拆读。
            const double full_hit_bonus = (py.size() <= 1) ? 3.0 : 1.0;
            c.score = base_score(*e, py.size()) + full_hit_bonus;
            c.user = e->user;
            c.start = 0;
            c.len = py.size();
            out.push_back(std::move(c));
        }
        // 前缀命中：打一半也能出候选
        for (const Hit & h : lex.lookup_prefix(py)) {
            if (out.size() >= collect_cap) break;
            if (h.consume == py.size()) continue;   // 已在上面处理
            Candidate c;
            c.text = h.entry->word;
            c.preedit = preedit_of(seg, 0, h.consume);
            c.consume = h.consume;
            c.score = base_score(*h.entry, h.consume);
            c.user = h.entry->user;
            c.start = 0;
            c.len = h.consume;
            out.push_back(std::move(c));
        }
        // 单音节兜底：最后一个音节至少能出单字
        if (py.size() >= 1) {
            const std::string & last = py.back();
            for (const Entry * e : lex.lookup_syllable(last)) {
                Candidate c;
                c.text = e->word;
                c.preedit = last;
                c.consume = 1;
                // 单字兜底：整串输入超过 1 个音节时，单字只是拼不成词时的
                // 退路，罚 3 分让词组优先；只有 1 个音节时它就是答案，不罚。
                c.score = base_score(*e, 1) - (segs.front().size() > 1 ? 3.0 : 0.0);
                c.user = e->user;
                c.start = py.size() - 1;
                c.len = 1;
                out.push_back(std::move(c));
            }
        }
    }

    // 去重：同文字同覆盖取最高分
    std::sort(out.begin(), out.end(), [](const Candidate & a, const Candidate & b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.text != b.text) return a.text < b.text;
        return a.consume > b.consume;
    });
    dedup(out);
    if (static_cast<int>(out.size()) > max_cands) out.resize(max_cands);
    return out;
}

std::vector<Candidate> generate_sentence(const Lexicon & lex, const std::string & input, int max_cands) {
    std::vector<Candidate> out;

    // 容错：拼错的输入先修一遍再走整句。
    //
    // 放在最前面而不是末尾兜底，因为整句 DP 要求整串都是合法音节。
    // woyaojiia（多一个 i）在 segment 阶段就断了，DP 无从开始。
    // 修成 woyaohuijia 之后 DP 才有东西可算。
    //
    // 预编辑用原始 input 渲染（在外面），这里只管候选。
    std::string work = input;
    std::vector<std::vector<Span>> segs = segment(work);
    if (segs.empty() && !work.empty()) {
        const auto tolerant = segment_tolerant(work);
        if (!tolerant.empty()) {
            std::string clean;
            for (const auto & sp : tolerant) clean += sp.syl.text;
            auto fixed = segment(clean);
            if (!fixed.empty()) {
                segs = std::move(fixed);
                work = clean;
            }
        }
    }
    if (segs.empty()) return out;

    // 取音节数最少的切法做整句搜索（更长的词优先）
    const auto & seg = segs.front();
    const auto py = syllables_of(seg);
    const size_t n = py.size();
    if (n == 0) return out;

    // best[i] = 前 i 个音节的最优切分（分数 + 回溯指针）
    struct Node {
        double score = -std::numeric_limits<double>::infinity();
        size_t prev = 0;          // 上一个节点下标
        const Entry * entry = nullptr;
        size_t len = 0;
    };
    std::vector<Node> best(n + 1);
    best[0].score = 0;

    for (size_t i = 0; i < n; i++) {
        if (best[i].score == -std::numeric_limits<double>::infinity()) continue;
        // 从位置 i 出发，尝试所有长度的词
        std::vector<std::string> sub;
        for (size_t j = i; j < n; j++) {
            sub.push_back(py[j]);
            auto hits = lex.lookup(sub);
            if (hits.empty()) continue;
            const Entry * e = hits.front();   // 取该拼音下权重最高的
            const size_t len = j - i + 1;
            // 不再对「连续单字」额外连罚。
            //
            // 试过：len==1 且前一个是单字时 -2.5。结果「我 想 吃 饭」
            // 四个连续单字被罚 -7.5，反被「我 相持反」这类双字词顶掉。
            // 中文里连续单字（我想吃饭 / 我要去工作）很常见，不该罚。
            const double s = best[i].score + sentence_score(*e, len);

            if (s > best[j + 1].score) {
                best[j + 1].score = s;
                best[j + 1].prev = i;
                best[j + 1].entry = e;
                best[j + 1].len = len;
            }
        }
    }

    if (best[n].score == -std::numeric_limits<double>::infinity()) {
        // 拼不出完整句子：退回单候选生成。
        // 用 work（容错修正后的串）而不是 input —— input 可能是拼错的。
        return generate(lex, work, max_cands);
    }

    // 回溯出词序列
    std::vector<Candidate> words;
    for (size_t i = n; i > 0;) {
        const Node & nd = best[i];
        if (!nd.entry) break;
        Candidate c;
        c.text = nd.entry->word;
        c.start = nd.prev;
        c.len = nd.len;
        c.consume = nd.len;
        c.preedit = preedit_of(seg, nd.prev, nd.len);
        c.score = nd.score;
        c.user = nd.entry->user;
        words.push_back(std::move(c));
        i = nd.prev;
    }
    std::reverse(words.begin(), words.end());

    // 整句作为一个候选（拼起来）
    std::string joined;
    for (const auto & w : words) joined += w.text;
    Candidate whole;
    whole.text = joined;
    whole.preedit = preedit_of(seg, 0, n);
    whole.consume = n;
    whole.score = best[n].score + 0.5;
    whole.start = 0;
    whole.len = n;
    out.push_back(std::move(whole));

    // 分词版本也放进去（用户想选其中某个词）
    for (auto & w : words) out.push_back(std::move(w));

    // 整词候选补充
    //
    // 🔴 这里必须换成分数体系，不能直接用 generate() 的结果。
    //
    // generate 用的是 base_score（log(w) + c*0.6），整串命中还额外 +3.0；
    // 而本函数前面算的是 sentence_score（log(w) + c*2.2 - 3.0）。
    // 两套分数量纲不同，混在一个数组里排序必然错：
    //
    //   shijian → 事件 10.718（base_score 7.72 + 3.0）
    //             时间 8.586 （sentence_score）
    //   时间权重 800 > 事件 676，却排到第 9 —— 纯粹因为 10.7 > 8.6。
    //
    // 修法：补充候选的分统一用 sentence_score 重算，去掉那个 +3.0。
    //
    // 另外：非主切法的候选要扣分。
    //
    // xianshi 有两种切法：xian/shi（2 音节，主切法）和 xi/an/shi（3 音节）。
    // 「西安市」从后者来，靠 consume=3 多吃音节奖励（3×2.2 vs 2×2.2），
    // 把真正该出的「显示」压下去：
    //   西安市 11.341（3 音节）  vs  显示 11.058（2 音节）
    // 用户敲 xianshi 绝大多数时候是 2 音节。主切法才是他想要的切分。
    // 每多一个音节扣 1.2，让歧义切法退到后面（但仍可翻页找到）。
    const size_t main_n = n;   // 主切法的音节数
    for (auto & c : generate(lex, work, max_cands)) {
        bool dup = false;
        for (const auto & u : out)
            if (u.text == c.text) { dup = true; break; }
        if (dup) continue;
        auto hits = lex.lookup(syllables_of(seg));
        for (const Entry * e : hits) {
            if (e->word != c.text) continue;
            c.score = sentence_score(*e, c.consume);
            break;
        }
        // 覆盖音节数超过主切法 = 来自别的（更碎的）切法。
        //
        // 这类候选直接丢掉，不是扣分。
        //
        // 理由：整句 DP 已经在主切法上做了全局最优，其他切法的整词命中
        // 是噪声。xianshi 的主切法是 xian/shi（2 音节），而「西安市」
        // 来自 xi/an/shi（3 音节）—— 用户打 6 个字母时按 3 个音节切，
        // 本身就违背直觉。扣 1.2 分不够：西安市 log(381)+6.6-3.0-1.2=8.34
        // 仍逼近「显示」的 8.26（seed 950）。彻底排除才干净。
        //
        // 注意只丢 consume > main_n 的整词；前缀词（consume < main_n）
        // 照留，它们是正常的「打一半出候选」。
        if (c.consume > main_n) continue;
        out.push_back(std::move(c));
    }

    // ---- 统一排序 ----
    //
    // 之前这里没有 sort。out 的顺序是「整句 → 分词（回溯顺序）→ generate
    // 补充」，纯拼接顺序，和分数无关。后果：
    //   xianshi → 1.现时 8.535  2.现时 8.035  3.西安市 11.341  4.现实 10.785
    // 分数更高的排在后面，用户翻页看到的顺序是乱的。
    //
    // 而且没去重：整句和分词恰好同文本时会出两条「现时」（1 和 2）。
    //
    // 排序键：分数降序；同分按文本；再同就按消费音节多的优先
    //（长词更贴合用户意图）。
    std::sort(out.begin(), out.end(), [](const Candidate & a, const Candidate & b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.text != b.text) return a.text < b.text;
        return a.consume > b.consume;
    });

    // 去重：同文本只留分数最高那条。
    //
    // 不能用 std::unique —— 它只去**相邻**重复。排序按分数，同文本的两条
    // 分数可能不同（整句的 best[n]+0.5 vs 单条 score），不会相邻。
    // 排序后扫一遍，第一次见到的就是分数最高的。
    {
        std::unordered_set<std::string> seen;
        std::vector<Candidate> kept;
        kept.reserve(out.size());
        for (auto & c : out) {
            if (seen.insert(c.text).second) kept.push_back(std::move(c));
        }
        out.swap(kept);
    }

    if (static_cast<int>(out.size()) > max_cands) out.resize(max_cands);
    return out;
}

}  // namespace mo::engine
