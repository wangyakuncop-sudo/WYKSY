// 把 SRF 的推理引擎（suzu::Engine）接到业务层的 AiBackend 上。
//
// 上一轮把 backend 传 nullptr 试过：RerankFilter 走到 score 拿回
// ok=false 就直接 return orig，跑 2.7ms 一行都不改。**没有模型时
// 业务层等于空转** —— 想要它的排序，就必须真把模型接上。
//
// 模型权重：Suzu-UER6-PG200（52.8MB，Q8_0，6 层轻量版）的再分发；
// 本项目分发的文件名为 models/yumai/yumai.gguf + yumai.vocab.txt。
// 换 12 层高精度版（Suzu-UER12-PG100，98.2MB）只换这两个文件即可，
// 但必须**同时**换配套词表 —— 两个模型的词表不同。
//
// 线程与时限：业务层的 budget_ms 默认 40。Engine::score 自己也带
// budget_ms 参数，两边都用 40 —— 超时就返回原顺序，不会卡打字。

#pragma once

#include <memory>
#include <mutex>
#include <string>

#include "ai/mo_backend.h"

namespace suzu {
class Engine;
}

namespace mo::ai {

// 进程内唯一的推理引擎。
//
// 为什么是单例：Engine 内部常驻模型（几十 MB 权重 + 线程池），
// 每个输入框建一个会瞬间吃光内存。TSF 的多个 TextService 实例
// 共用这一个。
class EngineHolder {
public:
    static EngineHolder & instance();

    // 幂等。config 只在第一次生效。
    bool ensure(const std::string & model_path, const std::string & vocab_path,
                int budget_ms);

    bool ready() const;
    std::string status() const;

    // 给业务层的打分回调。签名和 MoBackend::on_score 一致。
    suzu::logic::ScoreOutcome score(const std::string & ctx,
                                    const std::vector<std::string> & cands,
                                    bool allow_sync);

    void shutdown();

private:
    EngineHolder() = default;
    ~EngineHolder();

    mutable std::mutex mu_;
    std::unique_ptr<suzu::Engine> engine_;
    bool inited_ = false;
    bool failed_ = false;
    std::string status_ = "not_init";
    int budget_ms_ = 40;
};

}  // namespace mo::ai