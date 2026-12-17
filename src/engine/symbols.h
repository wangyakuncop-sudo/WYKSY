// 符号表（v 模式）。数据在 symbols_data.cpp，来自参考源 rime-schema/symbols_v.yaml。
//
// 用法：敲 v + 组名，如 vfh 出符号表、vjt 出箭头、vxq 出象棋。
// 返回指向组内符号列表的指针；key 不认识返回 nullptr。
#pragma once

#include <string>
#include <vector>

#include "engine/cand.h"

namespace mo::engine {

const std::vector<std::string> * symbols_for(const std::string & key);
bool is_symbol_key(const std::string & key);

// 生成符号候选：input 命中某个组名时返回该组的符号候选（consume=0 整串上屏）。
// 否则返回空。
std::vector<Candidate> symbol_candidates(const std::string & input);

}  // namespace mo::engine
