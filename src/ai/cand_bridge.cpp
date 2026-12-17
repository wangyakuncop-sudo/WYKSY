#include "ai/cand_bridge.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <functional>
#include <cstdio>
#include <cmath>
#include <cstdlib>

#include "tsf/settings.h"

#include "ai/engine_holder.h"
#include "ai/mo_backend.h"
#include "engine/syllable.h"

namespace mo::ai {

namespace {

// 候选 → SRF Cand。src 记原下标，业务层可能新造候选（src = -1），
// 也可能只改注释（shadow），回来时要靠它找回原来的 score/consume。
//
// 🔴 start/end 是**输入串的字符偏移**，不是音节下标。
//
// 业务层用 `input.substr(c.start, c.end - c.start)` 取候选对应的那段拼音，
// 又用 `c.end == input.size()` 判断「这个词覆盖了整个输入」。
// engine::Candidate 的 start/len 是**音节下标**，单位完全不同 ——
//
// 第一版直接照搬，结果：liao（4 个字符、1 个音节）的候选 end 全是 1，
// 业务层拿 groups[4] 找「覆盖完整输入的那组」，一条都找不到，
// 于是 `skip: group<2` 直接返回原顺序 ——**重排跑 2.17ms 什么都没改**。
//
// 换算：按音节边界累加字符数。候选覆盖音节 [start, start+len)，
// 那么它对应的字符区间是「第 start 个音节的起点」到
// 「第 start+len 个音节的起点」。
std::vector<suzu::logic::Cand> to_logic(const std::vector<engine::Candidate> & in,
                                        const std::string & input) {
    // 音节边界：把输入按音节切成字符偏移。用 segment_prefix 的长度序列。
    //
    // 不能用空格切分 —— 用户可能不敲分隔符（"shenglue" 就是一个词）。
    // 这里复用引擎自己的切分，保证和 generate 看到的音节序列一致。
    std::vector<size_t> bounds;            // bounds[k] = 第 k 个音节起始字符位置
    {
        size_t pos = 0;
        const auto ps = engine::segment_prefix(input);
        for (const auto & sp : ps.done) {
            bounds.push_back(pos);
            pos += sp.len;
        }
        bounds.push_back(pos);              // 末尾边界
    }

    auto char_at = [&](size_t syl_idx) -> size_t {
        if (bounds.empty()) return 0;
        if (syl_idx >= bounds.size()) return bounds.back();
        return bounds[syl_idx];
    };

    std::vector<suzu::logic::Cand> out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); i++) {
        suzu::logic::Cand c;
        c.text = in[i].text;
        c.preedit = in[i].preedit;
        c.start = char_at(in[i].start);
        c.end = char_at(in[i].start + in[i].len);
        // quality 是业务层的归一化分数，engine 的 score 是 log 权重。
        // 不换算，让业务层看原值 —— 它内部只拿这个比大小，不看绝对值。
        c.quality = in[i].score;
        c.src = static_cast<int>(i);
        c.type = in[i].user ? "user_phrase" : "phrase";
        out.push_back(std::move(c));
    }
    return out;
}

}  // namespace

bool rerank_enabled() {
    if (const char * off = std::getenv("MO_NO_RERANK"); off && off[0] == '1') return false;
    if (const char * on = std::getenv("MO_RERANK"); on && on[0] == '1') return true;
    return mo::config::get_bool("ai_rerank", false);
}

std::vector<engine::Candidate> rerank_candidates(const std::vector<engine::Candidate> & in,
                                                 const std::string & input,
                                                 const RerankCtx & ctx) {
    // 少于两个候选没有排序可言。打字时每键都走这条路，这里省下的
    // 一次构造 + 一次 filter 初始化是实打实的。
    if (in.size() < 2) return in;

    // 默认关。
    //
    // 实测（10 个常用词 + 不相关上文「他的成绩很优秀」）：
    //   duibuqi→其  meiguanxi→喜  nihaoma→吗  zaijian→按   ← 4/10 改错
    //
    // 换成连贯上文（「我想对你说」+ duibuqi、「明天要上班」+ zaijian）
    // 则全部正确 —— 但那种情况下结果和「不重排」完全一致，也就是
    // **收益没能测出来**。
    //
    // 收益不明确、代价明确（最坏情况 4/10 被打坏），所以默认不开。
    //
    // 根因不在映射，在候选池构成：duibuqi 里 end==7 的候选共 87 条，
    // 2 个整词被 85 个只覆盖末音节 qi 的单字包围，截前 10 个时整词
    // 只占 2 席，模型在同一截断窗口里比分数对整词不利。
    // 这不是调 lam / gate 能修的，是候选分组本身的问题。
    //
    // MO_RERANK=1 打开（用于继续调优）；MO_NO_RERANK=1 强制关（优先级更高）。
    // 开关从 settings.ini 读（ai_rerank），环境变量只作开发期的强制覆盖。
    //
    // 为什么必须改成文件：输入法 DLL 被 TSF 加载进每个应用进程，那些进程
    // 的环境变量是应用启动时继承的 —— 用户不可能为「记事本」「浏览器」
    // 逐个设置 MO_RERANK。所以环境变量这条路**对真实用户完全无效**，
    // 写了等于没写。
    //
    // 优先级：MO_NO_RERANK=1（强制关，调试用） > settings.ini > 默认关。
    if (!rerank_enabled()) return in;

    Session s;
    s.input = input;
    s.schema_id = ctx.schema_id;
    // 兜底：业务层会把 llm_errors.txt / personal_pairs 等写在 user_dir，
    // 空字符串会让它无处可写（调试日志直接消失，排查时看不出任何线索）。
    s.user_dir = ctx.user_dir.empty() ? "." : ctx.user_dir;
    for (const auto & h : ctx.history) {
        suzu::logic::CommitRecord r;
        r.text = h;
        s.history.push_back(r);
    }

    suzu::logic::SessionState st;
    for (const auto & h : ctx.history) st.history.push_back(h);

    // 宿主上文开关：必须设 app_ctx=true，否则 session_context()
    // 第一行 `if (!st.app_ctx) return base;` 直接返回 commit_history，
    // 根本不会问 backend 要光标前文字。
    st.app_ctx = true;

    MoHost host(&s);

    // 🔴 ai_rerank 开关必须显式打开。
    //
    // RerankFilter 里 use_model = (llm != nullptr) && host.get_option("ai_rerank")。
    // MoHost::options 是个空 map，get_option 查不到就返回 false ——
    // 于是哪怕 backend 传进来了、模型也加载了，业务层照样认定
    // 「AI 关」，直接 return all。前面几轮「模型接上了但顺序没变」
    // 的真因就在这里（不是 NoContext，那个只会让部分输入不打分）。
    host.set_option("ai_rerank", true);

    // 注入模型后端。没有这一步，RerankFilter 拿到 ok=false 就直接
    // 返回原顺序 —— 上一轮传 nullptr 就是这个结果（2.7ms，一行没改）。
    MoBackend backend;
    bool model_ok = false;
    {
        const char * mp = std::getenv("MO_MODEL_PATH");
        const char * vp = std::getenv("MO_VOCAB_PATH");
        const std::string model_path = mp && *mp ? mp : "E:/SRF/model/suzu.gguf";
        const std::string vocab_path = vp && *vp ? vp : "E:/SRF/model/suzu.vocab.txt";
        auto & holder = EngineHolder::instance();
        model_ok = holder.ensure(model_path, vocab_path, 40);
        if (model_ok) {
            backend.on_score = [&holder](const std::string & c,
                                         const std::vector<std::string> & cands,
                                         bool allow_sync) {
                return holder.score(c, cands, allow_sync);
            };
            backend.on_ready = [&holder] { return holder.ready(); };
        }
    }
    // 宿主上文（光标前文字）—— 有才注入。没有就退回 commit_history
    //（SRF 的 ai->has_host_context() 为 false 时走这条）。
    if (!ctx.host_context.empty()) {
        const std::string hc = ctx.host_context;
        backend.on_host_context = [hc] { return hc; };
    }
    // 配置：抄 Rime 白霜 schema 里调好的值（rime_ice.custom.yaml 的
    // llm_rerank 段）。不自己编 —— 那些数字是实测调出来的。
    //
    // 不填的后果：FilterConfig::load 全部走默认值，业务层大面积关闭，
    // 跑一趟耗时 2ms 但一行都不改（本文件开头那段 off-by-one 修好之后
    // 仍然无效，一半原因也在这里）。
    {
        auto & cfg = host.mutable_config().v;
        // 2 个字母及以上才重排。单个字母不重排 —— 那时候选全是置顶字，
        // 重排只会把用户习惯的第一位搅乱。
        cfg["llm_rerank/code_pattern"] = "[a-z]{2,}";
        // 只取前 10 个候选参与重排。注释里的实测数据很关键：
        // 「正确的字常排在词库第 6 到 8 位」—— 候选给少了根本进不了重排。
        // 我们传了 142 条，业务层也会按这个值截断。
        cfg["llm_rerank/max_candidates"] = "10";
        cfg["llm_rerank/expected_length_weight"] = "0";   // 全拼
        cfg["llm_rerank/freq_beta"] = "1.5";
        cfg["llm_rerank/pair_gamma"] = "1.5";             // 个人词对融合
        cfg["llm_rerank/scan_limit"] = "80";
        cfg["llm_rerank/stage2"] = "0";                   // 不接模型，两段无意义
        // 打开业务层的 skip 原因日志（写到 user_dir/llm_errors.txt）
        if (std::getenv("MO_TRACE_RERANK")) cfg["llm_rerank/debug_latency"] = "1";
    }

    // ---- 送进业务层之前先做「均衡截断」----
    //
    // 业务层内部按 end 分组、取前 max_candidates(10) 条打分。而我们的
    // 候选池是「整词 + 大量只覆盖末音节的单字」混在一起按分数排的：
    //
    //   duibuqi 里 end==7 的有 87 条 —— 2 个整词（对不起/对不齐）
    //   + 85 个只覆盖 qi 的单字（其/起/期/气…）
    //
    // 直接取前 10 条，整词只占 2 席，剩下 8 席全是单字。模型给这 10 个打分，
    // 「其」拿了 -8.585，而「对不起」没进池、压根没分可比 —— 于是模型把
    // 「其」提到首位，用户看到「对不起 变 其」。
    //
    // 事后安全阀只能拦「没分的不许挤掉有分的」，拦不住「整词根本没进池」。
    // 所以必须在进池之前保证整词有席位。
    //
    // 做法：按 end 分桶（覆盖音节越多越靠前），桶内保持原顺序，然后
    // 轮转取——每轮从每个桶各取一条。整词桶只有 2 条，前 2 轮就取完了，
    // 剩下席位才轮到单字桶。这样整词一定进池。
    auto balanced = [](const std::vector<suzu::logic::Cand> & all,
                       size_t budget) -> std::vector<suzu::logic::Cand> {
        if (all.size() <= budget) return all;

        // end 降序：完全覆盖最先，只覆盖末音节的最后。
        std::map<size_t, std::vector<suzu::logic::Cand>, std::greater<size_t>> buckets;
        for (const auto & c : all) buckets[c.end].push_back(c);

        std::vector<suzu::logic::Cand> out;
        out.reserve(budget);
        for (size_t round = 0; out.size() < budget; round++) {
            bool any = false;
            for (auto & kv : buckets) {
                auto & g = kv.second;
                if (round < g.size()) {
                    out.push_back(g[round]);
                    any = true;
                    if (out.size() >= budget) break;
                }
            }
            if (!any) break;   // 所有桶都取空了
        }
        return out;
    };

    const auto t0 = std::chrono::steady_clock::now();
    std::string used_ctx;   // 业务层实际用的上文（调试用）
    std::vector<suzu::logic::Cand> ranked =
        rerank(host, st, model_ok ? &backend : nullptr, balanced(to_logic(in, input), 10),
               std::getenv("MO_TRACE_RERANK") ? &used_ctx : nullptr);
    if (std::getenv("MO_TRACE_RERANK")) {
        std::fprintf(stderr, "[ctx] host_len=%zu used_len=%zu used='%.60s'\n",
                     ctx.host_context.size(), used_ctx.size(), used_ctx.c_str());
    }
    const auto dt = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0).count();

    // 业务层输出可能带新造候选（src = -1）：那些我们没有对应的
    // Candidate（没有 score/consume），收了反而会让候选窗出现
    // 点不出字的项。只保留能映射回原候选的。
    std::vector<engine::Candidate> out;
    out.reserve(ranked.size());
    for (const auto & c : ranked) {
        if (c.src < 0 || static_cast<size_t>(c.src) >= in.size()) continue;
        out.push_back(in[static_cast<size_t>(c.src)]);
    }

    // 一个都没映射回来 = 业务层把候选全砍了，这不该发生；
    // 真发生了就退回原顺序，宁可排序差也不能没候选。
    if (out.empty()) return in;

    // ---- 安全阀：没打过分的不许挤掉打过分的 ----
    //
    // 实测 10 个常用词里 4 个被改错（上文「他的成绩很优秀」）：
    //
    //   duibuqi  → 对不起 变「其」      meiguanxi → 没关系 变「喜」
    //   nihaoma  → 你好吗 变「吗」       zaijian  → 再见  变「按」
    //
    // 原因：业务层按 end 分组重排。`duibuqi` 里 end==7 的有 87 条 ——
    // 2 个整串词（对不起、对不齐）加上 85 个只覆盖末音节 qi 的单字
    //（其、起、期、气…）。截前 max_candidates=10 时整词只占 2 席，
    // 模型只给这 10 个打分，于是「其」拿到 -8.585，而「对不起」没分可比。
    //
    // 门控 unified_gate_top 本该拦住：它要求新首位模型分比原首位高出
    // 门槛（short_gate 2.5）。但原首位无分时比较不成立，实测它没能
    // 把原首位拉回来（`s1 && s0` 为假就跳过换位判断，直接落到「把 base
    // 挪回首位」—— 那条没被执行，因为 order 里根本没找到 base）。
    //
    // 兜底判据：**没被模型看过的东西，不该因为模型而掉位次。**
    // 两侧都有分才允许互换。st.rerank->scores 是业务层这一轮的真实分表。
    if (st.rerank && !st.rerank->scores.empty()) {
        auto has_score = [&](const std::string & t) {
            const auto it = st.rerank->scores.find(t);
            return it != st.rerank->scores.end() && std::isfinite(it->second);
        };
        const std::string old_top = in.front().text;
        const std::string new_top = out.front().text;
        if (std::getenv("MO_TRACE_RERANK"))
            std::fprintf(stderr, "[guard] scores=%zu old=%s(%d) new=%s(%d)\n",
                         st.rerank->scores.size(), old_top.c_str(), has_score(old_top) ? 1 : 0,
                         new_top.c_str(), has_score(new_top) ? 1 : 0);
        if (new_top != old_top && !(has_score(old_top) && has_score(new_top))) {
            // 任一侧没分：不认可这次换位，把原首位提回来，其余顺序保留。
            for (size_t i = 1; i < out.size(); i++) {
                if (out[i].text == old_top) {
                    engine::Candidate keep = out[i];
                    out.erase(out.begin() + i);
                    out.insert(out.begin(), keep);
                    break;
                }
            }
        }
    }

    if (std::getenv("MO_TRACE_RERANK")) {
        {
            auto all = to_logic(in, input);
            int n7 = 0;
            std::string s7;
            for (const auto & c : all) if (c.end == input.size()) { n7++; s7 += " " + c.text; }
            std::fprintf(stderr, "[bridge] end==%zu 的有 %d 条:%s\n", input.size(), n7, s7.c_str());
        }
        std::fprintf(stderr, "[bridge] input='%s' len=%zu  first5 (start,end):",
                     input.c_str(), input.size());
        {
            auto probe = to_logic(in.size() ? std::vector<engine::Candidate>(in.begin(), in.begin() + std::min<size_t>(in.size(), 5)) : in, input);
            for (const auto & c : probe)
                std::fprintf(stderr, " %s(%zu,%zu)", c.text.c_str(), c.start, c.end);
            std::fprintf(stderr, "\n");
        }
        std::fprintf(stderr, "[rerank] in=%zu out=%zu %.2fms  top: %s -> %s\n",
                     in.size(), out.size(), dt,
                     in.front().text.c_str(), out.front().text.c_str());
        // 业务层回来的前 10 个（映射后）。和 in 的前 10 对比，
        // 一眼看出它到底动没动顺序。
        std::fprintf(stderr, "[rerank] before:");
        for (size_t i = 0; i < in.size() && i < 10; i++)
            std::fprintf(stderr, " %s", in[i].text.c_str());
        std::fprintf(stderr, "\n[rerank] after :");
        for (size_t i = 0; i < out.size() && i < 10; i++)
            std::fprintf(stderr, " %s", out[i].text.c_str());
        std::fprintf(stderr, "\n[rerank] src   :");
        for (size_t i = 0; i < ranked.size() && i < 10; i++)
            std::fprintf(stderr, " %d", ranked[i].src);
        std::fprintf(stderr, "\n");
    }
    return out;
}

}  // namespace mo::ai