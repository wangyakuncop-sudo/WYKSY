#include "tsf/usage_log.h"

#include <cstdio>
#include <string>

namespace mo::tsf {

namespace {
// 攒够这么多条就落盘
constexpr int kFlushBatch = 32;
// 或者距上次落盘超过这么久（毫秒）—— 防止打了几个字就停、日志一直不落地
constexpr ULONGLONG kFlushMs = 30000;
}

std::string usage_log_path() {
    wchar_t buf[MAX_PATH] = {0};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::wstring dir;
    if (n > 0 && n < MAX_PATH) {
        dir = buf;
        dir += L"\\MoIME\\";
        CreateDirectoryW(dir.c_str(), nullptr);
    }
    dir += L"usage.tsv";

    // 转窄串：用户目录几乎不会有非 ASCII，真有也不影响打开
    //（fopen 对这个路径只需要能打开，路径本身不参与解析）。
    std::string out;
    out.reserve(dir.size());
    for (wchar_t w : dir) {
        out.push_back(w < 128 ? static_cast<char>(w) : '?');
    }
    return out;
}

void record_usage(const std::string & pinyin, const std::string & text, int rank, int pages,
                  size_t cands) {
    if (pinyin.empty() || text.empty()) return;

    // ---- 缓冲 ----
    //
    // 这个函数在 commit_candidate 里调用，也就是 UI 线程的热路径。
    // 实测一次 open+write+close 约 1.5ms，叠加杀毒软件实时扫描可能到 10ms+,
    // 用户会感到每次上屏都卡一下。
    //
    // 所以攒批：够 kFlushBatch 条或距上次写超过 kFlushMs 才落盘。
    // 缓冲区丢了最多丢几条日志 —— 这不是关键数据，不值得为它做 fsync。
    static std::string buf;
    static int pending = 0;
    static ULONGLONG last_flush = 0;

    SYSTEMTIME st;
    GetLocalTime(&st);
    char head[64];
    std::snprintf(head, sizeof(head), "%04d-%02d-%02d %02d:%02d:%02d",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    buf += head;
    buf += '\t';
    buf += pinyin;
    buf += '\t';
    buf += text;
    char tail[64];
    std::snprintf(tail, sizeof(tail), "\t%d\t%d\t%zu\n", rank, pages, cands);
    buf += tail;
    pending++;

    const ULONGLONG now = GetTickCount64();
    if (pending < kFlushBatch && now - last_flush < kFlushMs) return;

    const std::string p = usage_log_path();
    std::FILE * f = std::fopen(p.c_str(), "ab");
    if (!f) {
        buf.clear();
        pending = 0;
        return;
    }

    // 只在第一次写表头。用 ftell 判空比先 stat 省一次系统调用。
    std::fseek(f, 0, SEEK_END);
    if (std::ftell(f) == 0) {
        std::fputs("# MoIME \xe8\xbe\x93\xe5\x85\xa5\xe4\xb9\xa0\xe6\x83\xaf\xe6\x97\xa5\xe5\xbf\x97\n"
                   "# \xe5\x88\xb6\xe8\xa1\xa8\xe7\xac\xa6\xe5\x88\x86\xe9\x9a\x94: "
                   "time\tpinyin\ttext\trank\tpages\tcands\n"
                   "# rank 1 = top choice (no paging, no re-selection);\n"
                   "# rank > 1 = user went out of their way to pick a later one,\n"
                   "#   i.e. the top choice was WRONG. That is the useful signal.\n", f);
    }
    std::fwrite(buf.data(), 1, buf.size(), f);
    std::fclose(f);

    buf.clear();
    pending = 0;
    last_flush = now;
}


}  // namespace mo::tsf