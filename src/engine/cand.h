// 候选生成与排序：把输入的拼音串变成候选词列表。
//
// 两条路：
//   整词路径   音节序列在词库里整段命中 → 直接出候选（最快）
//   拼接路径   整句按词图搜索：每个音节位置尝试所有可能的词，
//              用「词权重 × 长度奖励」的乘积打分，取最优切分
//
// 排序公式（初版，M1 之后按手感调）：
//   score = log(weight) * 1.0 + consume * 0.6 + user_bonus
//   consume 是这个词覆盖的音节数——长的词靠前，这样打 jintian 出「今天」而不是「斤」
#pragma once

#include <string>
#include <vector>

#include "engine/lexicon.h"
#include "engine/syllable.h"

namespace mo::engine {

// 一个候选
struct Candidate {
    std::string text;              // 词
    std::string preedit;           // 预编辑（拼音，空格分隔）
    size_t consume = 0;            // 覆盖的音节数
    double score = 0;
    bool user = false;
    // 整句拼接时：这个词在句子里的位置与长度（单候选时 start=0, len=consume）
    size_t start = 0, len = 0;
};

// 生成候选。input 是原始拼音（可含撇号与空格），返回按分数降序的候选。
// max_cands 上限，默认 20。
std::vector<Candidate> generate(const Lexicon & lex, const std::string & input, int max_cands = 20);

// 整句搜索：返回最优切分的候选序列（每个元素是一个词），用于整句输入
std::vector<Candidate> generate_sentence(const Lexicon & lex, const std::string & input, int max_cands = 20);

}  // namespace mo::engine
