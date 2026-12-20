// mo_dict_sync —— 把 YY 已确认的语音短语同步进 MoIME 个人词库。
//
// 它是 voice_to_dict.py 的原生版本：不依赖 Python，也不依赖 mo_cli.exe。
// 设计目标：
//   · 幂等：按「目标信用 - 已计信用」的增量写，重复运行不重复加权；
//   · 安全：user.mo 锁 + 读最新 + 原子替换；损坏文件绝不覆盖；
//   · 可撤销：写前快照 user.mo / 状态，--undo 恢复上一次；
//   · 可被 YY 调用：--json 输出一行结果，--status 不加载词库。
//
// 状态文件 voice_sync.state 与 tools/voice_to_dict.py 共用同一格式：
//   # MoIME voice sync state v1
//   # last_sync=2026-12-19T...
//   # last_result=phrases=3,add=5,update=0,skip=0
//   词<TAB>已计入的语音信用
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <iterator>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/lexicon.h"
#include "engine/syllable.h"
#include "engine/seed.h"
#include "userdict/store.h"

using mo::engine::Entry;
using mo::engine::Lexicon;

namespace {

// 权重尺度与打字学习对齐：
//   打字一次上屏 +8（text_service.cpp / voice_to_dict.py 的 kLearnDelta）；
//   一句「已确认且跨句重复」的语音 ≈ 3 次手动选词 = +24；
//   上限 30 次选词 = +240。
// 旧实现是 300/句、上限 3000（≈ 375 次选词），语音会长期压过打字证据。
// 新词建条权重仍用 1200，和打字学新词一致。
constexpr double kBaseDelta = 24.0;   // 3 * 8
constexpr double kMaxTotal = 240.0;   // 30 * 8
constexpr double kNewBase = 1200.0;
constexpr int kMinSentences = 2;
constexpr int kMinSentHan = 4;

struct Options {
    std::wstring phrases_dir;
    std::wstring user_mo;
    std::wstring state;
    std::wstring dict_dir;
    std::wstring since;
    std::wstring pending;
    bool dry_run = false;
    bool json = false;
    bool quiet = false;
    bool undo = false;
    bool status = false;
    bool help = false;
    bool since_bad = false;
    // 手工新增词（新词入口）：--add 词 [--pinyin "zhang san"] [--weight 2000]
    bool add_mode = false;
    std::wstring add_word;
    std::wstring add_pinyin;
    double add_weight = 2000.0;
};

struct Phrase {
    int64_t when = 0;
    std::string text;
};

struct State {
    std::map<std::string, double> credits;
    std::string last_sync;
    std::string last_result;
    std::string last_check;
};

std::string json_escape(const std::string & s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof(b), "\\u%04x", c);
                    o += b;
                } else {
                    o += static_cast<char>(c);
                }
        }
    }
    return o;
}

void print_json_error(const std::string & msg) {
    std::printf("{\"ok\":false,\"error\":\"%s\"}\n", json_escape(msg).c_str());
}

// ---- 时间 ----
bool parse_date(const std::string & s, int & y, int & mo, int & d) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
    mo = (s[5] - '0') * 10 + (s[6] - '0');
    d = (s[8] - '0') * 10 + (s[9] - '0');
    return y > 1970 && mo >= 1 && mo <= 12 && d >= 1 && d <= 31;
}

bool parse_hms(const std::string & s, int & h, int & m, int & sec) {
    if (s.size() != 8 || s[2] != ':' || s[5] != ':') return false;
    h = (s[0] - '0') * 10 + (s[1] - '0');
    m = (s[3] - '0') * 10 + (s[4] - '0');
    sec = (s[6] - '0') * 10 + (s[7] - '0');
    return h >= 0 && h < 24 && m >= 0 && m < 60 && sec >= 0 && sec < 60;
}

bool local_time(int y, int mo, int d, int h, int m, int sec, int64_t & out) {
    std::tm t{};
    t.tm_year = y - 1900;
    t.tm_mon = mo - 1;
    t.tm_mday = d;
    t.tm_hour = h;
    t.tm_min = m;
    t.tm_sec = sec;
    t.tm_isdst = -1;
    const std::time_t v = std::mktime(&t);
    if (v == static_cast<std::time_t>(-1)) return false;
    out = static_cast<int64_t>(v);
    return true;
}

std::string iso_now() {
    const std::time_t now = std::time(nullptr);
    std::tm lt{};
    localtime_s(&lt, &now);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d", lt.tm_year + 1900,
                  lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec);
    return buf;
}

// --since：1d / 12h / 30m / YYYY-MM-DD。0 表示不过滤。
bool parse_since(const std::string & raw, int64_t & since) {
    since = 0;
    if (raw.empty()) return true;
    std::string s = raw;
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (s.back() == 'd' || s.back() == 'h' || s.back() == 'm') {
        char * end = nullptr;
        const long n = std::strtol(s.c_str(), &end, 10);
        if (!end || *end != s.back() || n < 0) return false;
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        const int64_t unit = s.back() == 'd' ? 86400 : s.back() == 'h' ? 3600 : 60;
        since = now - static_cast<int64_t>(n) * unit;
        return since > 0;
    }
    int y = 0, mo = 0, d = 0;
    if (parse_date(s, y, mo, d) && local_time(y, mo, d, 0, 0, 0, since)) return true;
    if (s.size() >= 19 && parse_date(s.substr(0, 10), y, mo, d)) {
        int h = 0, m = 0, sec = 0;
        if (parse_hms(s.substr(11, 8), h, m, sec) &&
            local_time(y, mo, d, h, m, sec, since))
            return true;
    }
    return false;
}

// ---- 短语目录 ----
std::vector<Phrase> load_phrases(const std::wstring & dir, int64_t since) {
    std::vector<Phrase> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return out;

    std::vector<std::filesystem::path> files;
    for (const auto & de : std::filesystem::directory_iterator(dir, ec)) {
        if (!de.is_regular_file()) continue;
        const std::string name = de.path().filename().string();
        if (name.size() == 14 && name.compare(4, 1, "-") == 0 && name.compare(7, 1, "-") == 0 &&
            name.compare(10, 4, ".txt") == 0) {
            files.push_back(de.path());
        }
    }
    std::sort(files.begin(), files.end());

    for (const auto & p : files) {
        int y = 0, mo = 0, d = 0;
        if (!parse_date(p.filename().string().substr(0, 10), y, mo, d)) continue;
        std::ifstream in(p);
        if (!in) continue;
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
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
            if (nf < 2 || f[1].empty()) continue;
            int h = 0, m = 0, sec = 0;
            int64_t when = 0;
            if (parse_hms(f[0], h, m, sec) && local_time(y, mo, d, h, m, sec, when)) {
                if (since > 0 && when < since) continue;
            }
            Phrase ph;
            ph.when = when;
            ph.text = f[1];
            out.push_back(std::move(ph));
        }
    }
    return out;
}

// ---- UTF-8 / 汉字切分 ----
// 与 voice_to_dict.py 的 DP 分词一致：优先覆盖字数最多，其次词数最少。
struct Seg {
    int covered = 0;
    int words = 0;
    std::vector<std::string> parts;
};

// 返回一串连续汉字段的 UTF-8 字符（每个元素是一个汉字）。
std::vector<std::string> split_han(const std::string & text) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < text.size()) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        size_t n = 1;
        if (c >= 0xF0) n = 4;
        else if (c >= 0xE0) n = 3;
        else if (c >= 0xC0) n = 2;
        if (i + n > text.size()) break;
        unsigned cp = 0;
        if (n == 3) cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
                         (static_cast<unsigned char>(text[i + 2]) & 0x3F);
        if (cp >= 0x4E00 && cp <= 0x9FFF) out.push_back(text.substr(i, n));
        i += n;
    }
    return out;
}

std::string join_from(const std::vector<std::string> & cps, size_t from, size_t n) {
    std::string w;
    for (size_t i = 0; i < n && from + i < cps.size(); i++) w += cps[from + i];
    return w;
}

std::vector<std::string> segment_sentence(const std::vector<std::string> & cps,
                                          const Lexicon & lex) {
    const size_t n = cps.size();
    std::vector<Seg> dp(n + 1);
    std::vector<bool> valid(n + 1, false);
    dp[n] = Seg{};
    valid[n] = true;
    for (size_t i = n; i-- > 0;) {
        Seg best;
        bool have = false;
        if (valid[i + 1]) {   // 跳过一个字：不参与加权，但允许跨过去
            best = dp[i + 1];
            have = true;
        }
        for (size_t size = 2; size <= 4; size++) {
            if (i + size > n) break;
            if (!valid[i + size]) continue;
            const std::string w = join_from(cps, i, size);
            if (!lex.contains(w)) continue;
            Seg cur = dp[i + size];
            cur.covered += static_cast<int>(size);
            cur.words += 1;
            cur.parts.insert(cur.parts.begin(), w);
            if (!have || cur.covered > best.covered ||
                (cur.covered == best.covered && cur.words < best.words)) {
                best = std::move(cur);
                have = true;
            }
        }
        if (have) {
            dp[i] = std::move(best);
            valid[i] = true;
        }
    }
    if (!valid[0]) return {};
    return dp[0].parts;
}

// 从整句中抽词：连续的汉字段分别做 DP，句内去重由调用方做。
//
// novel_out（可选）收集 DP 没覆盖到的连续汉字段（2–4 字）。这些多半是
// 词库没有的新人名/术语；只写待确认列表，不直接进 user.mo（避免把
// 识别错字当成新词）。
std::vector<std::string> extract_words(const std::string & text, const Lexicon & lex,
                                       std::vector<std::string> * novel_out = nullptr) {
    std::vector<std::string> out;
    if (novel_out) novel_out->clear();
    std::vector<std::string> cps;
    auto flush = [&]() {
        if (cps.size() >= 2) {
            const auto parts = segment_sentence(cps, lex);
            out.insert(out.end(), parts.begin(), parts.end());

            if (novel_out) {
                // 用「按顺序匹配 part」回推覆盖区间——DP 的 parts 是顺序的，
                // 遇到对不上就跳过未覆盖的字。
                std::vector<bool> covered(cps.size(), false);
                size_t pos = 0;
                for (const auto & part : parts) {
                    const size_t plen = split_han(part).size();
                    if (plen == 0) continue;
                    while (pos + plen <= cps.size() && join_from(cps, pos, plen) != part) pos++;
                    if (pos + plen <= cps.size() && join_from(cps, pos, plen) == part) {
                        for (size_t k = 0; k < plen; k++) covered[pos + k] = true;
                        pos += plen;
                    }
                }
                size_t i = 0;
                while (i < cps.size()) {
                    if (covered[i]) {
                        i++;
                        continue;
                    }
                    size_t j = i;
                    while (j < cps.size() && !covered[j]) j++;
                    const size_t len = j - i;
                    if (len >= 2 && len <= 4) novel_out->push_back(join_from(cps, i, len));
                    i = j;
                }
            }
        }
        cps.clear();
    };
    size_t i = 0;
    int total_han = 0;
    while (i < text.size()) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        size_t n = 1;
        if (c >= 0xF0) n = 4;
        else if (c >= 0xE0) n = 3;
        else if (c >= 0xC0) n = 2;
        if (i + n > text.size()) break;
        unsigned cp = 0;
        if (n == 3) cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
                         (static_cast<unsigned char>(text[i + 2]) & 0x3F);
        if (cp >= 0x4E00 && cp <= 0x9FFF) {
            cps.push_back(text.substr(i, n));
            total_han++;
        } else {
            flush();
        }
        i += n;
    }
    flush();
    if (total_han < kMinSentHan) {
        if (novel_out) novel_out->clear();
        return {};
    }
    return out;
}


// ---- 状态文件 ----
State read_state(const std::wstring & path) {
    State st;
    std::ifstream in(path);
    if (!in) return st;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line[0] == '#') {
            std::string body = line.substr(1);
            const size_t eq = body.find('=');
            if (eq == std::string::npos) continue;
            std::string k = body.substr(0, eq);
            std::string v = body.substr(eq + 1);
            while (!k.empty() && (k.front() == ' ' || k.front() == '\t')) k.erase(k.begin());
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
            if (k == "last_sync") st.last_sync = v;
            else if (k == "last_result") st.last_result = v;
            else if (k == "last_check") st.last_check = v;
            continue;
        }
        const size_t t = line.find('\t');
        if (t == std::string::npos) continue;
        try {
            st.credits[line.substr(0, t)] = std::stod(line.substr(t + 1));
        } catch (...) {
        }
    }
    return st;
}

std::string state_text(const State & st) {
    std::string s = "# MoIME voice sync state v1\n";
    if (!st.last_sync.empty()) s += "# last_sync=" + st.last_sync + "\n";
    if (!st.last_result.empty()) s += "# last_result=" + st.last_result + "\n";
    for (const auto & kv : st.credits) {
        char b[64];
        std::snprintf(b, sizeof(b), "\t%.6f\n", kv.second);
        s += kv.first;
        s += b;
    }
    return s;
}

bool write_text_atomic(const std::wstring & path, const std::string & bytes) {
    const std::wstring tmp = path + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
                             std::to_wstring(GetTickCount64());
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                          nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const BOOL w = WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &wrote, nullptr);
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!w || wrote != bytes.size()) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

bool write_state(const std::wstring & path, const State & st) {
    return write_text_atomic(path, state_text(st));
}


// ---- 文件快照（撤销用）----
bool file_exists(const std::wstring & p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool copy_atomic(const std::wstring & src, const std::wstring & dst) {
    const std::wstring tmp = dst + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
                             std::to_wstring(GetTickCount64());
    if (!CopyFileW(src.c_str(), tmp.c_str(), FALSE)) return false;
    for (int i = 0; i < 20; i++) {
        if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        Sleep(15);
    }
    DeleteFileW(tmp.c_str());
    return false;
}

bool write_marker(const std::wstring & p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                          nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

// ---- 词库 ----
std::unique_ptr<Lexicon> load_base(const std::wstring & dict_dir, const std::wstring & user_mo) {
    auto lex = std::make_unique<Lexicon>();
    std::vector<Entry> all;
    size_t dict_entries = 0;
    for (const wchar_t * name : {L"mo.mo", L"word.mo"}) {
        std::vector<Entry> es;
        const std::wstring p = dict_dir + L"\\" + name;
        if (mo::userdict::read_entries(p, es)) {
            dict_entries += es.size();
            all.insert(all.end(), es.begin(), es.end());
        }
    }
    if (dict_entries == 0) {
        // 只有 seed 不能当词库用：那会让几乎所有语音词都查不到拼音/切不出词。
        lex.reset();
        return nullptr;
    }
    auto seed = mo::engine::seed_lexicon();
    all.insert(all.end(), seed.begin(), seed.end());
    lex->load(std::move(all));
    // 个人词也参与切分（和 voice_to_dict.py 通过 mo_cli --has 看到的一致）。
    mo::userdict::reload_into(user_mo, *lex);
    return lex;
}

std::string exe_dir() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p = buf;
    const size_t cut = p.find_last_of(L"\\/");
    if (cut != std::wstring::npos) p.resize(cut + 1);
    return mo::userdict::to_utf8(p);
}

std::wstring exe_dir_w() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p = buf;
    const size_t cut = p.find_last_of(L"\\/");
    if (cut != std::wstring::npos) p.resize(cut + 1);
    return p;
}

// ---- 崩溃恢复 / 新词入口 ----

std::string read_raw(const std::wstring & p) {
    std::ifstream in(std::filesystem::path(p), std::ios::binary);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// 恢复「user.mo 已写、状态还没写」时被杀掉的同步。
//
// 写盘顺序（有事务文件时）：
//   1. 写 user.mo.txn / state.txn
//   2. 原子替换 user.mo
//   3. 原子替换 state
//   4. 删除 .txn
// 只要 user.mo 内容仍等于 user.mo.txn，就说明第 2 步已完成；此时把
// state.txn 补成正式状态再删事务文件。若 user.mo 不是那个内容（比如第 2
// 步之前就崩了，或其它进程又改过），丢弃事务文件，让本次同步重新计算。
// 调用方必须已持有 user.mo 锁。
bool recover_journal(const Options & o) {
    const std::wstring ut = o.user_mo + L".txn";
    const std::wstring stx = o.state + L".txn";
    const bool ue = file_exists(ut);
    const bool se = file_exists(stx);
    if (!ue && !se) return true;

    if (ue && se) {
        const std::string expect = read_raw(ut);
        const std::string cur = read_raw(o.user_mo);
        if (!expect.empty() && expect == cur) {
            if (!copy_atomic(stx, o.state)) return false;
        }
    }
    DeleteFileW(ut.c_str());
    DeleteFileW(stx.c_str());
    return true;
}

std::string pinyin_join(const std::vector<std::string> & py) {
    std::string s;
    for (size_t i = 0; i < py.size(); i++) {
        if (i) s += ' ';
        s += py[i];
    }
    return s;
}

// 手工 --pinyin：空格分隔的若干段；每段再走引擎切分（支持连写）。
bool parse_pinyin_arg(const std::string & raw, std::vector<std::string> & out) {
    size_t i = 0;
    while (i < raw.size()) {
        while (i < raw.size() && (raw[i] == ' ' || raw[i] == '\t')) i++;
        if (i >= raw.size()) break;
        size_t j = i;
        while (j < raw.size() && raw[j] != ' ' && raw[j] != '\t') j++;
        const std::string tok = raw.substr(i, j - i);
        i = j;
        const auto plans = mo::engine::segment(tok);
        if (!plans.empty() && !plans.front().empty()) {
            for (const auto & sp : plans.front()) out.push_back(sp.syl.text);
            continue;
        }
        mo::engine::Syllable sy{};
        if (mo::engine::match_syllable(tok, 0, &sy) != tok.size()) return false;
        out.push_back(sy.text);
    }
    return !out.empty();
}

// 推导一个纯汉字词的拼音：
//   1. 词库里有整词读音，直接用；
//   2. 否则逐字查单字读音：只接受「该字只有一个读音」的情况；
//      多音字（重、行、长…）交给 --pinyin 人工确认，不猜。
bool derive_pinyin(const std::string & word, const Lexicon & lex,
                   std::vector<std::string> & py, std::string & err) {
    const auto cps = split_han(word);
    if (cps.empty() || join_from(cps, 0, cps.size()) != word) {
        err = "只支持纯汉字词";
        return false;
    }
    if (cps.size() > 16) {
        err = "词太长（最多 16 个汉字）";
        return false;
    }
    for (const auto & r : lex.readings(word)) {
        if (r.size() == cps.size()) {
            py = r;
            return true;
        }
    }
    py.clear();
    for (const auto & cp : cps) {
        std::vector<std::vector<std::string>> uniq;
        for (const auto & r : lex.readings(cp)) {
            if (r.size() != 1) continue;
            bool dup = false;
            for (const auto & u : uniq) {
                if (u == r) {
                    dup = true;
                    break;
                }
            }
            if (!dup) uniq.push_back(r);
        }
        if (uniq.empty()) {
            err = "字「" + cp + "」在词库里没有读音";
            return false;
        }
        if (uniq.size() > 1) {
            err = "字「" + cp + "」是多音字，请用 --pinyin 指定（候选：" + uniq[0][0];
            for (size_t k = 1; k < uniq.size() && k < 4; k++) err += " / " + uniq[k][0];
            err += "）";
            return false;
        }
        py.push_back(uniq[0][0]);
    }
    if (py.size() != cps.size()) {
        err = "推导出的音节数与汉字数不一致";
        return false;
    }
    return true;
}

int run_add(const Options & o) {
    if (o.add_word.empty()) {
        if (o.json) print_json_error("--add 缺少词");
        else std::fprintf(stderr, "--add 缺少词\n");
        return 2;
    }
    const std::string word = mo::userdict::to_utf8(o.add_word);
    if (word.empty()) {
        if (o.json) print_json_error("词为空");
        else std::fprintf(stderr, "词为空\n");
        return 2;
    }
    auto lex = load_base(o.dict_dir, o.user_mo);
    if (!lex) {
        if (o.json) print_json_error("找不到词库 mo.mo/word.mo");
        else std::fprintf(stderr, "找不到词库 mo.mo/word.mo\n");
        return 1;
    }

    std::vector<std::string> py;
    std::string err;
    if (!o.add_pinyin.empty()) {
        if (!parse_pinyin_arg(mo::userdict::to_utf8(o.add_pinyin), py)) {
            if (o.json) print_json_error("--pinyin 无法切分成合法音节");
            else std::fprintf(stderr, "--pinyin 无法切分成合法音节\n");
            return 2;
        }
        const auto cps = split_han(word);
        if (cps.empty() || join_from(cps, 0, cps.size()) != word) {
            if (o.json) print_json_error("只支持纯汉字词");
            else std::fprintf(stderr, "只支持纯汉字词\n");
            return 2;
        }
        if (py.size() != cps.size()) {
            if (o.json) print_json_error("拼音音节数与汉字数不一致");
            else std::fprintf(stderr, "拼音音节数（%zu）与汉字数（%zu）不一致\n", py.size(),
                              cps.size());
            return 2;
        }
    } else if (!derive_pinyin(word, *lex, py, err)) {
        if (o.json) print_json_error(err);
        else std::fprintf(stderr, "无法自动推导拼音：%s\n", err.c_str());
        return 2;
    }

    std::vector<Entry> entries;
    bool changed = false, existed = false;
    {
        mo::userdict::Lock lk(o.user_mo);
        if (!lk.ok()) {
            if (o.json) print_json_error("拿不到 user.mo 锁");
            else std::fprintf(stderr, "拿不到 user.mo 锁\n");
            return 1;
        }
        if (!mo::userdict::read_entries(o.user_mo, entries)) {
            if (o.json) print_json_error("user.mo 损坏，拒绝覆盖");
            else std::fprintf(stderr, "user.mo 损坏，拒绝覆盖\n");
            return 1;
        }
        bool found = false;
        for (auto & e : entries) {
            if (e.word != word || e.py != py) continue;
            found = true;
            existed = true;
            if (!e.user) {
                e.user = true;
                changed = true;
            }
            if (o.add_weight > e.weight) {
                e.weight = o.add_weight;
                changed = true;
            }
            break;
        }
        if (!found) {
            Entry e;
            e.word = word;
            e.py = py;
            e.weight = o.add_weight;
            e.user = true;
            e.touched = false;
            entries.push_back(std::move(e));
            changed = true;
        }
        if (changed && !o.dry_run) {
            if (!mo::userdict::write_entries_atomic(o.user_mo, entries, true)) {
                if (o.json) print_json_error("写 user.mo 失败");
                else std::fprintf(stderr, "写 user.mo 失败\n");
                return 1;
            }
        }
    }

    const std::string pys = pinyin_join(py);
    if (o.json) {
        std::printf(
            "{\"ok\":true,\"add\":true,\"changed\":%s,\"existed\":%s,\"dry_run\":%s,"
            "\"word\":\"%s\",\"pinyin\":\"%s\",\"weight\":%.1f}\n",
            changed ? "true" : "false", existed ? "true" : "false", o.dry_run ? "true" : "false",
            json_escape(word).c_str(), json_escape(pys).c_str(), o.add_weight);
    } else if (o.dry_run) {
        std::printf("--dry-run：%s %s -> %s（权重 %.0f）%s\n", existed ? "已有词条" : "将新增",
                    word.c_str(), pys.c_str(), o.add_weight, changed ? "" : "（无变化）");
    } else {
        std::printf(changed ? "已写入：%s（%s，权重 %.0f）\n"
                            : "词条已存在且权重不低，没有改动：%s（%s）\n",
                    word.c_str(), pys.c_str(), o.add_weight);
    }
    return 0;
}

// 合并/清理待确认新词表。已在词库（含本次新加）的词自动移出。
// fresh: word -> (pinyin or "?", 出现句数)。out_count 返回当前表里新候选数。
bool update_pending(const Options & o, const Lexicon & lex,
                    const std::map<std::string, std::pair<std::string, int>> & fresh,
                    size_t & out_count) {
    std::map<std::string, std::pair<std::string, int>> merged;
    std::ifstream in(std::filesystem::path(o.pending));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::string f[3];
        int nf = 0;
        size_t pos = 0;
        while (nf < 3) {
            const size_t t = line.find('\t', pos);
            if (t == std::string::npos) {
                f[nf++] = line.substr(pos);
                break;
            }
            f[nf++] = line.substr(pos, t - pos);
            pos = t + 1;
        }
        if (nf < 3 || f[0].empty()) continue;
        int count = 0;
        try {
            count = std::stoi(f[2]);
        } catch (...) {
            count = 0;
        }
        if (lex.contains(f[0])) continue;   // 用户已确认/已在词库
        merged[f[0]] = {f[1], count};
    }
    in.close();   // 必须关掉：Windows 上删除/替换打开的文件会失败
    for (const auto & kv : fresh) {
        if (lex.contains(kv.first)) continue;
        auto it = merged.find(kv.first);
        if (it == merged.end()) {
            merged[kv.first] = kv.second;
        } else {
            if (it->second.first == "?" && kv.second.first != "?") it->second.first = kv.second.first;
            if (kv.second.second > it->second.second) it->second.second = kv.second.second;
        }
    }
    out_count = merged.size();
    if (merged.empty()) {
        if (file_exists(o.pending)) DeleteFileW(o.pending.c_str());
        return true;
    }
    std::vector<std::pair<std::string, std::pair<std::string, int>>> rows(merged.begin(),
                                                                         merged.end());
    std::sort(rows.begin(), rows.end(), [](const auto & a, const auto & b) {
        if (a.second.second != b.second.second) return a.second.second > b.second.second;
        return a.first < b.first;
    });
    std::string text = "# MoIME voice pending v1\n";
    text += "# 待确认新词；确认后运行：mo_dict_sync --add 词 --pinyin \"...\"\n";
    text += "# 词<TAB>推导拼音（? = 多音/缺字，需人工指定）<TAB>出现句数\n";
    for (const auto & r : rows) {
        text += r.first;
        text += '\t';
        text += r.second.first;
        text += '\t';
        text += std::to_string(r.second.second);
        text += '\n';
    }
    return write_text_atomic(o.pending, text);
}

void print_help() {
    std::printf(
        "mo_dict_sync —— 把 YY 已确认的语音短语同步进 MoIME 个人词库\n"
        "\n"
        "用法：mo_dict_sync [选项]\n"
        "  --phrases-dir DIR   短语目录（默认 %%LOCALAPPDATA%%\\YY\\phrases）\n"
        "  --user-mo PATH      user.mo 路径（默认 %%APPDATA%%\\MoIME\\user.mo）\n"
        "  --state PATH        同步状态（默认 %%APPDATA%%\\MoIME\\voice_sync.state）\n"
        "  --dict-dir DIR      词库目录（默认 exe 同目录，需 mo.mo/word.mo）\n"
        "  --since 1d|12h|30m|YYYY-MM-DD  只处理该时间之后的短语\n"
        "  --dry-run           只报告，不写文件\n"
        "  --json              stdout 只输出一行 JSON（给 YY 调用）\n"
        "  --status            只读状态（不加载词库）\n"
        "  --undo              恢复上一次同步前的 user.mo / 状态\n"
        "  --add WORD          手工新增一个词（新词入口；--pinyin 省略时从词库\n"
        "                      整词读音或单字唯一读音推导）\n"
        "  --pinyin 'p y'      给 --add 指定拼音（空格分隔或连写）\n"
        "  --weight W          --add 的初始权重（默认 2000）\n"
        "  --pending PATH      待确认新词列表（默认状态文件 + .pending）\n"
        "  -h, --help          本帮助\n");
}

bool take_value(int argc, char ** argv, int & i, const char * name, std::wstring & out) {
    if (std::strcmp(argv[i], name) != 0) return false;
    if (i + 1 >= argc) return false;
    // 中文参数（--add 张四 / --pinyin / 带中文的路径）在 Windows 上 argv 是
    // 当前 ANSI 代码页（GBK），按 UTF-8 解会乱码。用宽字符命令行取真正的值。
    int n = 0;
    LPWSTR * wargv = CommandLineToArgvW(GetCommandLineW(), &n);
    if (wargv && i + 1 < n) {
        out = wargv[i + 1];
        LocalFree(wargv);
    } else {
        if (wargv) LocalFree(wargv);
        const std::string v = argv[++i];
        out.assign(v.begin(), v.end());
        int wlen = MultiByteToWideChar(CP_UTF8, 0, v.c_str(), -1, nullptr, 0);
        if (wlen > 0) {
            out.resize(static_cast<size_t>(wlen));
            MultiByteToWideChar(CP_UTF8, 0, v.c_str(), -1, out.data(), wlen);
            while (!out.empty() && out.back() == L'\0') out.pop_back();
        }
        return true;
    }
    i++;
    return true;
}


Options parse_args(int argc, char ** argv) {
    Options o;
    o.phrases_dir = mo::userdict::default_phrases_dir();
    o.user_mo = mo::userdict::default_user_mo_path();
    o.state = mo::userdict::default_meta_dir();
    if (!o.state.empty()) o.state += L"\\voice_sync.state";
    o.dict_dir = exe_dir_w();
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "-h") || !std::strcmp(argv[i], "--help")) {
            o.help = true;
        } else if (!std::strcmp(argv[i], "--dry-run")) {
            o.dry_run = true;
        } else if (!std::strcmp(argv[i], "--json")) {
            o.json = true;
            o.quiet = true;
        } else if (!std::strcmp(argv[i], "--quiet")) {
            o.quiet = true;
        } else if (!std::strcmp(argv[i], "--status")) {
            o.status = true;
        } else if (!std::strcmp(argv[i], "--undo")) {
            o.undo = true;
        } else if (take_value(argc, argv, i, "--add", o.add_word)) {
            o.add_mode = true;
        } else if (take_value(argc, argv, i, "--pinyin", o.add_pinyin)) {
        } else if (!std::strcmp(argv[i], "--weight") && i + 1 < argc) {
            o.add_weight = std::atof(argv[++i]);
        } else if (take_value(argc, argv, i, "--phrases-dir", o.phrases_dir)) {
        } else if (take_value(argc, argv, i, "--user-mo", o.user_mo)) {
        } else if (take_value(argc, argv, i, "--state", o.state)) {
        } else if (take_value(argc, argv, i, "--dict-dir", o.dict_dir)) {
        } else if (take_value(argc, argv, i, "--since", o.since)) {
        } else if (take_value(argc, argv, i, "--pending", o.pending)) {
        } else {
            std::fprintf(stderr, "未知参数：%s\n", argv[i]);
            o.help = true;
        }
    }
    // 没显式给 --pending 时放在状态文件旁边（测试用临时 state 时不会写到真实 APPDATA）。
    if (o.pending.empty() && !o.state.empty()) o.pending = o.state + L".pending";
    return o;
}

}  // namespace

int main(int argc, char ** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    Options o = parse_args(argc, argv);
    if (o.help) {
        print_help();
        return 0;
    }
    if (o.add_mode) return run_add(o);
    if (o.user_mo.empty()) {
        if (o.json) print_json_error("取不到 user.mo 路径（APPDATA 缺失）");
        else std::fprintf(stderr, "取不到 user.mo 路径（APPDATA 缺失）\n");
        return 1;
    }
    if (o.state.empty()) {
        if (o.json) print_json_error("取不到状态文件路径");
        else std::fprintf(stderr, "取不到状态文件路径\n");
        return 1;
    }

    const std::wstring undo_user = o.user_mo + L".voice.undo";
    const std::wstring undo_user_absent = undo_user + L".absent";
    const std::wstring undo_state = o.state + L".voice.undo";
    const std::wstring undo_state_absent = undo_state + L".absent";
    auto has_undo = [&] { return file_exists(undo_user) || file_exists(undo_user_absent); };

    if (o.status) {
        State st = read_state(o.state);
        if (o.json) {
            std::printf(
                "{\"ok\":true,\"last_sync\":\"%s\",\"last_result\":\"%s\",\"undo\":%s,"
                "\"user_mo\":\"%s\"}\n",
                json_escape(st.last_sync).c_str(), json_escape(st.last_result).c_str(),
                has_undo() ? "true" : "false", json_escape(mo::userdict::to_utf8(o.user_mo)).c_str());
        } else {
            std::printf("上次同步：%s\n", st.last_sync.empty() ? "(无)" : st.last_sync.c_str());
            std::printf("上次结果：%s\n",
                        st.last_result.empty() ? "(无)" : st.last_result.c_str());
            std::printf("可撤销：%s\n", has_undo() ? "是" : "否");
        }
        return 0;
    }

    if (o.undo) {
        mo::userdict::Lock lk(o.user_mo);
        if (!lk.ok()) {
            if (o.json) print_json_error("拿不到 user.mo 锁");
            else std::fprintf(stderr, "拿不到 user.mo 锁\n");
            return 1;
        }
        if (!recover_journal(o)) {
            if (o.json) print_json_error("恢复上次同步的事务失败");
            else std::fprintf(stderr, "恢复上次同步的事务失败\n");
            return 1;
        }
        if (!has_undo() && !file_exists(undo_state) && !file_exists(undo_state_absent)) {
            if (o.json) print_json_error("没有可撤销的同步");
            else std::fprintf(stderr, "没有可撤销的同步\n");
            return 1;
        }
        bool ok = true;
        if (file_exists(undo_user_absent)) {
            if (!DeleteFileW(o.user_mo.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) ok = false;
        } else if (file_exists(undo_user)) {
            if (!copy_atomic(undo_user, o.user_mo)) ok = false;
        }
        if (file_exists(undo_state_absent)) {
            if (!DeleteFileW(o.state.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) ok = false;
        } else if (file_exists(undo_state)) {
            if (!copy_atomic(undo_state, o.state)) ok = false;
        }
        if (ok) {
            DeleteFileW(undo_user.c_str());
            DeleteFileW(undo_user_absent.c_str());
            DeleteFileW(undo_state.c_str());
            DeleteFileW(undo_state_absent.c_str());
        }
        if (o.json) {
            std::printf("{\"ok\":%s,\"undone\":%s}\n", ok ? "true" : "false", ok ? "true" : "false");
        } else {
            std::printf(ok ? "已撤销上一次语音词库同步。\n" : "撤销失败。\n");
        }
        return ok ? 0 : 1;
    }

    int64_t since = 0;
    if (!parse_since(mo::userdict::to_utf8(o.since), since)) {
        if (o.json) print_json_error("--since 格式不对");
        else std::fprintf(stderr, "--since 格式不对（例：1d / 12h / 30m / 2026-12-19）\n");
        return 2;
    }

    if (o.phrases_dir.empty()) {
        if (o.json) print_json_error("取不到短语目录（LOCALAPPDATA 缺失）");
        else std::fprintf(stderr, "取不到短语目录（LOCALAPPDATA 缺失）\n");
        return 1;
    }
    const auto phrases = load_phrases(o.phrases_dir, since);
    if (!o.quiet) std::printf("短语 %zu 条\n", phrases.size());

    auto lex = load_base(o.dict_dir, o.user_mo);
    if (!lex) {
        if (o.json) print_json_error("找不到词库 mo.mo/word.mo");
        else std::fprintf(stderr, "找不到词库 mo.mo/word.mo（--dict-dir %s）\n",
                          mo::userdict::to_utf8(o.dict_dir).c_str());
        return 1;
    }

    std::unordered_map<std::string, int> cnt;
    std::unordered_map<std::string, int> novel_cnt;
    for (const auto & ph : phrases) {
        std::unordered_set<std::string> seen;
        std::vector<std::string> novel;
        for (const auto & w : extract_words(ph.text, *lex, &novel)) seen.insert(w);
        for (const auto & w : seen) cnt[w]++;

        // DP 没覆盖到的连续片段：多半是词库外的新词。先不进词库，
        // 只按跨句次数进待确认列表（调用方后面写 pending 文件）。
        std::unordered_set<std::string> nseen;
        for (const auto & w : novel) {
            if (lex->contains(w)) continue;
            nseen.insert(w);
        }
        for (const auto & w : nseen) novel_cnt[w]++;
    }
    std::vector<std::pair<std::string, int>> picks;
    for (const auto & kv : cnt) {
        if (kv.second >= kMinSentences) picks.emplace_back(kv.first, kv.second);
    }
    std::sort(picks.begin(), picks.end(), [](const auto & a, const auto & b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });

    // 待确认新词：能自动推导出拼音的给出拼音，多音/缺字用 '?' 提示。
    std::map<std::string, std::pair<std::string, int>> pending_new;
    for (const auto & kv : novel_cnt) {
        if (kv.second < kMinSentences) continue;
        std::vector<std::string> py;
        std::string derr;
        const bool ok = derive_pinyin(kv.first, *lex, py, derr);
        pending_new[kv.first] = {ok ? pinyin_join(py) : std::string("?"), kv.second};
    }

    if (!o.quiet) {
        std::printf("值得加权的词（跨 >=%d 句）：%zu 个\n", kMinSentences, picks.size());
        for (size_t i = 0; i < picks.size() && i < 30; i++) {
            std::printf("  %-12s 出现 %d 句 -> +%.0f\n", picks[i].first.c_str(), picks[i].second,
                        (std::min)(kMaxTotal, kBaseDelta * picks[i].second));
        }
    }

    // 预读一次（无锁）来决定哪些词需要从基础词库反查拼音。
    std::vector<Entry> preview;
    if (!mo::userdict::read_entries(o.user_mo, preview)) {
        if (o.json) print_json_error("user.mo 损坏，拒绝覆盖");
        else std::fprintf(stderr, "user.mo 损坏，拒绝覆盖（请先检查/恢复 .bak）\n");
        return 1;
    }
    auto has_word = [&](const std::vector<Entry> & es, const std::string & w) {
        for (const auto & e : es)
            if (e.word == w) return true;
        return false;
    };
    std::unordered_map<std::string, std::vector<std::string>> readings;
    for (const auto & p : picks) {
        if (has_word(preview, p.first)) continue;
        const auto rs = lex->readings(p.first);
        for (const auto & r : rs) {
            if (r.empty()) continue;
            // 音节数必须等于汉字数，否则拼音是错的
            const auto cps = split_han(p.first);
            if (r.size() == cps.size()) {
                readings[p.first] = r;
                break;
            }
        }
    }

    State st = read_state(o.state);
    if (o.dry_run) {
        int would_update = 0, would_add = 0, skipped = 0;
        for (const auto & p : picks) {
            const double target = (std::min)(kMaxTotal, kBaseDelta * p.second);
            const auto it = st.credits.find(p.first);
            const double old = it == st.credits.end() ? 0.0 : it->second;
            if (target <= old) continue;
            if (has_word(preview, p.first)) would_update++;
            else if (readings.count(p.first)) would_add++;
            else skipped++;
        }
        if (o.json) {
            std::printf(
                "{\"ok\":true,\"dry_run\":true,\"phrases\":%zu,\"would_add\":%d,"
                "\"would_update\":%d,\"skipped\":%d,\"pending\":%zu}\n",
                phrases.size(), would_add, would_update, skipped, pending_new.size());
        } else {
            std::printf("--dry-run：将加权 %d 条，新建 %d 条，跳过 %d 条（不写文件）\n",
                        would_update, would_add, skipped);
            if (!pending_new.empty())
                std::printf("待确认新词 %zu 个（--dry-run 不写列表）\n", pending_new.size());
        }
        return 0;
    }

    int added = 0, updated = 0, skipped = 0;
    bool changed = false;
    std::string err;
    {
        mo::userdict::Lock lk(o.user_mo);
        if (!lk.ok()) {
            if (o.json) print_json_error("拿不到 user.mo 锁");
            else std::fprintf(stderr, "拿不到 user.mo 锁\n");
            return 1;
        }
        if (!recover_journal(o)) {
            if (o.json) print_json_error("恢复上次同步的事务失败");
            else std::fprintf(stderr, "恢复上次同步的事务失败\n");
            return 1;
        }

        std::vector<Entry> entries;
        if (!mo::userdict::read_entries(o.user_mo, entries)) {
            if (o.json) print_json_error("user.mo 损坏，拒绝覆盖");
            else std::fprintf(stderr, "user.mo 损坏，拒绝覆盖\n");
            return 1;
        }
        st = read_state(o.state);

        for (const auto & p : picks) {
            const double target = (std::min)(kMaxTotal, kBaseDelta * p.second);
            const auto ci = st.credits.find(p.first);
            const double old = ci == st.credits.end() ? 0.0 : ci->second;
            if (target <= old) continue;
            const double delta = target - old;

            Entry * hit = nullptr;
            for (auto & e : entries) {
                if (e.word == p.first) {
                    hit = &e;
                    break;
                }
            }
            if (hit) {
                hit->weight += delta;
                hit->touched = true;
                st.credits[p.first] = target;
                updated++;
                changed = true;
                continue;
            }
            const auto ri = readings.find(p.first);
            if (ri == readings.end()) {
                skipped++;
                continue;
            }
            Entry e;
            e.word = p.first;
            e.py = ri->second;
            e.weight = kNewBase + target;
            e.user = true;
            e.touched = false;
            entries.push_back(std::move(e));
            st.credits[p.first] = target;
            added++;
            changed = true;
        }

        if (changed) {
            st.last_sync = iso_now();
            st.last_check = st.last_sync;
            char res[128];
            std::snprintf(res, sizeof(res), "phrases=%zu,add=%d,update=%d,skip=%d", phrases.size(),
                          added, updated, skipped);
            st.last_result = res;

            // 事务文件：先落两份 .txn，再改正式文件。若在 user.mo 与 state
            // 之间被杀，下一次 recover_journal 能识别并补完，不会重复计一次
            // 语音增量。
            const std::wstring txn_user = o.user_mo + L".txn";
            const std::wstring txn_state = o.state + L".txn";
            if (!mo::userdict::write_entries_atomic(txn_user, entries, false) ||
                !write_state(txn_state, st)) {
                if (o.json) print_json_error("写同步事务文件失败");
                else std::fprintf(stderr, "写同步事务文件失败\n");
                return 1;
            }

            // 撤销快照：覆盖上一次（只保留最近一次同步）。
            if (file_exists(o.user_mo)) {
                if (!CopyFileW(o.user_mo.c_str(), undo_user.c_str(), FALSE)) {
                    if (o.json) print_json_error("写撤销快照失败");
                    else std::fprintf(stderr, "写撤销快照失败\n");
                    return 1;
                }
                DeleteFileW(undo_user_absent.c_str());
            } else {
                write_marker(undo_user_absent);
                DeleteFileW(undo_user.c_str());
            }
            if (file_exists(o.state)) {
                CopyFileW(o.state.c_str(), undo_state.c_str(), FALSE);
                DeleteFileW(undo_state_absent.c_str());
            } else {
                write_marker(undo_state_absent);
                DeleteFileW(undo_state.c_str());
            }

            if (!mo::userdict::write_entries_atomic(o.user_mo, entries, true)) {
                if (o.json) print_json_error("写 user.mo 失败");
                else std::fprintf(stderr, "写 user.mo 失败\n");
                return 1;
            }
            if (!write_state(o.state, st)) {
                if (o.json) print_json_error("写同步状态失败");
                else std::fprintf(stderr, "写同步状态失败（user.mo 已写入；下次会从事务恢复）\n");
                return 1;
            }
            DeleteFileW(txn_user.c_str());
            DeleteFileW(txn_state.c_str());
        } else {
            // 幂等：没有词需要改。仍更新状态里的「上次检查时间/结果」，
            // 让 YY 的 NeedsSync 不再把同一批短语当成未同步（否则每 5 分钟
            // 都会白起一次进程、白加载 40 万词库）。
            st.last_check = iso_now();
            if (!write_state(o.state, st)) {
                if (o.json) print_json_error("写同步状态失败");
                else std::fprintf(stderr, "写同步状态失败\n");
                return 1;
            }
        }
    }

    // 待确认新词：只写列表，不动 user.mo。已进入词库的词会被自动清理。
    size_t pending_total = pending_new.size();
    if (!update_pending(o, *lex, pending_new, pending_total) && !o.json) {
        std::fprintf(stderr, "写待确认新词列表失败：%s\n",
                     mo::userdict::to_utf8(o.pending).c_str());
    }

    if (o.json) {
        std::printf(
            "{\"ok\":true,\"changed\":%s,\"phrases\":%zu,\"added\":%d,\"updated\":%d,"
            "\"skipped\":%d,\"pending\":%zu,\"dry_run\":false,\"user_mo\":\"%s\"}\n",
            changed ? "true" : "false", phrases.size(), added, updated, skipped, pending_total,
            json_escape(mo::userdict::to_utf8(o.user_mo)).c_str());
    } else {
        std::printf("加权 %d 条，新建 %d 条，跳过 %d 条（词库无拼音/切分不符）\n", updated, added,
                    skipped);
        if (pending_total > 0)
            std::printf("待确认新词 %zu 个：%s\n", pending_total,
                        mo::userdict::to_utf8(o.pending).c_str());
        std::printf(changed ? "完成：%s\n" : "没有需要更新的词（幂等）\n",
                    mo::userdict::to_utf8(o.user_mo).c_str());
    }
    return 0;
}