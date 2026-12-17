#ifndef MO_TSF_USAGE_LOG_H
#define MO_TSF_USAGE_LOG_H

#include <windows.h>

#include <string>

namespace mo::tsf {

// 输入习惯日志。
//
// 记什么、为什么：
//
//   时间 / 拼音 / 上屏文字 / 候选位次 / 总页数 / 候选总数
//
// 「候选位次」是核心。位次 1 = 首选，说明引擎猜对了；位次 >1 说明用户
// 翻了页或按了数字键去选别的 —— **首选错了**。这是最诚实的质量信号，
// 比任何语料频率统计都直接：它记录的是「这个人、这一台机器上、刚才那一刻」
// 引擎判断失败的实例。
//
// 有了这份数据，两件以前做不到的事就有了依据：
//   1. 把高频且常被改选的词补进个人词库（不用等用户手动「学习」）
//   2. 定位系统性错序 —— 某个拼音的首选长期被改选，说明权重算错了，
//      是引擎问题不是个人习惯问题
//
// 为什么落在 %LOCALAPPDATA% 而不是 %APPDATA%：输入习惯是本机运行数据，
// 不该跟漫游配置同步到别的机器（会让另一台机器的排序被这台影响）。
void record_usage(const std::string & pinyin, const std::string & text, int rank, int pages,
                  size_t cands);

// 日志路径，给诊断/分析脚本用。
std::string usage_log_path();

}  // namespace mo::tsf

#endif  // MO_TSF_USAGE_LOG_H