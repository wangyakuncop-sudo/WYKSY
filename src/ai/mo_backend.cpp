#include "ai/mo_backend.h"

#include <algorithm>
#include <cstdlib>

#include "engine/cand.h"
#include "engine/lexicon.h"
#include "engine/syllable.h"
#include "logic/rerank_filter.h"

namespace mo::ai {

// ---------------------------------------------------------------- MapConfig

namespace {

std::optional<bool> parse_bool(const std::string & s) {
    if (s == "true" || s == "1" || s == "yes") return std::optional<bool>(true);
    if (s == "false" || s == "0" || s == "no") return std::optional<bool>(false);
    return std::optional<bool>();
}

}  // namespace

std::optional<bool> MapConfig::get_bool(const std::string & k) const {
    auto it = v.find(k);
    if (it == v.end()) return std::optional<bool>();
    return parse_bool(it->second);
}
std::optional<int> MapConfig::get_int(const std::string & k) const {
    auto it = v.find(k);
    if (it == v.end()) return std::optional<int>();
    try { return std::optional<int>(std::stoi(it->second)); } catch (...) { return std::optional<int>(); }
}
std::optional<double> MapConfig::get_double(const std::string & k) const {
    auto it = v.find(k);
    if (it == v.end()) return std::optional<double>();
    try { return std::optional<double>(std::stod(it->second)); } catch (...) { return std::optional<double>(); }
}
std::optional<std::string> MapConfig::get_string(const std::string & k) const {
    auto it = v.find(k);
    if (it == v.end()) return std::optional<std::string>();
    return std::optional<std::string>(it->second);
}

// ---------------------------------------------------------------- MoHost

bool MoHost::get_option(const std::string & name) const {
    auto it = options.find(name);
    return it != options.end() && it->second;
}
void MoHost::set_option(const std::string & name, bool value) { options[name] = value; }
void MoHost::set_property(const std::string & /*name*/, const std::string & /*value*/) {
    // 业务层用它给宿主传「模型结果过期」一类的标记；Mo 暂不需要
}

std::optional<std::string> MoHost::reverse_lookup(const std::string & /*dict*/, const std::string & ch) {
    // 业务层要的是「这个字的所有读音」，空格分隔。
    // 引擎侧：切出单字的拼音。Mo 的引擎是「输入 → 候选」，没有独立的反查库，
    // 这里用音节表反查：找出所有以该字为候选的音节。
    // 实用做法：交给外部注入的反查表（见 set_reverse_table）。
    if (reverse_table_) {
        auto it = reverse_table_->find(ch);
        if (it != reverse_table_->end()) return it->second;
    }
    return std::nullopt;
}

std::vector<suzu::logic::Cand> MoHost::query(const std::string & input, suzu::logic::QuerySegment seg,
                                             int max_scan, bool & ok) {
    std::vector<suzu::logic::Cand> out;
    ok = false;
    if (!lexicon_) return out;
    ok = true;
    // 第二阶段（Current）与混输（Abc）都用同一套引擎查询
    std::vector<engine::Candidate> cs;
    if (seg == suzu::logic::QuerySegment::Current) cs = engine::generate(*lexicon_, input, max_scan);
    else cs = engine::generate(*lexicon_, input, max_scan);
    for (const auto & c : cs) {
        if (static_cast<int>(out.size()) >= max_scan) break;
        suzu::logic::Cand x;
        x.text = c.text;
        x.type = c.len == 1 ? "char" : (c.len == 2 ? "phrase" : "sentence");
        x.start = 0;
        x.end = input.size();
        x.preedit = c.preedit;
        out.push_back(std::move(x));
    }
    return out;
}

// ---------------------------------------------------------------- MoBackend

suzu::logic::ScoreOutcome MoBackend::score(const std::string & ctx, const std::vector<std::string> & cands,
                                           bool allow_sync) {
    if (!on_score) {
        suzu::logic::ScoreOutcome o;
        o.ok = false;
        o.why = "no_model";
        return o;
    }
    return on_score(ctx, cands, allow_sync);
}

bool MoBackend::prepare(const std::string & ctx) { return on_prepare ? on_prepare(ctx) : false; }
bool MoBackend::is_ready() { return on_ready ? on_ready() : false; }

// ---------------------------------------------------------------- rerank

std::vector<suzu::logic::Cand> rerank(MoHost & host, suzu::logic::SessionState & st,
                                      suzu::logic::AiBackend * backend,
                                      const std::vector<suzu::logic::Cand> & cands,
                                      std::string * context_out) {
    suzu::logic::RerankFilter filter(host, st, backend);
    if (context_out) *context_out = filter.context_text();
    size_t i = 0;
    auto head = filter.begin([&]() -> std::optional<suzu::logic::Cand> {
        if (i >= cands.size()) return std::nullopt;
        return cands[i++];
    });
    std::vector<suzu::logic::Cand> out = std::move(head);
    // scan_limit 之后的候选逐个问要不要输出
    while (i < cands.size()) {
        const suzu::logic::Cand & c = cands[i++];
        if (filter.keep_tail(c)) out.push_back(c);
    }
    return out;
}

}  // namespace mo::ai
