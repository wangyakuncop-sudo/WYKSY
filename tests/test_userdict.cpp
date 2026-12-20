// user.mo 安全层 / 语音上下文的自测。
//
// 覆盖：flags 保留、跨进程增量合并、热重载、未落盘增量不被重载吞掉、
// 近期语音短语的 TTL/进程过滤。
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "engine/lexicon.h"
#include "tsf/voice_context.h"
#include "userdict/store.h"

using namespace mo::engine;
using namespace mo::userdict;

static int g_fail = 0, g_check = 0;
#define CHECK(c)                                                      \
    do {                                                              \
        g_check++;                                                    \
        if (!(c)) { g_fail++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

static bool near_w(double a, double b) { return std::fabs(a - b) < 1e-9; }

static Entry mk(const std::string & word, std::vector<std::string> py, double w, bool user = false,
                bool touched = false) {
    Entry e;
    e.word = word;
    e.py = std::move(py);
    e.weight = w;
    e.user = user;
    e.touched = touched;
    return e;
}

static const Entry * find_entry(const Lexicon & lex, const std::string & word) {
    for (const auto & e : lex.entries()) {
        if (e.word == word) return &e;
    }
    return nullptr;
}

static bool delete_tree(const std::wstring & dir, const wchar_t * names[]) {
    bool ok = true;
    for (int i = 0; names[i]; i++) {
        if (!DeleteFileW((dir + L"\\" + names[i]).c_str()) &&
            GetLastError() != ERROR_FILE_NOT_FOUND) {
            ok = false;
        }
    }
    if (!RemoveDirectoryW(dir.c_str())) ok = false;
    return ok;
}

// flags=2（touched-only）加载后不能被当成 user=true。
static void test_flags_roundtrip(const std::wstring & dir) {
    const std::wstring path = dir + L"\\user.mo";
    std::vector<Entry> es = {
        mk("甲", {"jia"}, 100.0, false, true),
        mk("乙", {"yi"}, 200.0, true, false),
        mk("丙", {"bing"}, 300.0, true, true),
    };
    CHECK(write_entries_atomic(path, es, false));
    std::vector<Entry> back;
    CHECK(read_entries(path, back));
    CHECK(back.size() == 3);
    if (back.size() == 3) {
        CHECK(!back[0].user && back[0].touched);
        CHECK(back[1].user && !back[1].touched);
        CHECK(back[2].user && back[2].touched);
    }

    // read_file_entries 以前只读 bit0，flags=2 会变 user=true。
    std::vector<Entry> via_engine;
    CHECK(Lexicon::read_file_entries(to_utf8(path), via_engine));
    CHECK(via_engine.size() == 3);
    if (via_engine.size() == 3) {
        CHECK(!via_engine[0].user && via_engine[0].touched);
        CHECK(via_engine[1].user && !via_engine[1].touched);
    }

    // 内存里先有基础词（全是 user=false），再 load_user：touched-only 不能变 user。
    Lexicon lex;
    lex.load({mk("甲", {"jia"}, 1.0), mk("乙", {"yi"}, 1.0), mk("丙", {"bing"}, 1.0)});
    CHECK(lex.load_user(to_utf8(path)));
    const Entry * a = find_entry(lex, "甲");
    const Entry * b = find_entry(lex, "乙");
    CHECK(a && !a->user && a->touched && near_w(a->weight, 100.0));
    CHECK(b && b->user && !b->touched && near_w(b->weight, 200.0));
}

// 两个宿主进程各自学了同一个基础词：两个增量都要保留。
static void test_merge_concurrent_base_word(const std::wstring & dir) {
    const std::wstring path = dir + L"\\user.mo";
    DeleteFileW(path.c_str());

    Lexicon a, b;
    a.load({mk("今天", {"jin", "tian"}, 1000.0)});
    b.load({mk("今天", {"jin", "tian"}, 1000.0)});
    CHECK(reload_into(path, a));
    CHECK(reload_into(path, b));

    CHECK(a.bump("今天", 8.0) == 1);
    CHECK(b.bump("今天", 8.0) == 1);
    CHECK(save_merged(path, a));
    CHECK(save_merged(path, b));

    std::vector<Entry> disk;
    CHECK(read_entries(path, disk));
    CHECK(disk.size() == 1);
    if (!disk.empty()) {
        CHECK(near_w(disk[0].weight, 1016.0));   // 1000 + 8 + 8，而不是谁覆盖谁
        CHECK(!disk[0].user && disk[0].touched);
    }

    // 新词：两边都按 1200 建条，各自再学一次 → 1200 + 8 + 8。
    Lexicon c, d;
    c.load({mk("今天", {"jin", "tian"}, 1000.0)});
    d.load({mk("今天", {"jin", "tian"}, 1000.0)});
    CHECK(reload_into(path, c));
    CHECK(reload_into(path, d));
    Entry nw = mk("新词", {"xin", "ci"}, 1200.0);
    c.add_user(nw);
    d.add_user(nw);
    c.bump("新词", 8.0);
    d.bump("新词", 8.0);
    CHECK(save_merged(path, c));
    CHECK(save_merged(path, d));

    CHECK(read_entries(path, disk));
    const Entry * ne = nullptr;
    for (const auto & e : disk) if (e.word == "新词") ne = &e;
    CHECK(ne != nullptr);
    if (ne) {
        CHECK(near_w(ne->weight, 1216.0));
        CHECK(ne->user);
    }
}

// 外部进程更新了 user.mo：运行中的进程热重载能看到新词/新权重；
// 自己尚未落盘的学习增量不能被重载吞掉。
static void test_hot_reload_preserves_pending(const std::wstring & dir) {
    const std::wstring path = dir + L"\\user.mo";
    DeleteFileW(path.c_str());

    Lexicon writer, reader;
    writer.load({mk("今天", {"jin", "tian"}, 1000.0)});
    reader.load({mk("今天", {"jin", "tian"}, 1000.0)});
    CHECK(reload_into(path, writer));
    CHECK(reload_into(path, reader));

    writer.bump("今天", 8.0);
    CHECK(save_merged(path, writer));   // 现在 1008

    // reader 还停在旧内存（1000）。先记一笔未落盘学习，再热重载。
    CHECK(reader.bump("今天", 8.0));     // 内存 1008，pending=8
    CHECK(reload_into(path, reader));
    const Entry * r = find_entry(reader, "今天");
    CHECK(r != nullptr);
    if (r) CHECK(near_w(r->weight, 1016.0));   // 1008（磁盘）+ 8（未落盘）

    // 外部又加了一个新词
    writer.add_user(mk("外部词", {"wai", "bu", "ci"}, 1500.0));
    CHECK(save_merged(path, writer));
    CHECK(reload_into(path, reader));
    CHECK(find_entry(reader, "外部词") != nullptr);

    // 保存后：磁盘 = 1016（reader 的未落盘增量也进去了），不是只剩外部值。
    CHECK(save_merged(path, reader));
    std::vector<Entry> disk;
    CHECK(read_entries(path, disk));
    const Entry * de = nullptr;
    for (const auto & e : disk) if (e.word == "今天") de = &e;
    CHECK(de != nullptr);
    if (de) CHECK(near_w(de->weight, 1016.0));
}

// 磁盘上删掉的用户词：内存不再带 user/touched 标记，保存不会复活它。
static void test_delete_on_disk_not_resurrected(const std::wstring & dir) {
    const std::wstring path = dir + L"\\user.mo";
    std::vector<Entry> es = {mk("甲", {"jia"}, 100.0, false, true)};
    CHECK(write_entries_atomic(path, es, false));

    Lexicon lex;
    lex.load({mk("甲", {"jia"}, 1.0)});
    CHECK(reload_into(path, lex));
    const Entry * a = find_entry(lex, "甲");
    CHECK(a && a->touched);

    // 外部把文件清空
    CHECK(write_entries_atomic(path, {}, false));
    CHECK(reload_into(path, lex));
    a = find_entry(lex, "甲");
    CHECK(a && !a->touched && !a->user);
    CHECK(save_merged(path, lex));
    std::vector<Entry> disk;
    CHECK(read_entries(path, disk));
    CHECK(disk.empty());
}

// 锁确实互斥（避免两个写入方同时拿到锁）。
static void test_lock_serializes(const std::wstring & dir) {
    const std::wstring path = dir + L"\\user.mo";
    std::atomic<bool> held{false};
    std::thread t([&] {
        Lock lk(path);
        held = lk.ok();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    });
    while (!held) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto t0 = std::chrono::steady_clock::now();
    Lock second(path, 3000);
    const auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    t.join();
    CHECK(second.ok());
    CHECK(dt >= 200);   // 必须等第一个释放
}

static void test_voice_context(const std::wstring & dir) {
    const std::wstring phrases = dir + L"\\phrases";
    CreateDirectoryW(phrases.c_str(), nullptr);

    const std::time_t now = std::time(nullptr);
    std::tm lt{};
    localtime_s(&lt, &now);
    char day[32], t1[16], t2[16], t3[16];
    std::snprintf(day, sizeof(day), "%04d-%02d-%02d.txt", lt.tm_year + 1900, lt.tm_mon + 1,
                  lt.tm_mday);
    wchar_t wday[64];
    std::swprintf(wday, 64, L"%04d-%02d-%02d.txt", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
    // 时间戳都用「现在」附近的本地时间；构造时按 now 的时分秒算。
    int h = lt.tm_hour, m = lt.tm_min, s = lt.tm_sec;
    auto at = [&](int off) {
        int total = h * 3600 + m * 60 + s + off;
        total = (total % 86400 + 86400) % 86400;
        std::snprintf(t1, sizeof(t1), "%02d:%02d:%02d", total / 3600, (total / 60) % 60, total % 60);
        return std::string(t1);
    };
    const int me = static_cast<int>(GetCurrentProcessId());
    std::ofstream f(phrases + L"\\" + wday);
    f << at(-120) << "\t今天开会\t" << me << "\tapp\n";
    f << at(-90) << "\t今天项目\t" << (me + 1) << "\tother\n";
    f << at(-60) << "\t老记录\n";                    // 无 pid 的旧格式
    f << at(-4000) << "\t太久了\t" << me << "\tapp\n";
    f.close();

    // 用 now 的本地时间作为「现在」。注意 at() 可能跨天，但本测试按同一个
    // now 计算，只有当 now 靠近午夜时边界会抖；为此用文件里的实际时间戳
    // 并不影响过滤：只比较 now-ts，day 文件按 now 的日期命名，at(-4000)
    // 可能落到昨天，仍然从今天的文件里读出来；边界只影响是否保留。
    const auto ps = mo::tsf::recent_voice_phrases(phrases, static_cast<int64_t>(now), 1800, me, 1);
    bool has_open = false, has_old = false, has_other = false;
    for (const auto & p : ps) {
        if (p.text == "今天开会") has_open = true;
        if (p.text == "老记录") has_old = true;
        if (p.text == "今天项目") has_other = true;
    }
    CHECK(has_open);
    CHECK(has_old);      // 旧格式没有 pid，仍允许
    CHECK(!has_other);   // 别的目标进程不串进来

    // TTL 过滤：1 秒的 TTL 下 at(-60) 的记录必须被丢掉。
    const auto tight = mo::tsf::recent_voice_phrases(phrases, static_cast<int64_t>(now), 1, me, 1);
    CHECK(tight.empty() || tight.back().text != "老记录");

    // 拼接顺序：按时间正序，只取最后 max_phrases 条。
    std::vector<mo::tsf::VoicePhrase> vs = {{"甲", me, 1}, {"乙", me, 2}, {"丙", me, 3}};
    CHECK(mo::tsf::voice_context_text(vs, 2) == "乙丙");
}

int main() {
    wchar_t tmp[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring dir = std::wstring(tmp) + L"mo_userdict_test_" +
                             std::to_wstring(GetCurrentProcessId()) + L"_" +
                             std::to_wstring(GetTickCount64());
    if (!CreateDirectoryW(dir.c_str(), nullptr)) {
        std::printf("无法创建测试目录\n");
        return 2;
    }

    test_flags_roundtrip(dir);
    test_merge_concurrent_base_word(dir);
    test_hot_reload_preserves_pending(dir);
    test_delete_on_disk_not_resurrected(dir);
    test_lock_serializes(dir);
    test_voice_context(dir);

    const wchar_t * names[] = {L"user.mo", L"user.mo.bak", L"user.mo.lock", L"phrases", nullptr};
    for (int i = 0; names[i]; i++) {
        if (i == 3) {
            // 目录：先删里面的文件
            std::wstring ph = dir + L"\\phrases";
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW((ph + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    DeleteFileW((ph + L"\\" + fd.cFileName).c_str());
                } while (FindNextFileW(h, &fd));
                FindClose(h);
                RemoveDirectoryW(ph.c_str());
            }
            continue;
        }
        DeleteFileW((dir + L"\\" + names[i]).c_str());
    }
    RemoveDirectoryW(dir.c_str());

    std::printf("\n%d 项检查, %d 项失败\n", g_check, g_fail);
    return g_fail ? 1 : 0;
}