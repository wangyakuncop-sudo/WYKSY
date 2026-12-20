// user.mo 的跨进程安全读写层。
//
// 为什么单独一层：Lexicon 的 save_user/load_user 只负责「格式」和「内存合并」，
// 但真实输入法里同一份 user.mo 有多个写入方：
//   · 每个加载了输入法 DLL 的宿主进程（记事本、浏览器、聊天窗口…）
//   · 语音词库同步工具（mo_dict_sync.exe）
//   · 手动运行的 Python 脚本（mine_usage.py / voice_to_dict.py）
//
// 原来的写法是「每个进程把自己内存里的整份用户词直接覆盖写回」，后果：
//   1. 两个进程各自学了不同的词，后写盘的把前一个的增量冲掉；
//   2. 写一半崩溃/被杀，user.mo 变成半截，下次加载失败直接当首次运行；
//   3. 脚本与运行中的输入法同时写，谁都可能赢，结果不可预测。
//
// 这一层统一提供：跨进程字节锁 + 原子替换 + 「基线 → 当前」增量合并。
// 锁文件 user.mo.lock 只锁第 0 字节，Python 侧用 msvcrt.locking 锁同一个字节，
// 两侧可以互斥。
#pragma once

#include <string>
#include <vector>

#include "engine/lexicon.h"

namespace mo::userdict {

using Entry = mo::engine::Entry;
using Lexicon = mo::engine::Lexicon;

// ---- 默认路径（Windows Known Folder 的自然位置）----
// %APPDATA%\MoIME\user.mo（和 TextService 读的是同一份）
std::wstring default_user_mo_path();
// %APPDATA%\MoIME\（同步状态 / 撤销快照等放在 user.mo 旁边）
std::wstring default_meta_dir();
// %LOCALAPPDATA%\YY\phrases 目录
std::wstring default_phrases_dir();

// ---- 二进制格式（MOLX v1）----
// flags: bit0 = user（用户自造），bit1 = touched（被学习加权过）。
// 读取时两个位都保留 —— 只读 bit0 会把 touched-only 的条目误认成用户词。
bool read_entries(const std::wstring & path, std::vector<Entry> & out);
std::string serialize(const std::vector<Entry> & entries);
// 写临时文件 → FlushFileBuffers → MoveFileEx 原子替换。
// backup=true 时先把旧文件复制成 <path>.bak（在锁内做）。
bool write_entries_atomic(const std::wstring & path, const std::vector<Entry> & entries,
                          bool backup = true);

// ---- 跨进程锁 ----
class Lock {
public:
    explicit Lock(const std::wstring & user_mo_path, int timeout_ms = 8000);
    ~Lock();
    Lock(const Lock &) = delete;
    Lock & operator=(const Lock &) = delete;
    bool ok() const { return locked_; }

private:
    void * handle_ = nullptr;   // HANDLE，避免在这个头里带 windows.h
    bool locked_ = false;
};

// 把当前内存里的用户词增量合并到磁盘最新版本，再原子写回，并把结果反映进
// 内存和基线。用于每次学习落盘。
//
// 合并规则：
//   基线里已有的词条 → 用「当前权重 - 基线权重」的增量叠加到磁盘当前权重；
//   当前新造、磁盘没有的词条 → 追加；
//   两边都新造了同一个词 → 取权重较大者（都是初始权重，不是增量）；
//   基线有、磁盘没有 → 视为磁盘删除了，清掉内存里的 user/touched 标记，不再写回。
bool save_merged(const std::wstring & path, Lexicon & lex, bool backup = true);

// 只读磁盘最新版本并反映进内存/基线（热重载）。不写文件。
// 同样会识别「磁盘上已删除」的词并清掉内存标记。
bool reload_into(const std::wstring & path, Lexicon & lex);

// 宽字符路径 → UTF-8（日志用）。失败返回空串。
std::string to_utf8(const std::wstring & s);

}  // namespace mo::userdict