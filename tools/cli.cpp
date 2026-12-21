// 命令行试打：敲拼音看候选词，引擎调参用。
// 用法：mo_cli <拼音>              例：mo_cli nihao
//       mo_cli --dict <path> <拼音>
//       mo_cli --bench <拼音> <次数>   进程内重复查询，报平均耗时（不含词库加载）
//       mo_cli                      交互模式
//
// 词库：优先加载 mo.mo，加载失败退回内置 seed。
// 升级：加词库反查（输汉字 → 拼音）+ 候选翻页。
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <vector>

#include "engine/cand.h"
#include "ai/cand_bridge.h"
#include "tsf/settings.h"
#include "userdict/store.h"
#include "engine/lexicon.h"
#include "engine/trigger.h"
#include "engine/symbols.h"
#include "engine/seed.h"
#include "engine/syllable.h"

using namespace mo::engine;

namespace {

// 找词库：--dict 参数 > exe 同目录 mo.mo > 当前目录 mo.mo > data/mo.mo
std::string find_dict(int argc, char **argv) {
    for (int i = 1; i < argc - 1; i++) {
        if (std::strcmp(argv[i], "--dict") == 0) return argv[i + 1];
    }
    char exe[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string dir(exe);
    const size_t slash = dir.find_last_of("\\/");
    if (slash != std::string::npos) dir = dir.substr(0, slash + 1);
    const std::string candidates[] = {dir + "mo.mo", "mo.mo", "data/mo.mo"};
    for (const auto &c : candidates) {
        if (GetFileAttributesA(c.c_str()) != INVALID_FILE_ATTRIBUTES) return c;
    }
    return "";
}

// 三层合并：单字库（mo.mo） + 词组库（word.mo） + 内置 seed
std::unique_ptr<Lexicon> build_lexicon(const std::string &dict_path) {
    auto lex = std::make_unique<Lexicon>();
    std::vector<Entry> all;
    std::unordered_set<std::string> seen;

    // 跨层去重的 seen —— 必须提到外面。
    //
    // 原来 seen 是 lambda 内的局部变量，每层新建一份，等于**跨层去重完全
    // 失效**：seed 里和词库同名同音的条目会作为新条目再加一遍，候选中
    // 出现两条一模一样的词（dedup 只按 text 留一条，但树里多一条会让
    // 前缀命中重复、无谓放大候选数）。
    std::unordered_map<std::string, size_t> merged_index;

    // authoritative = seed 层：手写权重直接覆盖词库的字频推算值。
    // 见 text_service.cpp 里同一段注释（两边逻辑必须一致，否则
    // cli 测出来和输入法跑出来的不一样）。
    auto add_layer = [&](auto &&src, bool authoritative) -> size_t {
        size_t added = 0;
        for (auto & e : src) {
            std::string key = e.word;
            for (const auto & p : e.py) {
                key += '\x01';
                key += p;
            }
            auto it = merged_index.find(key);
            if (it == merged_index.end()) {
                merged_index.emplace(std::move(key), all.size());
                // seed 层新增的词也要 ×3，和「seed 与词库共有」保持同尺度。
                // 见 text_service.cpp：漏了这步导致「这是」输给「这时」。
                // 新词条直接移动，避免复制几十万条字符串。
                if (authoritative) e.weight *= 3.0;
                all.push_back(std::move(e));
                added++;
            } else if (authoritative) {
                // seed 层：取最大值再乘加成，不直接覆盖。
                // 直接覆盖会让 seed 里偏低的权重压掉词库的高值，
                // 实测手机/决定/教育/经济四个常用词全部回归。
                // 详见 text_service.cpp 里同一段注释。
                // seed 说了算：seed 权重 ×3 后与词库取 max。
                // ×3 是尺度和量级的换算（seed 300-900，词库 1000-2000），
                // 不是「加一点」。详见 text_service.cpp 同一段注释。
                const double base = all[it->second].weight;
                const double seeded = e.weight * 3.0;
                if (seeded > base) {
                    all[it->second].weight = seeded;
                }
            } else if (e.weight > all[it->second].weight) {
                all[it->second] = std::move(e);   // 同词条：高权重覆盖低的
            }
        }
        return added;
    };

    // 层 1：词组库（word.mo）
    size_t n_word = 0;
    {
        char exe[MAX_PATH] = {0};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        std::string dir(exe);
        const size_t slash = dir.find_last_of("\\/");
        if (slash != std::string::npos) dir = dir.substr(0, slash + 1);
        const std::string cands[] = {dir + "word.mo", "word.mo", "data/word.mo"};
        for (const auto &c : cands) {
            if (GetFileAttributesA(c.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            // 只读词条，不建一次临时树；合并完由最后的 lex->load 统一建。
            std::vector<Entry> loaded;
            if (Lexicon::read_file_entries(c, loaded)) {
                n_word = add_layer(loaded, false);
                break;
            }
        }
    }

    // 层 2：单字库（mo.mo）
    size_t n_char = 0;
    if (!dict_path.empty()) {
        std::vector<Entry> loaded;
        if (Lexicon::read_file_entries(dict_path, loaded)) n_char = add_layer(loaded, false);
    }

    // 层 3：内置 seed
    size_t n_user = 0;
    const size_t n_seed = add_layer(seed_lexicon(), true);

    // 层 4：个人词库（%APPDATA%\MoIME\user.mo）。
    //
    // 加进来是为了让 cli 的排序和真实输入法一致 —— 否则调完
    // voice_to_dict.py 给词加了权，用 cli 看还是原样，根本没法验证。
    // 真实输入法也是这一步（text_service.cpp 的 load_user）。
    {
        // 🔴 必须读 %APPDATA%，和 TextService::user_dict_path() 一致。
        //
        // 之前这里读 LOCALAPPDATA，而输入法读 APPDATA —— 两个不同的文件。
        // 后果：脚本把词写进 LOCALAPPDATA，用 cli 一看「生效了」，
        // 但真实输入法读的是 APPDATA，什么都没变。**自己搭的测试环路
        // 把 bug 一起盖住了。**
        char la[MAX_PATH] = {0};
        if (GetEnvironmentVariableA("APPDATA", la, MAX_PATH) > 0) {
            std::string up = std::string(la) + "\\MoIME\\user.mo";
            const int before = static_cast<int>(all.size());
            Lexicon u;
            const bool loaded = u.load_user(up);
            if (std::getenv("MO_DIAG_USER")) {
                std::fprintf(stderr, "[diag] user path=%s loaded=%d entries=%zu\n",
                             up.c_str(), loaded ? 1 : 0, u.size());
            }
            // 自定义短语（和真机 load_lexicon 同一条路）。
            // cli 也读 phrases.txt，否则「短语生效了没有」只能靠真机验证。
            {
                const std::string pf = std::string(la) + "\\MoIME\\phrases.txt";
                std::ifstream pin(pf);
                if (pin) {
                    std::string line;
                    size_t added_ph = 0;
                    while (std::getline(pin, line)) {
                        if (!line.empty() && line.back() == '\r') line.pop_back();
                        if (line.empty() || line[0] == '#') continue;
                        std::string f[3];
                        int nf = 0;
                        size_t pos = 0;
                        while (nf < 3) {
                            const size_t t = line.find('\t', pos);
                            if (t == std::string::npos) { f[nf++] = line.substr(pos); break; }
                            f[nf++] = line.substr(pos, t - pos);
                            pos = t + 1;
                        }
                        if (nf < 2 || f[0].empty() || f[1].empty()) continue;
                        const double w = nf >= 3 ? std::atof(f[2].c_str()) : 5000.0;
                        // 拼音串按空格拆开，每段再走引擎切分。
                            //
                            // segment_with_tail 遇到空格会「停在第一个合法音节」——
                            // "wo de you xiang" 只切出 ["wo"]。所以必须先按空格分出词，再逐词切。
                            // 这是 rime 的惯例（短语的拼音也是空格分隔的）。
                            std::vector<std::string> pys;
                            {
                                size_t bp = 0;
                                while (bp <= f[1].size()) {
                                    const size_t sp2 = f[1].find(' ', bp);
                                    const std::string tok = f[1].substr(bp, sp2 == std::string::npos ? std::string::npos : sp2 - bp);
                                    if (!tok.empty()) {
                                        const auto tt = segment_with_tail(tok);
                                        if (!tt.empty()) for (const auto & xx : tt.front()) pys.push_back(xx.syl.text);
                                        else pys.push_back(tok);   // 切不开就当一个音节
                                    }
                                    if (sp2 == std::string::npos) break;
                                    bp = sp2 + 1;
                                }
                            }
                            if (pys.empty()) continue;
                            Entry e;
                            e.word = f[0];
                            for (const auto & yy : pys) e.py.push_back(yy);
                        e.weight = w;
                        e.user = true;
                        std::string k = e.word;
                        for (const auto & pp : e.py) { k += '\x01'; k += pp; }
                        auto it = merged_index.find(k);
                        if (it == merged_index.end()) {
                            merged_index.emplace(k, all.size());
                            all.push_back(e);
                        } else {
                            all[it->second] = e;
                        }
                        added_ph++;
                    }
                    if (added_ph) std::printf("phrases: %zu 条\n", added_ph);
                }
            }

            if (loaded) {
                for (const auto & e : u.entries()) {
                    std::string k = e.word;
                    for (const auto & p : e.py) { k += '\x01'; k += p; }
                    auto it = merged_index.find(k);
                    if (it == merged_index.end()) {
                        merged_index.emplace(k, all.size());
                        all.push_back(e);
                    } else {
                        all[it->second] = e;   // 个人词直接覆盖
                    }
                }
                // 统计口径：个人词库里的每一条都算「生效」，不管是新增
                // 还是覆盖已有词条。
                //
                // 之前用 all.size() - before，覆盖不增加 size，于是 11 条
                // 全部命中的情况下显示「个人 0」—— 看起来像没加载，
                // 实际权重已经改掉了。这种误导性的统计比没有统计更糟。
                n_user = u.size();
                (void)before;
            }
        }
    }

    const auto t_build = std::chrono::steady_clock::now();
// 诊断开关：MO_DIAG=词 时打印该词在合并后的权重
    if (const char * dw = std::getenv("MO_DIAG")) {
        for (const auto & e : all) {
            if (e.word == dw) {
                std::fprintf(stderr, "[diag] %s py=%zu w=%.1f\n",
                             e.word.c_str(), e.py.size(), e.weight);
            }
        }
    }
    lex->load(std::move(all));
    const auto t_done = std::chrono::steady_clock::now();
    const double build_ms =
        std::chrono::duration<double, std::milli>(t_done - t_build).count();
    // 内存：输入法 DLL 会被 TSF 注入到每个有输入框的进程，各建一份
    // 13 万条的前缀树。这笔开销乘上进程数就是实打实的浪费，
    // 所以把数字打出来，别靠"应该不大"自我安慰。
    PROCESS_MEMORY_COUNTERS pmc{};
    double rss_mb = 0;
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        rss_mb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
    // 走 stderr：这是诊断信息，不该混进 stdout 的数据输出。
    // --segs 之类的机器可读模式要靠 stdout 纯净。
    std::fprintf(stderr, "词库: %zu 条（词组 %zu + 单字 %zu + seed %zu + 个人 %zu）建树 %.1f ms 常驻 %.1f MB\n",
                 lex->size(), n_word, n_char, n_seed, n_user, build_ms, rss_mb);
    return lex;
}

// 整句模式开关：--sentence 启用。默认关（走单段 generate）。
//
// 为什么要这个开关：输入法里 nihaojintian... 走的是 generate_sentence，
// 而 mo_cli 一直只调 generate，两者结果完全不同 —— 排查候选质量时
// 在命令行看到的是另一条路径的结果，白费功夫。
static bool g_sentence = false;
// 会话上屏历史（--history 传入），给业务层做上文用。
static std::vector<std::string> g_history;
// 宿主上文（光标前文字），--host-context 传入。空 = 读不到，退回 history。
static std::string g_host_context;

// 显示候选，支持翻页
// sentence == false 时不再无脑调 generate —— 按输入音节数自动选路径，
// 和 TextService::update_candidates 完全一致。
//
// 原来 cli 只有「强制整句」和「强制单段」两档，没法复现输入法的真实选择，
// 于是「jintiantianqizenmey 选了今天后面全丢」这个 bug 在 cli 里测不出来
// （cli 强制整句是对的，输入法走了单段）。
//
// 现在默认自动：音节数 >= 2 走整句，否则单段。末尾有半个音节时先用
// segment_with_tail 取最长可切前缀 —— 和 TextService 里同一套判据。
void show_candidates(const std::string &in, Lexicon &lex, int page, int page_size, bool sentence) {
    std::string cand_input = in;
    size_t syl_count = 0;
    {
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
    }
    const bool use_sentence = sentence || syl_count >= 2;
    std::printf("输入: %s%s  (音节 %zu)\n", in.c_str(),
                use_sentence ? "  [整句模式]" : "  [单段模式]", syl_count);
    auto cands = use_sentence ? generate_sentence(lex, cand_input, 200)
                              : generate(lex, cand_input, 200);
    // 触发词候选（日期/时间/星期…）插到最前，和真机同一条路。
    if (const auto trig = mo::engine::trigger_candidates(in); !trig.empty())
        cands.insert(cands.begin(), trig.begin(), trig.end());
    // v 模式符号表（vfh / vjt / vxq …）
    if (const auto sym = mo::engine::symbol_candidates(in); !sym.empty())
        cands.insert(cands.begin(), sym.begin(), sym.end());

    // --history "词1 词2"：模拟「本会话前面已经上屏了什么」。
    //
    // 业务层的模型打分几乎全靠上文 —— 没有上文时，短词一律跳过
    // （engine.cpp 的 kNoContextMinChars = 6：候选不足 6 个字不给分，
    // 因为「没有上文时模型不如词频」）。所以不传 history 就永远测不到
    // 重排的效果，只能看到原顺序。
    //
    // 空格分隔和中文逗号都认，方便直接粘一段文字进来。

    // 和输入法走同一条路：generate 出候选池，再由 SRF 业务层复核顺序。
    //
    // 这一句是「cli 测不到重排」的补丁。之前 cli 只调 generate，
    // 而 TSF 走 generate + rerank —— 两边结果不同，cli 上验证过的
    // 改动在真机上不一定成立。要调排序，必须先让 cli 和真机同构。
    //
    // MO_NO_RERANK=1 可关掉，用来做「有无重排」的 A/B。
    if (std::getenv("MO_NO_RERANK") == nullptr ||
        std::string(std::getenv("MO_NO_RERANK")) != "1") {
        mo::ai::RerankCtx rctx;
        rctx.history = g_history;
        rctx.host_context = g_host_context;
        cands = mo::ai::rerank_candidates(cands, cand_input, rctx);
    }
    // 与真机同一条展示上限：AI 关闭时也不能把 200 的池全倒出来。
    if (cands.size() > mo::ai::kVisibleCandidateLimit) {
        cands.resize(mo::ai::kVisibleCandidateLimit);
    }

    if (cands.empty()) {
        std::printf("  无候选\n\n");
        return;
    }
    const int total = static_cast<int>(cands.size());
    const int pages = (total + page_size - 1) / page_size;
    if (page < 0) page = 0;
    if (page >= pages) page = pages - 1;
    const int start = page * page_size;
    const int end = start + page_size < total ? start + page_size : total;

    std::printf("候选: %d 个（第 %d/%d 页）\n", total, page + 1, pages);
    for (int i = start; i < end; i++) {
        // consume = 这个词覆盖了几个音节。选中它时只有这些音节会被消费，
        // 剩下的拼音必须留在输入串里（否则就是「选今天天气，怎么样没了」）。
        std::printf("  %2d. %-12s  拼音=%-22s  分数=%.3f  覆盖%zu音节\n", i + 1,
                    cands[i].text.c_str(), cands[i].preedit.c_str(), cands[i].score,
                    cands[i].consume);
    }
    std::printf("  ... 用 n 下一页, p 上一页\n\n");
}

// 词库反查：输汉字 → 拼音
void reverse_lookup(const std::string &word, Lexicon &lex) {
    std::printf("反查: %s\n", word.c_str());
    auto entries = lex.lookup_word(word);
    if (entries.empty()) {
        std::printf("  词库中无此词\n\n");
        return;
    }
    for (const auto *entry : entries) {
        std::string py;
        for (const auto &s : entry->py) {
            if (!py.empty()) py += ' ';
            py += s;
        }
        std::printf("  %s  ->  %s\n", entry->word.c_str(), py.c_str());
    }
    std::printf("\n");
}

}  // namespace

int main(int argc, char **argv) {
    SetConsoleOutputCP(CP_UTF8);

    // 先扫一遍参数里的 --sentence
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--sentence") == 0) g_sentence = true;
    }
    // --sentence 可以和拼音一起用（`mo_cli --sentence nihao`）。
    // 不重排 argv（find_dict 也要看它，重排会互相打架），
    // 而是在下面取拼音时跳过所有以 '-' 开头的参数。
    // 🔴 --history 后面跟的是中文上文，也是「非 - 开头」，不能当拼音。
    // 第一版没跳过它，结果 `--history 明天天气 jintian` 把「明天天气」
    // 当成输入串去查拼音，直接无候选、什么都不打印。
    auto first_pinyin_arg = [&]() -> int {
        // 用 while 而不是 for：`--history` 要吃掉后面那个参数，
        // for 循环里无论 i++ 还是 ++i 都会在 continue 后再加一次，
        // 等于把紧跟的拼音也一起跳过（实测落进交互模式）。
        int i = 1;
        while (i < argc) {
            if (std::strcmp(argv[i], "--history") == 0) { i += 2; continue; }
            if (std::strcmp(argv[i], "--host-context") == 0) { i += 2; continue; }
            if (argv[i][0] != '-') return i;
            ++i;
        }
        return -1;
    };

    auto lex = build_lexicon(find_dict(argc, argv));

    // 命令行参数里的中文：argv 是 ANSI 编码（GBK），直接比对 UTF-8 的词库永远失败。
    // 用 GetCommandLineW 拿宽字符参数，转成 UTF-8 再用。
    auto arg_utf8 = [](int idx) -> std::string {
        int n = 0;
        LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &n);
        if (!wargv || idx >= n) {
            if (wargv) LocalFree(wargv);
            return "";
        }
        const int len = WideCharToMultiByte(CP_UTF8, 0, wargv[idx], -1, nullptr, 0, nullptr, nullptr);
        std::string out(static_cast<size_t>(len > 0 ? len - 1 : 0), '\0');
        if (len > 0)
            WideCharToMultiByte(CP_UTF8, 0, wargv[idx], -1, &out[0], len, nullptr, nullptr);
        LocalFree(wargv);
        return out;
    };

    // 解析 --host-context：整串当「光标前的文字」（不切开，原样传）。
    // 和 --history 的区别：history 是按词切，host_context 是连续文本。
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--host-context") == 0) {
            g_host_context = arg_utf8(i + 1);
            break;
        }
    }

    // 解析 --history：按空格/逗号切开，每段当一个已上屏的词。
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--history") != 0) continue;
        const std::string buf = arg_utf8(i + 1);
        std::string cur;
        for (size_t k = 0; k < buf.size();) {
            const unsigned char c = static_cast<unsigned char>(buf[k]);
            const bool sep = (c == ' ' || c == ',') ||
                             (c == 0xef && k + 2 < buf.size() && buf[k+1] == 0xbc && buf[k+2] == 0x8c);
            if (sep) {
                if (!cur.empty()) { g_history.push_back(cur); cur.clear(); }
                k += (c == 0xef) ? 3 : 1;
                continue;
            }
            cur.push_back(buf[k]);
            ++k;
        }
        if (!cur.empty()) g_history.push_back(cur);
        break;
    }

    auto is_han = [](const std::string &s) {
        for (unsigned char ch : s) {
            if (ch >= 0x80) return true;
        }
        return false;
    };

    // 找一个非 '-' 开头的参数当拼音/汉字输入。
    // 这样 `--sentence nihao` 和 `nihao --sentence` 都能用。
    // 跳过 --dict / --bench 及其取值（它们后面跟的也是普通路径，不能当拼音）。
    auto skip_flag_value = [&](const char * flag) {
        for (int i = 1; i < argc; ++i) {
            if (std::strcmp(argv[i], flag) == 0) return true;
        }
        return false;
    };
    const bool has_dict = skip_flag_value("--dict");
    const bool has_bench = skip_flag_value("--bench");
    // ⚠️ 别把 --history 加进这一串：has_abbrev 的作用是「有这些参数就不当
    // 拼音查询」，而 --history 恰恰要配合拼音查询用。加进去会让
    // `--history X jintian` 的 pi 变成 -1，直接落进交互模式。
const bool has_abbrev = skip_flag_value("--abbrev") || skip_flag_value("--learn") || skip_flag_value("--segs") || skip_flag_value("--user") || skip_flag_value("--has") || skip_flag_value("--py") || skip_flag_value("--prefix") || skip_flag_value("--diag") || skip_flag_value("--bump") || skip_flag_value("--save") || skip_flag_value("--settings");
    // 前缀切分调试：看 segment_prefix 实际给出什么。
    //
    // 和 --segs 的区别很重要：--segs 走 segment_with_tail（回溯枚举），
    // 而候选生成走 segment_prefix（贪婪最长匹配）。两者结果可能不同 ——
    // 排查「segs 显示 shuo 但候选里没有说」这类问题时必须看这一个。
    if (argc >= 3 && std::strcmp(argv[1], "--prefix") == 0) {
        const std::string in = argv[2];
        const auto ps = segment_prefix(in);
        std::printf("done(%zu):", ps.done.size());
        for (const auto & sp : ps.done)
            std::printf(" [%s w=%zu]", sp.syl.text.c_str(), lex->lookup_syllable(sp.syl.text).size());
        std::printf("  tail='%s'\n", ps.tail.c_str());
        return 0;
    }

    // 候选诊断：把每个切法下命中的词和分数打出来。
    if (argc >= 3 && std::strcmp(argv[1], "--diag") == 0) {
        const std::string in = argv[2];
        const auto segs = segment(in);
        std::printf("segment(%s) -> %zu 种切法\n", in.c_str(), segs.size());
        for (size_t k = 0; k < segs.size(); k++) {
            std::printf("  [%zu] ", k);
            std::vector<std::string> py;
            for (const auto & sp : segs[k]) { py.push_back(sp.syl.text); std::printf("%s ", sp.syl.text.c_str()); }
            std::printf("\n");
            auto exact = lex->lookup_exact_raw(py);
            std::printf("      整串命中 %zu 条:", exact.size());
            for (size_t i = 0; i < exact.size() && i < 4; i++)
                std::printf(" %s(w=%.0f score=%.3f)", exact[i]->word.c_str(),
                            exact[i]->weight,
                            std::log(1.0 + exact[i]->weight) + py.size() * 0.6
                                + (py.size() <= 1 ? 3.0 : 1.0));
            std::printf("\n");
            if (py.size() == 1) {
                auto one = lex->lookup_syllable(py[0]);
                std::printf("      单音节 %zu 条:", one.size());
                for (size_t i = 0; i < one.size() && i < 4; i++)
                    std::printf(" %s(%.0f)", one[i]->word.c_str(), one[i]->weight);
                std::printf("\n");
            }
        }
        return 0;
    }

    const int pi = (has_dict || has_bench || has_abbrev) ? -1 : first_pinyin_arg();
    if (pi > 0) {
        const std::string a = arg_utf8(pi);
        if (is_han(a)) reverse_lookup(a, *lex);
        else show_candidates(a, *lex, 0, 20, g_sentence);
        return 0;
    }
    // 简拼调试：直接看 lookup_abbrev 的原始命中，不经过候选择优。
    // 用来区分「词库没有」和「排序把它挤掉了」—— 这两者现象一样，
    // 不看原始结果就只能猜。
    // 学习模拟：验证个人词库的端到端效果。
    //   mo_cli --learn <词> <音节...>
    //   mo_cli --learn 我们之间 wo men zhi jian
    // 学完再查一次 womenzhijian，应该能出「我们之间」。
    // 批量反查拼音：stdin 每行一个词，输出 `词<TAB>tian qi`（无则空）。
    //
    // 用途：voice_to_dict.py 把语音说过的词建成个人词条时，需要正确的
    // 音节切分。语音只给汉字，切分只能从词库反查 —— 自己猜会切错
    //（「西安」是 xi an 还是 xian），建出打不出来的条目。
    if (argc >= 2 && std::strcmp(argv[1], "--py") == 0) {
        char line[512];
        while (std::fgets(line, sizeof(line), stdin)) {
            std::string w(line);
            while (!w.empty() && (w.back() == '\n' || w.back() == '\r')) w.pop_back();
            if (w.empty()) continue;
            const auto rs = lex->readings(w);
            std::printf("%s\t", w.c_str());
            if (!rs.empty()) {
                // 只输出第一条读音。多音字取第一条（词库里的语义主读音），
                // 拿不准时少建一条，别建错。
                for (size_t i = 0; i < rs[0].size(); i++) {
                    std::printf("%s%s", i ? " " : "", rs[0][i].c_str());
                }
            }
            std::printf("\n");
        }
        return 0;
    }

    // 批量判断词是否在词库：从 stdin 每行一个词，输出 `词<TAB>1|0`。
    //
    // 为什么需要：外部脚本（voice_to_dict.py）要判断几十上百个候选词
    // 在不在词库。逐个调 mo_cli 每次都要重载 12 万条词库（100ms+），
    // 几十个词就是十几秒。一次批量查询只加载一遍。
    if (argc >= 2 && std::strcmp(argv[1], "--has") == 0) {
        char line[512];
        while (std::fgets(line, sizeof(line), stdin)) {
            std::string w(line);
            while (!w.empty() && (w.back() == '\n' || w.back() == '\r')) w.pop_back();
            if (w.empty()) continue;
            // 用 --word 反查时同样的判据：word_index_ 里有没有这个词
            const bool has = lex->contains(w);
            std::printf("%s\t%d\n", w.c_str(), has ? 1 : 0);
        }
        return 0;
    }

    // 列出个人词库内容，验证 user.mo 格式是否被正确读取：
    //   mo_cli --user <path>
    if (argc >= 3 && std::strcmp(argv[1], "--user") == 0) {
        Lexicon u;
        if (!u.load_user(argv[2])) {
            std::fprintf(stderr, "load_user 失败: %s\n", argv[2]);
            return 1;
        }
        std::printf("用户词 %zu 条\n", u.size());
        for (const auto & e : u.entries()) {
            std::printf("  %s\t", e.word.c_str());
            for (size_t i = 0; i < e.py.size(); i++) {
                std::printf("%s%s", i ? " " : "", e.py[i].c_str());
            }
            std::printf("\t%.0f\t%s\n", e.weight, e.user ? "user" : "?");
        }
        return 0;
    }

    // 只输出音节切分，供外部脚本（mine_usage.py）把拼音拆成音节：
    //   mo_cli --segs zheshishenme  ->  zhe shi shen me
    // 一行一个音节，空格分隔。切不开输出空行。
    if (argc >= 3 && std::strcmp(argv[1], "--segs") == 0) {
        const std::string in = argv[2];
        std::vector<Span> sp;
        const auto tails = segment_with_tail(in);
        if (!tails.empty()) sp = tails.front();
        for (size_t i = 0; i < sp.size(); i++) {
            if (i) std::printf(" ");
            std::printf("%s", sp[i].syl.text.c_str());
        }
        std::printf("\n");
        return 0;
    }

    if (argc >= 4 && std::strcmp(argv[1], "--learn") == 0) {
        const std::string w = arg_utf8(2);
        Entry e;
        e.word = w;
        for (int i = 3; i < argc; i++) e.py.push_back(argv[i]);
        e.weight = 1200.0;   // 和 TextService::kNewWordWeight 一致
        const size_t before = lex->size();
        const size_t hit = lex->bump(w, 8.0);
        if (hit == 0) {
            lex->add_user(e);
            std::printf("新词已建条: %s (%zu 音节)\n", w.c_str(), e.py.size());
        } else {
            std::printf("已有词，已加权: %s（命中 %zu 条）\n", w.c_str(), hit);
        }
        std::printf("词库 %zu -> %zu 条\n", before, lex->size());
        // 同一进程内立刻查一次，看学习有没有效果。
        // 分两个进程测不出来 —— 用户词只在内存里，没落盘。
        std::string joined;
        for (int i = 3; i < argc; i++) { if (!joined.empty()) joined += '\x02'; joined += argv[i]; }
        std::string raw;
        for (int i = 3; i < argc; i++) raw += argv[i];
        std::printf("\n学完立刻查 \"%s\":\n", raw.c_str());
        g_sentence = raw.size() > 2;
        show_candidates(raw, *lex, 0, 5, g_sentence);
        return 0;
    }

    // 模拟「同一个词被选中 N 次」的学习效果。
    //
    //   mo_cli --bump <拼音> <词> <次数>
    //
    // 用途：验证个人词库的加权到底有没有用、要多少次才能把候选抬上来。
    // 手打验证太慢（每次都要切候选窗、点第几位），而且数不清次数。
    if (argc >= 5 && std::strcmp(argv[1], "--bump") == 0) {
        const std::string py = argv[2];
        const std::string word = arg_utf8(3);
        const int times = std::atoi(argv[4]);
        g_sentence = py.size() > 2;

        auto rank_of = [&](const std::string & w) -> int {
            auto cs = g_sentence ? generate_sentence(*lex, py, 200) : generate(*lex, py, 200);
            for (size_t i = 0; i < cs.size(); i++) if (cs[i].text == w) return static_cast<int>(i) + 1;
            return 0;
        };

        // --save：把学到的结果写进用户词库文件。
        //
        // ⚠️ save_user 会覆盖整个文件、只写 user=true 的条目 —— 所以必须
        // 先 load_user 把已有的词读进来，否则会把原有词条全冲掉。
        // 第一版差点就这么干：cli 启动时只 load 了 word.mo，用户词是空的。
        // 基线必须在 bump 之前建立（reload_into 用磁盘内容设置它），
        // 否则 save_merged 会把所有用户词都当成「本次新增」。
        const std::wstring wup = mo::userdict::default_user_mo_path();
        if (!wup.empty() && !mo::userdict::reload_into(wup, *lex)) {
            std::fprintf(stderr, "提示：用户词库重载失败（将按当前内存基线保存）\n");
        }
        bool do_save = false;
        for (int i = 1; i < argc; i++)
            if (std::strcmp(argv[i], "--save") == 0) do_save = true;
        // 🔴 不要再 load_user。
        //
        // cli 启动时的 build_lexicon 已经读过一次用户词库（见上面「层 4」）。
        // 这里再 load 一次，同一批词会被 add_user 加第二遍 —— 实测
        // 13 条变成 27 条，全是重复条目。
        //
        // add_user 不去重（它按 idx 推进，每次都是新条目），所以这个
        // 重复是实打实的。

        const int before = rank_of(word);
        std::printf("初始：「%s」在 \"%s\" 里排第 %d 位\n", word.c_str(), py.c_str(), before);

        // 模拟「上屏 N 次」：每次都走一遍 learn 的路径。
        //
        // 不能只 bump 一次再乘系数 —— 真实学习是「新词先按 1200 建条，
        // 之后每选一次 +8」。而 c++ 的 learned 系数是 (weight-1200)/8，
        // 意味着只有真的一次次累加，才会被算成「学了几次」。
        //
        // 第一版直接 bump(8*times)，命中 0 条就 add_user(1200)，
        // 结果 weight 永远是 1200，learned 恒为 0 —— 无论 times 是 1 还是
        // 2000，排名一模一样，白测一轮。
        size_t hit = 0;
        for (int t = 0; t < times; t++) {
            hit = lex->bump(word, 8.0);
            if (hit == 0) {
                const auto tails = segment_with_tail(py);
                if (!tails.empty()) {
                    Entry e;
                    e.word = word;
                    for (const auto & sp : tails.front()) e.py.push_back(sp.syl.text);
                    e.weight = 1200.0;
                    lex->add_user(e);
                }
            }
        }
        std::printf("加权 %d 次后（bump 命中 %zu 条）\n", times, hit);

        const int after = rank_of(word);
        std::printf("现在：「%s」排第 %d 位  %s\n", word.c_str(), after,
                    after == 0 ? "（不在候选里）"
                               : (before == 0 ? "← 从无到有" 
                                              : (after < before ? "← 上升" : (after == before ? "← 没动" : "← 下降"))));

        if (do_save) {
            const std::string up = mo::userdict::to_utf8(wup);
            if (!wup.empty() && mo::userdict::save_merged(wup, *lex)) {
                size_t n = 0, t = 0;
                for (const auto & e : lex->entries()) {
                    if (e.user) n++;
                    if (e.touched) t++;
                }
                std::printf("已写盘（加锁合并）：%s（用户词 %zu 条，被学习加权 %zu 条）\n",
                            up.c_str(), n, t);
            } else {
                std::fprintf(stderr, "写盘失败: %s\n", up.c_str());
            }
        }
        return 0;
    }

    // 查看/初始化用户配置。装完输入法后可以用它确认开关在哪。
    if (argc >= 2 && std::strcmp(argv[1], "--settings") == 0) {
        const std::string p = mo::config::path();
        std::printf("配置文件: %s\n", p.empty() ? "(取不到 APPDATA)" : p.c_str());
        const bool exists = !p.empty() &&
                            GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES;
        std::printf("状态    : %s\n", exists ? "已存在" : "不存在（下面会生成）");
        if (!exists) {
            mo::config::ensure_defaults();
            std::printf("已生成带注释的默认配置。\n");
        }
        std::printf("\n文件解析到的全部键:\n");
        mo::config::dump_all([](const char * line) { std::printf("%s\n", line); });
        std::printf("\n当前生效值:\n");
        std::printf("  ai_rerank      = %d   %s\n",
                    mo::config::get_bool("ai_rerank", true) ? 1 : 0,
                    "（默认开；写 0 可关，需重启输入法或其宿主应用）");
        std::printf("  page_size      = %d\n", mo::config::get_int("page_size", 9, 5, 10));
        std::printf("  start_chinese  = %d\n",
                    mo::config::get_bool("start_chinese", true) ? 1 : 0);
        return 0;
    }

    if (argc >= 3 && std::strcmp(argv[1], "--abbrev") == 0) {
        const std::string a = arg_utf8(2);
        const auto hits = lex->lookup_abbrev(a);
        std::printf("lookup_abbrev(\"%s\"): %zu 条\n", a.c_str(), hits.size());
        size_t maxc = 0;
        for (const auto & h : hits) if (h.consume > maxc) maxc = h.consume;
        std::printf("最大覆盖音节数: %zu  DFS 访问 %zu 次（上限 80000）\n", maxc,
                    lex->last_abbrev_visits());
        size_t shown = 0;
        for (const auto & h : hits) {
            if (h.consume != maxc) continue;
            std::printf("  [%zu音节] %s  matched=%zu score=%.3f\n", h.consume,
                        h.entry->word.c_str(), h.matched, h.score);
            if (++shown >= 20) break;
        }
        return 0;
    }

    if (argc >= 2 && argv[1][0] != '-') {
        const std::string a = arg_utf8(1);
        if (is_han(a)) reverse_lookup(a, *lex);
        else show_candidates(a, *lex, 0, 20, g_sentence);
        return 0;
    }
    if (argc >= 4 && std::strcmp(argv[1], "--dict") == 0) {
        const std::string a = arg_utf8(3);
        if (is_han(a)) reverse_lookup(a, *lex);
        else show_candidates(a, *lex, 0, 20, g_sentence);
        return 0;
    }
    // 性能基准：进程内重复查询，排除进程启动与词库加载的干扰
    if (argc >= 4 && std::strcmp(argv[1], "--bench") == 0) {
        const std::string a = arg_utf8(2);
        const int times = std::atoi(argv[3]);
        if (times <= 0) { std::printf("次数必须 > 0\n"); return 1; }
        for (int i = 0; i < 20; i++) generate(*lex, a, 200);   // 预热
        const auto t0 = std::chrono::steady_clock::now();
        size_t total = 0;
        for (int i = 0; i < times; i++) total += generate(*lex, a, 200).size();
        const auto t1 = std::chrono::steady_clock::now();
        const double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / times;
        std::printf("输入 \"%s\" %d 次: 平均 %.1f us/次（候选累计 %zu）\n",
                    a.c_str(), times, us, total);
        return 0;
    }

    std::printf("\n=== Mo 拼音查询器 ===\n");
    std::printf("输拼音看候选，输汉字反查拼音，n/p 翻页，q 退出\n\n");

    int page = 0;
    std::string last_input;
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line == "q" || line.empty()) break;

        if (line == "n") {
            if (!last_input.empty()) {
                page++;
                show_candidates(last_input, *lex, page, 20, g_sentence);
            }
            continue;
        }
        if (line == "p") {
            if (!last_input.empty()) {
                page--;
                if (page < 0) page = 0;
                show_candidates(last_input, *lex, page, 20, g_sentence);
            }
            continue;
        }

        bool is_han = false;
        for (unsigned char ch : line) {
            if (ch >= 0x80) {
                is_han = true;
                break;
            }
        }

        page = 0;
        last_input = line;
        if (is_han) {
            reverse_lookup(line, *lex);
        } else {
            show_candidates(line, *lex, page, 20, g_sentence);
        }
    }
    return 0;
}