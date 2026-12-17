#include "engine/trigger.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

namespace mo::engine {

namespace {

// 常见触发词 + 序号。和 rime 的 date_translator 配置一致。
struct Trigger {
    const char * key;
    int kind;
};
constexpr Trigger kTriggers[] = {
    {"rq", 0}, {"sj", 1}, {"xq", 2}, {"dt", 3}, {"ts", 4}, {"rqzh", 5}, {"rqen", 6},
};

int kind_of(const std::string & input) {
    for (const auto & t : kTriggers)
        if (input == t.key) return t.kind;
    return -1;
}

// 阿拉伯数字转中文数字（只用到年/月/日，1~4 位）。
void zh_num(int n, char * o, size_t cap) {
    static const char * kD[] = {"〇", "一", "二", "三", "四", "五", "六", "七", "八", "九"};
    if (cap == 0) return;
    o[0] = 0;
    auto cat = [&](const char * s) {
        const size_t l = strlen(o);
        if (l + strlen(s) < cap) strcat(o, s);
    };
    if (n >= 1000) {
        char tmp[16];
        snprintf(tmp, sizeof(tmp), "%d", n);
        for (const char * q = tmp; *q; q++)
            if (*q >= '0' && *q <= '9') cat(kD[*q - '0']);
    } else if (n >= 100) {
        const int h = n / 100, r = n % 100;
        if (h > 1) cat(kD[h]);
        cat("百");
        if (r > 0) {
            if (r < 10) cat("零");
            else if (r / 10 > 1) cat(kD[r / 10]);
            if (r % 10 > 0) cat(kD[r % 10]);
        }
    } else if (n >= 10) {
        if (n / 10 > 1) cat(kD[n / 10]);
        cat("十");
        if (n % 10 > 0) cat(kD[n % 10]);
    } else if (n > 0) {
        cat(kD[n]);
    }
}

}  // namespace

bool is_trigger(const std::string & input) { return kind_of(input) >= 0; }

std::vector<Candidate> trigger_candidates(const std::string & input) {
    const int kind = kind_of(input);
    if (kind < 0) return {};

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[128] = {0};
    static const char * kWkZh[] = {"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"};
    static const char * kWkEn[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday",
                                   "Friday", "Saturday"};

    switch (kind) {
    case 0:   // rq：2026-12-15
        snprintf(buf, sizeof(buf), "%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
        break;
    case 1:   // sj：23:40
        snprintf(buf, sizeof(buf), "%02d:%02d", st.wHour, st.wMinute);
        break;
    case 2:   // xq：星期二
        snprintf(buf, sizeof(buf), "%s", kWkZh[(st.wDayOfWeek % 7 + 7) % 7]);
        break;
    case 3:   // dt：ISO 8601
        snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d+08:00", st.wYear, st.wMonth,
                 st.wDay, st.wHour, st.wMinute, st.wSecond);
        break;
    case 4: { // ts：unix 时间戳
        // 🔴 必须用 UTC。SystemTimeToFileTime 把入参当 UTC —— 传 GetLocalTime
        // 拿到的本地时间进去，算出来的 unix 时间戳会差一个时区（实测 +8h）。
        SYSTEMTIME sutc{};
        GetSystemTime(&sutc);
        FILETIME ft{};
        SystemTimeToFileTime(&sutc, &ft);
        ULARGE_INTEGER ul{};
        ul.LowPart = ft.dwLowDateTime;
        ul.HighPart = ft.dwHighDateTime;
        // FILETIME = 100ns 自 1601-01-01；Unix epoch 是 1970-01-01
        const unsigned long long unix = (ul.QuadPart / 10000000ULL) - 11644473600ULL;
        snprintf(buf, sizeof(buf), "%llu", unix);
        break;
    }
    case 5: { // rqzh：二〇二六年十二月十五日
        char y[32], m[16], d[16];
        zh_num(st.wYear, y, sizeof(y));
        zh_num(st.wMonth, m, sizeof(m));
        zh_num(st.wDay, d, sizeof(d));
        snprintf(buf, sizeof(buf), "%s年%s月%s日", y, m, d);
        break;
    }
    case 6:   // rqen：12/15/2026
        snprintf(buf, sizeof(buf), "%02d/%02d/%04d", st.wMonth, st.wDay, st.wYear);
        break;
    default:
        return {};
    }

    if (!buf[0]) return {};
    Candidate c;
    c.text = buf;
    c.preedit = input;
    c.consume = 0;     // 不是拼音候选，不参与音节覆盖
    c.score = 1e9;     // 置顶
    c.user = false;
    return {c};
}

}  // namespace mo::engine
