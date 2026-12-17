#include "ai/engine_holder.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "logic/ai_backend.h"
#include "runtime/engine.h"

namespace mo::ai {

EngineHolder & EngineHolder::instance() {
    // 故意不析构：DLL 卸载时如果有推理线程还在跑，析构会崩。
    // 进程退出让 OS 回收，比在 DllMain 里 join 线程安全。
    static EngineHolder * h = new EngineHolder();
    return *h;
}

EngineHolder::~EngineHolder() = default;

bool EngineHolder::ensure(const std::string & model_path,
                          const std::string & vocab_path, int budget_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    if (inited_) return !failed_;
    inited_ = true;
    budget_ms_ = budget_ms > 0 ? budget_ms : 40;

    if (model_path.empty()) {
        failed_ = true;
        status_ = "no_model_path";
        return false;
    }
    {
        FILE * f = nullptr;
        if (fopen_s(&f, model_path.c_str(), "rb") != 0 || !f) {
            failed_ = true;
            status_ = "model_missing:" + model_path;
            return false;
        }
        fclose(f);
    }

    suzu::EngineConfig cfg;
    cfg.model_path = model_path;
    cfg.vocab_path = vocab_path;
    cfg.max_candidates = 16;
    cfg.context_chars = 30;
    // 不开启候选生成（gen_beam = 0）：那需要雾凇的 cn_dicts 目录，
    // 而且它造的词要过 glyph_guard 才敢上屏。先把「打分重排」这一步
    // 跑通 —— 那已经能解决「正确字排在第 6~8 位出不来」的问题。
    cfg.gen_beam = 0;

    engine_ = std::make_unique<suzu::Engine>();
    engine_->set_config(cfg);
    engine_->set_enabled(true);

    // 预热：模型加载是异步的，第一次 score 必然返回 Loading。
    //
    // 在真实输入法里这不是问题 —— 进程常驻，用户打第一个字时模型多半
    // 已经加载完。但 mo_cli 每次都是新进程，永远等不到加载完成，
    // 于是「接了模型但一直 loading」，根本没法验证。
    //
    // 这里用 budget_ms <= 0（一直等到算完，官方注释说是给测试与工具用的）
    // 跑一次空打分，把模型逼进 Ready。之后正常请求走 40ms 预算。
    // 只在 MO_WARMUP=1 时做 —— 装机时不该同步等几百毫秒。
    if (std::getenv("MO_WARMUP")) {
        // 轮询等加载完成。Engine 的加载是后台线程做的，第一次 score 只会
        // 拿到 Loading。这里显式等到 Ready 或失败，才能验证后续请求。
        {
            const auto t0 = std::chrono::steady_clock::now();
            while (engine_->state() == suzu::EngineState::Loading) {
                const auto el = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - t0).count();
                if (el > 8000) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (std::getenv("MO_TRACE_ENGINE"))
                std::fprintf(stderr, "[engine] load state=%s after %.0fms\n",
                             suzu::state_name(engine_->state()),
                             std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() - t0).count());
        }
        // 至少 2 个候选 —— 只传 1 个会命中 FewCandidates 直接返回，
        // 模型根本不加载（第一版就是这样，预热「成功」了但还是 loading）。
        suzu::ScoreResult warm = engine_->score(
            "这是一段用来预热的测试上文", {"预热测试", "预热测试二", "预热测试三"},
            // 用 10000 而不是 0 —— engine.h 的注释写「budget<=0 表示一直等到
            // 算完」，但 engine.cpp:738 的实现是 t0 + 0ms，等于立刻超时。
            // 注释和代码不符，按实际行为走：给一个大到够加载的预算。
            10000.0);
        status_ = std::string("warm:") + suzu::score_reason(warm.status);
        if (std::getenv("MO_TRACE_ENGINE"))
            std::fprintf(stderr, "[engine] warmup -> %s (scored=%zu)\n",
                         suzu::score_reason(warm.status), warm.scores.size());
    }

    status_ = "inited";
    if (std::getenv("MO_TRACE_ENGINE")) {
        std::fprintf(stderr, "[engine] model=%s vocab=%s budget=%dms\n",
                     model_path.c_str(), vocab_path.c_str(), budget_ms_);
    }
    return true;
}

bool EngineHolder::ready() const {
    std::lock_guard<std::mutex> lk(mu_);
    return engine_ != nullptr && !failed_;
}

std::string EngineHolder::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    return status_;
}

suzu::logic::ScoreOutcome EngineHolder::score(const std::string & ctx,
                                              const std::vector<std::string> & cands,
                                              bool allow_sync) {
    suzu::logic::ScoreOutcome out;
    if (std::getenv("MO_TRACE_ENGINE")) {
        std::fprintf(stderr, "[engine] score called: cands=%zu ctx=%zu sync=%d\n",
                     cands.size(), ctx.size(), allow_sync ? 1 : 0);
        std::fprintf(stderr, "[engine] recv:");
        for (size_t i = 0; i < cands.size() && i < 12; i++)
            std::fprintf(stderr, " %s", cands[i].c_str());
        std::fprintf(stderr, "\n");
    }
    // 业务层传 allow_sync=false 表示「只接受已有缓存，别现场等」。
    // 这种情况下给一个极短预算（1ms），Engine 自己会命中缓存或立刻超时。
    const double budget = allow_sync ? static_cast<double>(budget_ms_) : 1.0;

    std::unique_ptr<suzu::Engine> * ep = nullptr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!engine_) {
            out.ok = false;
            out.why = "no_engine";
            return out;
        }
        ep = &engine_;
    }

    suzu::ScoreResult r;
    {
        // Engine::score 内部带时限，这里不需要额外锁 —— 但它不是线程安全的，
        // 而 TSF 可能在多个输入框之间并发调用，所以仍然串行化。
        std::lock_guard<std::mutex> lk(mu_);
        if (!engine_) {
            out.ok = false;
            out.why = "no_engine";
            return out;
        }
        r = engine_->score(ctx, cands, budget);
    }

    if (r.status != suzu::ScoreStatus::Ok) {
        out.ok = false;
        const char * why = suzu::score_reason(r.status);
        out.why = why && *why ? why : "score_failed";
        if (std::getenv("MO_TRACE_ENGINE"))
            std::fprintf(stderr, "[engine] score fail: %s (cands=%zu ctx=%zu)\n",
                         out.why.c_str(), cands.size(), ctx.size());
        return out;
    }

    out.ok = true;
    // cands 与 scores 对齐。按分数降序，同分保持原顺序（stable）。
    std::vector<std::pair<double, size_t>> idx;
    idx.reserve(r.cands.size());
    for (size_t i = 0; i < r.cands.size() && i < r.scores.size(); i++)
        idx.emplace_back(r.scores[i], i);
    std::stable_sort(idx.begin(), idx.end(),
                     [](const auto & a, const auto & b) { return a.first > b.first; });
    for (const auto & p : idx) {
        out.rank.push_back(r.cands[p.second]);
        out.scores[r.cands[p.second]] = p.first;
    }
    // 模型只给前 N 个打分。剩下的必须原序补在 rank 末尾，
    // 否则业务层会以为候选被砍了（它按 rank 全量重排）。
    for (const auto & c : cands) {
        if (out.scores.find(c) == out.scores.end()) out.rank.push_back(c);
    }

    if (std::getenv("MO_TRACE_ENGINE")) {
        std::fprintf(stderr, "[engine] score ok: %zu/%zu scored, top=%s cache=%d\n",
                     r.scores.size(), cands.size(),
                     out.rank.empty() ? "" : out.rank.front().c_str(),
                     r.cache_hit ? 1 : 0);
        std::fprintf(stderr, "[engine] scores:");
        for (size_t i = 0; i < out.rank.size() && i < 8; i++)
            std::fprintf(stderr, " %s=%.3f", out.rank[i].c_str(), out.scores[out.rank[i]]);
        std::fprintf(stderr, "\n");
    }
    return out;
}

void EngineHolder::shutdown() {
    std::lock_guard<std::mutex> lk(mu_);
    engine_.reset();
    status_ = "shutdown";
}

}  // namespace mo::ai