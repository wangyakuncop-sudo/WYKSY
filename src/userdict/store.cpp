#include "userdict/store.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <unordered_map>

namespace mo::userdict {

namespace {

constexpr char kMagic[4] = {'M', 'O', 'L', 'X'};
constexpr uint32_t kVersion = 1;

void append_u32(std::string & b, uint32_t v) {
    b.append(reinterpret_cast<const char *>(&v), 4);
}
void append_f64(std::string & b, double v) {
    b.append(reinterpret_cast<const char *>(&v), 8);
}
void append_u8(std::string & b, uint8_t v) {
    b.push_back(static_cast<char>(v));
}

struct Reader {
    const unsigned char * p = nullptr;
    const unsigned char * end = nullptr;
    bool need(size_t n) const { return static_cast<size_t>(end - p) >= n; }
    bool u32(uint32_t & v) {
        if (!need(4)) return false;
        std::memcpy(&v, p, 4);
        p += 4;
        return true;
    }
};

// 读文件字节。文件不存在返回 true 且 out 为空；其它失败返回 false。
bool read_all(const std::wstring & path, std::string & out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return true;
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > (1LL << 30)) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t off = 0;
    while (off < out.size()) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(out.size() - off, 1u << 20));
        if (!ReadFile(h, out.data() + off, want, &got, nullptr) || got == 0) {
            CloseHandle(h);
            out.clear();
            return false;
        }
        off += got;
    }
    CloseHandle(h);
    return true;
}

bool parse_entries(const std::string & data, std::vector<Entry> & out) {
    out.clear();
    if (data.size() < 12) return false;
    Reader r{reinterpret_cast<const unsigned char *>(data.data()),
             reinterpret_cast<const unsigned char *>(data.data() + data.size())};
    if (std::memcmp(r.p, kMagic, 4) != 0) return false;
    r.p += 4;
    uint32_t ver = 0, n = 0;
    if (!r.u32(ver) || !r.u32(n) || ver != kVersion) return false;
    // 每条最少 4+4+8+1 = 17 字节；先挡住离谱的 count。
    if (static_cast<size_t>(n) > (data.size() - 12) / 17) return false;
    out.reserve(n);
    for (uint32_t i = 0; i < n; i++) {
        Entry e;
        uint32_t wl = 0;
        if (!r.u32(wl) || wl > 512 || !r.need(wl)) return false;
        e.word.assign(reinterpret_cast<const char *>(r.p), wl);
        r.p += wl;
        uint32_t pn = 0;
        if (!r.u32(pn) || pn > 64) return false;
        e.py.resize(pn);
        for (uint32_t j = 0; j < pn; j++) {
            uint32_t sl = 0;
            if (!r.u32(sl) || sl > 64 || !r.need(sl)) return false;
            e.py[j].assign(reinterpret_cast<const char *>(r.p), sl);
            r.p += sl;
        }
        if (!r.need(8)) return false;
        std::memcpy(&e.weight, r.p, 8);
        r.p += 8;
        if (!r.need(1)) return false;
        const uint8_t flags = *r.p++;
        e.user = (flags & 1) != 0;
        e.touched = (flags & 2) != 0;
        out.push_back(std::move(e));
    }
    return true;
}

// 建目录（路径的父目录）。失败不致命：写文件那一步会给出真实错误。
void ensure_parent(const std::wstring & path) {
    std::error_code ec;
    const std::filesystem::path p(path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
}

bool write_all(const std::wstring & path, const std::string & bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t off = 0;
    bool ok = true;
    while (off < bytes.size()) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(bytes.size() - off, 1u << 20));
        if (!WriteFile(h, bytes.data() + off, want, &wrote, nullptr) || wrote == 0) {
            ok = false;
            break;
        }
        off += wrote;
    }
    if (ok) ok = FlushFileBuffers(h) != 0;
    CloseHandle(h);
    return ok;
}

std::wstring base_dir_from_env(const wchar_t * name) {
    wchar_t buf[32768];
    const DWORD n = GetEnvironmentVariableW(name, buf, 32768);
    if (n == 0 || n >= 32768) return L"";
    return std::wstring(buf);
}

// env 可能缺失（服务/受限进程）；退到 Known Folder。
std::wstring roaming_dir() {
    std::wstring d = base_dir_from_env(L"APPDATA");
    if (!d.empty()) return d;
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p)) && p) {
        d = p;
        CoTaskMemFree(p);
    }
    return d;
}

std::wstring local_dir() {
    std::wstring d = base_dir_from_env(L"LOCALAPPDATA");
    if (!d.empty()) return d;
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) {
        d = p;
        CoTaskMemFree(p);
    }
    return d;
}

}  // namespace

std::wstring default_meta_dir() {
    std::wstring d = roaming_dir();
    if (d.empty()) return L"";
    d += L"\\MoIME";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

std::wstring default_user_mo_path() {
    const std::wstring d = default_meta_dir();
    return d.empty() ? L"" : d + L"\\user.mo";
}

std::wstring default_phrases_dir() {
    std::wstring d = local_dir();
    if (d.empty()) return L"";
    d += L"\\YY\\phrases";
    return d;
}

std::string to_utf8(const std::wstring & s) {
    if (s.empty()) return {};
    const int need = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr,
                                         0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string out(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), need,
                        nullptr, nullptr);
    return out;
}

bool read_entries(const std::wstring & path, std::vector<Entry> & out) {
    out.clear();
    std::string data;
    if (!read_all(path, data)) return false;
    if (data.empty()) return true;   // 不存在 = 空词库
    return parse_entries(data, out);
}

std::string serialize(const std::vector<Entry> & entries) {
    std::string b;
    b.append(kMagic, 4);
    append_u32(b, kVersion);
    append_u32(b, static_cast<uint32_t>(entries.size()));
    for (const auto & e : entries) {
        append_u32(b, static_cast<uint32_t>(e.word.size()));
        b += e.word;
        append_u32(b, static_cast<uint32_t>(e.py.size()));
        for (const auto & py : e.py) {
            append_u32(b, static_cast<uint32_t>(py.size()));
            b += py;
        }
        append_f64(b, e.weight);
        append_u8(b, static_cast<uint8_t>((e.user ? 1 : 0) | (e.touched ? 2 : 0)));
    }
    return b;
}

bool write_entries_atomic(const std::wstring & path, const std::vector<Entry> & entries,
                          bool backup) {
    ensure_parent(path);
    const std::string bytes = serialize(entries);
    const std::wstring tmp = path + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
                             std::to_wstring(GetTickCount64());
    if (!write_all(tmp, bytes)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (backup) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            // 备份失败不阻止保存（原来也是这个行为）。
            CopyFileW(path.c_str(), (path + L".bak").c_str(), FALSE);
        }
    }

    bool ok = false;
    for (int attempt = 0; attempt < 20; attempt++) {
        if (MoveFileExW(tmp.c_str(), path.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            ok = true;
            break;
        }
        const DWORD e = GetLastError();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION && e != ERROR_LOCK_VIOLATION)
            break;
        Sleep(15);
    }
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

Lock::Lock(const std::wstring & user_mo_path, int timeout_ms) {
    ensure_parent(user_mo_path);
    const std::wstring lp = user_mo_path + L".lock";
    HANDLE h = CreateFileW(lp.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    // 锁文件必须至少有 1 字节可锁；空文件上 LockFileEx 的范围锁语义不明确。
    LARGE_INTEGER sz{};
    if (GetFileSizeEx(h, &sz) && sz.QuadPart == 0) {
        const char zero = 0;
        DWORD wrote = 0;
        SetFilePointer(h, 0, nullptr, FILE_BEGIN);
        WriteFile(h, &zero, 1, &wrote, nullptr);
    }
    SetFilePointer(h, 0, nullptr, FILE_BEGIN);

    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(timeout_ms);
    for (;;) {
        OVERLAPPED ov{};
        ov.Offset = 0;
        ov.OffsetHigh = 0;
        if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) {
            locked_ = true;
            break;
        }
        if (GetLastError() != ERROR_LOCK_VIOLATION && GetLastError() != ERROR_IO_PENDING) break;
        if (GetTickCount64() >= deadline) break;
        Sleep(15);
    }
    if (!locked_) {
        CloseHandle(h);
        return;
    }
    handle_ = h;
}

Lock::~Lock() {
    if (!handle_) return;
    OVERLAPPED ov{};
    ov.Offset = 0;
    ov.OffsetHigh = 0;
    if (locked_) UnlockFileEx(static_cast<HANDLE>(handle_), 0, 1, 0, &ov);
    CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
    locked_ = false;
}

bool save_merged(const std::wstring & path, Lexicon & lex, bool backup) {
    Lock lk(path);
    if (!lk.ok()) return false;

    std::vector<Entry> disk;
    if (!read_entries(path, disk)) return false;   // 主文件损坏：不覆盖，保留现场

    std::unordered_map<std::string, size_t> disk_index;
    disk_index.reserve(disk.size() * 2);
    for (size_t i = 0; i < disk.size(); i++) disk_index[Lexicon::user_entry_key(disk[i])] = i;

    // 磁盘上已经删掉的基线词条：清掉内存里的 user/touched 标记，避免下次
    // 又把删掉的词写回来。必须在收集「当前用户词」之前做。
    for (const auto & kv : lex.user_baseline()) {
        if (disk_index.find(kv.first) == disk_index.end()) {
            lex.forget_user_entry(kv.second.word, kv.second.py);
        }
    }

    std::vector<Entry> current;
    for (const auto & e : lex.entries()) {
        if (e.user || e.touched) current.push_back(e);
    }

    const auto & pending = lex.pending_weight_delta();
    for (const auto & c : current) {
        const std::string k = Lexicon::user_entry_key(c);
        auto di = disk_index.find(k);
        auto bi = lex.user_baseline().find(k);
        auto pi = pending.find(k);
        if (bi != lex.user_baseline().end()) {
            if (di == disk_index.end()) continue;   // 已删除，不再写回
            Entry & d = disk[di->second];
            // 增量优先取 bump 记下的精确增量；没有记录时退回「当前 - 基线」。
            const double delta = (pi != pending.end()) ? pi->second
                                                        : (c.weight - bi->second.weight);
            d.weight += delta;
            d.user = d.user || c.user;
            d.touched = d.touched || c.touched;
        } else {
            // 不在基线里：可能是本进程新造的词，也可能是基础词库里第一次
            // 被学习（原来只有基础层权重）。bump 的增量仍然要单独叠加，
            // 否则两个进程同时学同一个基础词会丢掉其中一份增量。
            const double delta = (pi != pending.end()) ? pi->second : 0.0;
            const double create_weight = c.weight - delta;   // 建条/基础权重
            if (di != disk_index.end()) {
                Entry & d = disk[di->second];
                // 两边都新建了同一个词：建条权重取较大的（都是初始值），
                // 各自的学习增量再相加。
                if (create_weight > d.weight) d.weight = create_weight;
                d.weight += delta;
                d.user = d.user || c.user;
                d.touched = d.touched || c.touched;
            } else {
                disk.push_back(c);
                disk_index[k] = disk.size() - 1;
            }
        }
    }

    if (!write_entries_atomic(path, disk, backup)) return false;

    // 内存与基线同步到落盘后的结果。之后继续学习仍以这份为基线算增量。
    lex.apply_user_entries(disk);
    lex.set_user_baseline(disk);
    lex.clear_pending_weight_delta();
    return true;
}

bool reload_into(const std::wstring & path, Lexicon & lex) {
    Lock lk(path);
    if (!lk.ok()) return false;

    std::vector<Entry> disk;
    if (!read_entries(path, disk)) return false;

    std::unordered_map<std::string, size_t> disk_index;
    disk_index.reserve(disk.size() * 2);
    for (size_t i = 0; i < disk.size(); i++) disk_index[Lexicon::user_entry_key(disk[i])] = i;

    for (const auto & kv : lex.user_baseline()) {
        if (disk_index.find(kv.first) == disk_index.end()) {
            lex.forget_user_entry(kv.second.word, kv.second.py);
        }
    }
    lex.apply_user_entries(disk);
    lex.set_user_baseline(disk);
    // 把「尚未落盘的学习增量」重新加回内存：apply_user_entries 把磁盘版本
    // 当作权威覆盖了同键条目的权重，若这个进程此前已经 bump 过但还没到
    // 落盘时机，直接覆盖会把那几次学习从候选里抹掉（直到下次保存才回来）。
    for (const auto & kv : lex.pending_weight_delta()) {
        if (disk_index.find(kv.first) != disk_index.end()) {
            lex.add_delta_to_key(kv.first, kv.second);
        }
    }
    return true;
}

}  // namespace mo::userdict