#include "tsf/voice_context.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace mo::tsf {

namespace {

bool parse_hms(const std::string & s, int & h, int & m, int & sec) {
    if (s.size() != 8 || s[2] != ':' || s[5] != ':') return false;
    h = (s[0] - '0') * 10 + (s[1] - '0');
    m = (s[3] - '0') * 10 + (s[4] - '0');
    sec = (s[6] - '0') * 10 + (s[7] - '0');
    return h >= 0 && h < 24 && m >= 0 && m < 60 && sec >= 0 && sec < 60;
}

// HH:MM:SS<TAB>text[<TAB>pid[<TAB>app]]
bool parse_line(const std::string & line, int64_t day_base, VoicePhrase & out) {
    std::string f[4];
    int nf = 0;
    size_t pos = 0;
    while (nf < 4) {
        const size_t t = line.find('\t', pos);
        if (t == std::string::npos) {
            f[nf++] = line.substr(pos);
            break;
        }
        f[nf++] = line.substr(pos, t - pos);
        pos = t + 1;
    }
    if (nf < 2) return false;
    while (!f[1].empty() && (f[1].back() == '\r' || f[1].back() == '\n')) f[1].pop_back();
    if (f[1].empty()) return false;
    int h = 0, m = 0, sec = 0;
    if (!parse_hms(f[0], h, m, sec)) return false;

    std::tm lt{};
    const std::time_t base = static_cast<std::time_t>(day_base);
    if (localtime_s(&lt, &base) != 0) return false;
    lt.tm_hour = h;
    lt.tm_min = m;
    lt.tm_sec = sec;
    lt.tm_isdst = -1;
    const std::time_t ts = std::mktime(&lt);
    if (ts == static_cast<std::time_t>(-1)) return false;

    out.when = static_cast<int64_t>(ts);
    out.text = f[1];
    out.pid = -1;
    if (nf >= 3 && !f[2].empty()) {
        try {
            out.pid = std::stoi(f[2]);
        } catch (...) {
            out.pid = -1;
        }
    }
    return true;
}

}  // namespace

std::wstring default_voice_phrases_dir() {
    wchar_t buf[32768];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 32768);
    if (n == 0 || n >= 32768) return L"";
    return std::wstring(buf) + L"\\YY\\phrases";
}

std::vector<VoicePhrase> recent_voice_phrases(const std::wstring & dir, int64_t now,
                                              int ttl_seconds, int pid, int days) {
    std::vector<VoicePhrase> out;
    if (dir.empty() || ttl_seconds <= 0) return out;

    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return out;

    for (int d = 0; d < (std::max)(1, days); d++) {
        const std::time_t base_t = static_cast<std::time_t>(now) - static_cast<std::time_t>(d) * 86400;
        std::tm lt{};
        if (localtime_s(&lt, &base_t) != 0) continue;
        wchar_t name[32];
        std::swprintf(name, 32, L"%04d-%02d-%02d.txt", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
        const std::filesystem::path p = std::filesystem::path(dir) / name;

        std::ifstream in(p);
        if (!in) continue;
        std::string line;
        while (std::getline(in, line)) {
            VoicePhrase vp;
            if (!parse_line(line, static_cast<int64_t>(base_t), vp)) continue;
            if (vp.when > now) continue;
            if (now - vp.when > ttl_seconds) continue;
            if (pid >= 0 && vp.pid >= 0 && vp.pid != pid) continue;
            out.push_back(std::move(vp));
        }
    }
    std::sort(out.begin(), out.end(), [](const VoicePhrase & a, const VoicePhrase & b) {
        return a.when < b.when;
    });
    return out;
}

std::string voice_context_text(const std::vector<VoicePhrase> & phrases, size_t max_phrases) {
    if (phrases.empty() || max_phrases == 0) return {};
    const size_t from = phrases.size() > max_phrases ? phrases.size() - max_phrases : 0;
    std::string out;
    for (size_t i = from; i < phrases.size(); i++) out += phrases[i].text;
    return out;
}

}  // namespace mo::tsf