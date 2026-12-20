// 把 engine::Candidate 和 suzu::logic::Cand 互转，跑一次 SRF 业务层重排。
//
// 为什么要这一层：engine/cand.cpp 是「按权重打分 + 排序」，而 SRF 的
// RerankFilter 做的是另一套 —— 词图、两阶段拼接、个人词频、纠错记忆、
// 上文一致性。两者不是同一件事，也不是谁替代谁：
//
//   候选池由 engine 产出（它有词库和音节切分）
//   候选的顺序由 SRF 业务层再定一遍（它有 Rime 十几年调出来的经验）
//
// 只在候选数 >= 2 时跑。单个候选中转一趟毫无意义，还多一次分配 ——
// 打字时每键都在走这条路，省下的开销是实打实的。

#pragma once

#include <string>
#include <vector>

#include "engine/cand.h"
#include "logic/shared.h"

namespace mo::ai {

// 上下文：SRF 业务层要「本会话上屏过什么」来判上文一致性。
// 为空也能跑，只是少了「刚才打了 X，现在更可能接 Y」那一层。
struct RerankCtx {
    std::vector<std::string> history;   // 本会话上屏的词，按时间正序
    std::string schema_id = "mo";
    std::string user_dir;               // SRF 会在这里找 personal_pairs 等数据
    // 宿主光标前的文字（UIA 读的）。空 = 读不到，退回 commit_history。
    // 源项目靠这个当模型上文；commit_history 残缺，只有它会让模型分变噪声。
    std::string host_context;
};

// 用 SRF 业务层重排候选。返回的 vector 可能比输入短（业务层会砍掉
// scan_limit 之后的低分候选），也可能保序不变（业务层判断不需要动）。
//
// **不接模型。** MoBackend 传 nullptr，业务层自动退化成纯统计排序 ——
// 那部分不依赖推理引擎，立即生效。模型推理留到延迟验证过再开。
std::vector<engine::Candidate> rerank_candidates(const std::vector<engine::Candidate> & in,
                                                 const std::string & input,
                                                 const RerankCtx & ctx);

// AI 重排是否开启（读 settings.ini 的 ai_rerank，环境变量可强制覆盖）。
//
// 给 TextService 用：AI 关着就别去读 UIA 上文 —— 那是跨进程调用（1~3ms），
// 白花在每次按键上。
bool rerank_enabled();

// 覆盖度安全阀：若重排结果的首位覆盖的音节数少于原首位，把原首位恢复。
// 用于防止模型被上文带偏，把只覆盖末音节的单字（如「啊」）提到整句
// 候选前面；纯函数，可直接单测。
std::vector<engine::Candidate> guard_top_coverage(
    const std::vector<engine::Candidate> & original,
    std::vector<engine::Candidate> ranked);

}  // namespace mo::ai