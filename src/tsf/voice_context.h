// 近期已确认语音短语 → 拼音 AI 重排的补充上文。
//
// 数据来源就是 YY 的 PhraseSink（%LOCALAPPDATA%\YY\phrases\YYYY-MM-DD.txt），
// 只读最近 TTL 内的几条。约束：
//   · 只收注入成功的短语（PhraseSink 的语义）；
//   · 新记录带目标进程 pid，别的窗口说的内容不串进来；
//   · 旧格式没有 pid 时仍可用（只有时间与文本），但同样受 TTL 限制；
//   · TTL 很短（默认 30 分钟），不拿几天前的语音硬拼上下文。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mo::tsf {

struct VoicePhrase {
    std::string text;
    int pid = -1;          // 目标进程；旧格式没有
    int64_t when = 0;      // Unix 秒（本地时间换算）
};

// 解析指定日期目录下最近 days 天的短语文件，返回 TTL 内、按时间正序的短语。
// now 用 Unix 秒；ttl_seconds 内的才保留。pid >= 0 时只保留该进程（以及无 pid 的旧记录）。
std::vector<VoicePhrase> recent_voice_phrases(const std::wstring & dir, int64_t now,
                                              int ttl_seconds, int pid, int days = 2);

// 把最近 max_phrases 条拼成一段纯文本（直接相连，和 SRF 的 history 处理一致）。
std::string voice_context_text(const std::vector<VoicePhrase> & phrases, size_t max_phrases);

// 默认目录 %LOCALAPPDATA%\YY\phrases
std::wstring default_voice_phrases_dir();

}  // namespace mo::tsf