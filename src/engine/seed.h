// 种子词库：M1 阶段验证引擎用。
// 正式词库（M2）从公开语料统计生成，格式是自有的 mo.dict。
//
// 这里只放最常用的字词，够验证「切分 → 查库 → 出候选 → 排序」整条链路。
#pragma once

#include <vector>

#include "engine/lexicon.h"

namespace mo::engine {

// 内置种子词库：常用单字 + 高频双字/多字词
std::vector<Entry> seed_lexicon();

}  // namespace mo::engine
