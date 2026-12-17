// 触发词候选：日期 / 时间 / 星期 / ISO 8601 / 时间戳 / 中文日期。
//
// 对齐 rime 的 date_translator（rime_ice.schema.yaml 里的 date_translator 段）：
//   rq 日期   sj 时间   xq 星期   dt ISO 8601   ts 时间戳
//   rqzh 中文日期   rqen 英文日期
//
// 放在 engine 层而不是 text_service：这样 cli 和测试都能调，验证不需要装机。
// 之前这些逻辑若只写进 text_service，改一行就得编 DLL + 装机 + 手打一次才看得到。
#pragma once

#include <string>
#include <vector>

#include "engine/cand.h"

namespace mo::engine {

// 输入恰好是触发词之一时返回对应的特殊候选（consume=0，不参与拼音覆盖）；
// 否则返回空。
//
// 为什么要 consume=0：它不是拼音词，覆盖 0 个音节，
// 上屏时走 commit(text) 整串上屏而不是 commit_partial。
std::vector<Candidate> trigger_candidates(const std::string & input);

// 是否存在该触发词（测试用，免得依赖具体时间值）。
bool is_trigger(const std::string & input);

}  // namespace mo::engine
