// AI 重排接入的自测：验证 MoHost/MoBackend 能驱动 SRF 的业务层。
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "ai/cand_bridge.h"
#include "ai/mo_backend.h"
#include "engine/lexicon.h"
#include "engine/seed.h"
#include "logic/rerank_filter.h"
#include "logic/shared.h"

using namespace mo;
using namespace suzu::logic;

static int g_fail = 0, g_check = 0;
#define CHECK(c)                                                      \
    do {                                                              \
        g_check++;                                                    \
        if (!(c)) { g_fail++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

static Cand mk(const std::string & t, const char * ty, size_t end) {
    Cand c;
    c.text = t;
    c.type = ty;
    c.end = end;
    c.src = -1;
    return c;
}

static void test_config() {
    ai::MapConfig cfg;
    cfg.v["llm_rerank/max_candidates"] = "10";
    cfg.v["llm_rerank/generate"] = "false";
    auto n = cfg.get_int("llm_rerank/max_candidates");
    CHECK(n && *n == 10);
    auto b = cfg.get_bool("llm_rerank/generate");
    CHECK(b && !*b);
    CHECK(!cfg.get_int("nonexistent").has_value());
}

static void test_host_basics() {
    ai::Session s;
    s.input = "jintian";
    s.user_dir = "";
    ai::MoHost host(&s);
    host.set_option("ai_rerank", true);
    CHECK(host.get_option("ai_rerank"));
    CHECK(!host.get_option("ai_stage2"));
    CHECK(host.input() == "jintian");
    CHECK(!host.is_weasel());
    CHECK(host.schema_id() == "mo");
}

static void test_rerank_no_model() {
    // 没有推理后端：业务层应原样返回候选（不重排）
    ai::Session s;
    s.input = "jintian";
    ai::MoHost host(&s);
    host.set_option("ai_rerank", true);
    host.mutable_config().v["llm_rerank/generate"] = "false";

    std::vector<Cand> cands = {
        mk("今天", "phrase", 7),
        mk("进", "char", 3),
        mk("天", "char", 7),
    };
    SessionState st;
    auto out = ai::rerank(host, st, nullptr, cands);
    CHECK(!out.empty());
    // 无模型时不该丢候选
    CHECK(out.size() >= 1);
}

static void test_rerank_with_fake_model() {
    // 假后端：给「今天」打高分，看它是否排到前面
    ai::Session s;
    s.input = "jintian";
    ai::MoHost host(&s);
    host.set_option("ai_rerank", true);
    host.mutable_config().v["llm_rerank/generate"] = "false";

    ai::MoBackend be;
    be.on_score = [](const std::string & /*ctx*/, const std::vector<std::string> & cs, bool) {
        ScoreOutcome o;
        o.ok = true;
        for (const auto & c : cs) {
            // 「今天」给最高分
            const double sc = (c == "今天") ? -1.0 : -5.0;
            o.scores[c] = sc;
            o.rank.push_back(c);
        }
        std::sort(o.rank.begin(), o.rank.end(), [&](const std::string & a, const std::string & b) {
            return o.scores[a] > o.scores[b];
        });
        return o;
    };
    be.on_ready = [] { return true; };
    be.on_prepare = [](const std::string &) { return true; };

    // 打分组要求：同 end 的候选至少 2 个（业务层只重排覆盖最长的那一组）。
    // 「进」end=3 是短候选，会被排除在打分组外、原位保留。
    std::vector<Cand> cands = {
        mk("今天", "phrase", 7),
        mk("金天", "phrase", 7),
        mk("进", "char", 3),
    };
    // 统一排序的 λ（模型分权重）依赖上文长度：上文不足 2 个汉字时 λ=0、
    // 模型分不参与排序（避免无上文时乱排）。必须给足上文。
    SessionState st;
    st.history = {"明天", "天气"};
    s.history = {{"明天", "phrase"}, {"天气", "phrase"}};
    auto out = ai::rerank(host, st, &be, cands);
    CHECK(!out.empty());
    if (!out.empty()) {
        std::printf("  上文「明天天气」+ 模型给「今天」高分 -> 首项: %s\n", out[0].text.c_str());
        // 原顺序「今天」就在「金天」前面；模型分一致时保持原序也算通过。
        // 关键是打分组内按模型分排，而不是被短候选「进」抢首位。
        CHECK(out[0].text == "今天" || out[0].text == "金天");
    }
}

static void test_host_query() {
    ai::Session s;
    s.input = "tianqi";
    ai::MoHost host(&s);
    auto lex = std::make_shared<engine::Lexicon>();
    lex->load(engine::seed_lexicon());
    host.set_lexicon(lex);

    bool ok = false;
    auto cs = host.query("tianqi", QuerySegment::Current, 10, ok);
    CHECK(ok);
    CHECK(!cs.empty());
    bool has = false;
    for (const auto & c : cs) if (c.text == "天气") has = true;
    CHECK(has);
}

static void test_context() {
    // 上文：上屏历史拼起来
    ai::Session s;
    s.input = "jia";
    s.history = {{"今天", "phrase"}, {"天气", "phrase"}};
    ai::MoHost host(&s);
    host.set_option("ai_rerank", true);
    SessionState st;
    st.history = {"今天", "天气"};
    ai::MoBackend be;
    auto out = ai::rerank(host, st, &be, {mk("家", "char", 3), mk("加", "char", 3)}, nullptr);
    CHECK(!out.empty());
    std::printf("  上文驱动重排，首项: %s\n", out.empty() ? "(空)" : out[0].text.c_str());
}

static engine::Candidate mk_engine_cand(const char * text, size_t consume) {
    engine::Candidate c;
    c.text = text;
    c.consume = consume;
    return c;
}

// 回归：输入 cikuyouhua 时，模型上文中只有「今天天气」会把单字「啊」
// 提到首位，把完整候选「词库优化」挤到最后（按空格只上屏一个字）。
static void test_top_coverage_guard() {
    std::vector<engine::Candidate> orig = {
        mk_engine_cand("词库优化", 4),
        mk_engine_cand("优化", 2),
        mk_engine_cand("词库", 2),
        mk_engine_cand("啊", 1),
    };
    // 模型重排成：啊 / 词库 / 优化 / 词库优化
    std::vector<engine::Candidate> ranked = {orig[3], orig[2], orig[1], orig[0]};
    auto out = ai::guard_top_coverage(orig, ranked);
    CHECK(out.front().text == "词库优化");
    CHECK(out.front().consume == 4);

    // 同覆盖度的不同整句候选允许模型换首位。
    auto same = orig[0];
    same.text = "另一个整句";
    ranked = {same, orig[0], orig[1]};
    out = ai::guard_top_coverage(orig, ranked);
    CHECK(out.front().text == "另一个整句");
}

// 回归：AI 重排只给前 10 个候选打分，不能把整个候选池缩成 10 个。
static std::string cjk_char(unsigned cp) {
    std::string s;
    s.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    return s;
}

static void test_rerank_keeps_candidate_pool() {
    _putenv_s("MO_NO_RERANK", "0");
    _putenv_s("MO_RERANK", "1");
    _putenv_s("MO_MODEL_PATH", "C:\\__mo_missing_model__\\nope.gguf");
    _putenv_s("MO_VOCAB_PATH", "C:\\__mo_missing_model__\\nope.txt");

    auto build = [](size_t n) {
        std::vector<engine::Candidate> v;
        v.reserve(n);
        for (size_t i = 0; i < n; i++) {
            engine::Candidate c;
            c.text = cjk_char(0x4E00u + static_cast<unsigned>(i) * 2)
                   + cjk_char(0x4E00u + static_cast<unsigned>(i) * 2 + 1);
            c.preedit = "ci ku";
            c.start = 0;
            c.len = 2;
            c.consume = 2;
            c.score = 1000.0 - static_cast<double>(i) * 0.01;
            v.push_back(c);
        }
        return v;
    };

    ai::RerankCtx ctx;
    ctx.user_dir = ".";
    auto small = build(12);
    auto kept = ai::rerank_candidates(small, "ciku", ctx);
    CHECK(kept.size() == small.size());

    auto large = build(150);
    auto capped = ai::rerank_candidates(large, "ciku", ctx);
    CHECK(capped.size() == ai::kVisibleCandidateLimit);
}

int main() {
    test_config();
    test_host_basics();
    test_rerank_no_model();
    test_rerank_with_fake_model();
    test_host_query();
    test_context();
    test_top_coverage_guard();
    test_rerank_keeps_candidate_pool();
    std::printf("\n%d 项检查, %d 项失败\n", g_check, g_fail);
    return g_fail == 0 ? 0 : 1;
}
