// AI 重排接入：把 Mo 的输入法状态接到 SRF 的业务层（core/logic）。
//
// 分两块：
//   MoHost    实现 suzu::logic::SessionHost —— 把「当前输入、上屏历史、候选、词库反查」
//             翻译成业务层要的东西。业务层不关心底下是 Rime 还是我们的引擎。
//   MoBackend 实现 suzu::logic::AiBackend —— 业务层要打分、要生成时，转给推理引擎。
//
// 业务层（SRF core/logic，18 个源文件）是纯 C++，零 librime 依赖，直接复用：
// 统一排序、词图、两阶段拼接、中英混输、个人词频、纠错记忆全在里面。
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/lexicon.h"
#include "logic/ai_backend.h"
#include "logic/candidate.h"
#include "logic/host.h"
#include "logic/shared.h"

namespace mo::ai {

// 一个输入框会话的状态（业务层要用）
struct Session {
    std::string input;                       // 当前拼音串
    std::vector<suzu::logic::CommitRecord> history;   // 本会话上屏的词
    std::string user_dir;                    // 用户目录（落盘用）
    std::string schema_id = "mo";
    // 引擎给的候选（业务层要在此基础上重排）
    std::vector<suzu::logic::Cand> cands;
};

// 配置读取：业务层要读 llm_rerank/* 一类的键。这里用一张扁平表。
class MapConfig : public suzu::logic::ConfigReader {
public:
    std::unordered_map<std::string, std::string> v;
    std::optional<bool> get_bool(const std::string & k) const override;
    std::optional<int> get_int(const std::string & k) const override;
    std::optional<double> get_double(const std::string & k) const override;
    std::optional<std::string> get_string(const std::string & k) const override;
};

// SessionHost 实现：业务层通过它读输入状态、查词库反查、查候选
class MoHost : public suzu::logic::SessionHost {
public:
    explicit MoHost(Session * s) : s_(s) {}

    std::string schema_id() const override { return s_->schema_id; }
    const suzu::logic::ConfigReader & config() const override { return cfg_; }
    bool get_option(const std::string & name) const override;
    void set_option(const std::string & name, bool value) override;
    void set_property(const std::string & name, const std::string & value) override;
    std::string input() const override { return s_->input; }
    std::vector<suzu::logic::CommitRecord> commit_history() const override { return s_->history; }
    std::optional<std::string> commit_text() const override { return std::nullopt; }
    std::string user_dir() const override { return s_->user_dir; }
    std::string shared_dir() const override { return s_->user_dir; }
    bool is_weasel() const override { return false; }
    // 词库反查：单字的全部读音（业务层判同音、判模糊音用）
    std::optional<std::string> reverse_lookup(const std::string & dict, const std::string & ch) override;
    // 翻译器查询：第二阶段拼句子、中英混输用
    std::vector<suzu::logic::Cand> query(const std::string & input, suzu::logic::QuerySegment seg, int max_scan,
                                         bool & ok) override;

    MapConfig & mutable_config() { return cfg_; }
    const MapConfig & cfg() const { return cfg_; }

    // 选项表（业务层读写）
    std::unordered_map<std::string, bool> options;

    // 引擎词库：业务层查候选用（第二阶段拼句子、中英混输）
    void set_lexicon(std::shared_ptr<engine::Lexicon> lex) { lexicon_ = std::move(lex); }
    // 反查表：字 → 全部读音（空格分隔）。业务层判同音、判模糊音用。
    void set_reverse_table(std::shared_ptr<std::unordered_map<std::string, std::string>> t) {
        reverse_table_ = std::move(t);
    }

private:
    Session * s_;
    MapConfig cfg_;
    std::shared_ptr<engine::Lexicon> lexicon_;
    std::shared_ptr<std::unordered_map<std::string, std::string>> reverse_table_;
};

// 推理后端实现：把业务层的打分/生成请求转给引擎
// 引擎未接入时全部返回「不支持」，业务层会退化成不用模型的排序。
class MoBackend : public suzu::logic::AiBackend {
public:
    suzu::logic::ScoreOutcome score(const std::string & ctx, const std::vector<std::string> & cands,
                                    bool allow_sync) override;
    bool prepare(const std::string & ctx) override;
    bool is_ready() override;

    double budget_ms() const override { return budget_ms_; }
    void set_budget_ms(double v) override { budget_ms_ = v; }
    long long timeouts() const override { return timeouts_; }
    std::string status() override { return R"({"enabled":true,"ready":false})"; }

    // 推理引擎的回调：外部接上真模型后设置
    std::function<suzu::logic::ScoreOutcome(const std::string &, const std::vector<std::string> &, bool)> on_score;
    std::function<bool(const std::string &)> on_prepare;
    std::function<bool()> on_ready;

    // ---- 宿主上文（光标前文字）----
    //
    // 源项目（SRF）用 UIA/COM 读光标前的真实文字当模型上文，我们之前只
    // 有 commit_history（本次会话上屏过的词）。commit_history 残缺 ——
    // 聊天窗口里没经过输入法上屏的字它看不到。
    //
    // 没有真实上文，模型分近乎噪声 → 越改越差（v100 那轮实测）。
    //
    // on_host_context 由外层注入（cursor_hook），返回「光标前的文字」。
    // 设了这个回调 → has_host_context() 才为 true，SRF 才会用它。
    std::function<std::string()> on_host_context;

    bool has_host_context() const override { return static_cast<bool>(on_host_context); }
    std::optional<std::string> llm_context() override {
        if (!on_host_context) return std::nullopt;
        const std::string t = on_host_context();
        if (t.empty()) return std::nullopt;
        return t;
    }

private:
    double budget_ms_ = 40;
    long long timeouts_ = 0;
};

// 把 SRF 的 RerankFilter 跑一遍：给候选，让它重排。
// 词库（Lexicon）由外部给；AiBackend 可为空（不重排时业务层按原顺序返回）。
std::vector<suzu::logic::Cand> rerank(MoHost & host, suzu::logic::SessionState & st,
                                      suzu::logic::AiBackend * backend,
                                      const std::vector<suzu::logic::Cand> & cands,
                                      std::string * context_out = nullptr);

}  // namespace mo::ai
