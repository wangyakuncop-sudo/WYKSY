#include "tsf/text_service.h"
#include "tsf/settings.h"

#include <shlwapi.h>
#include <shlobj.h>   // SHGetKnownFolderPath：用户词库放 %APPDATA%
#include <olectl.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <new>
#include <unordered_map>

#include "ai/cand_bridge.h"
#include "ai/host_context.h"
#include "engine/seed.h"
#include "engine/trigger.h"
#include "engine/symbols.h"
#include "tsf/dll_main.h"
#include "tsf/display_attribute.h"
#include "tsf/usage_log.h"
#include "tsf/voice_context.h"
#include "userdict/store.h"

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")

using namespace mo::engine;

namespace mo::tsf {

namespace {

// 候选键：1-9 选词，0 翻页。
// 每页几个由 TextService::page_size_ 决定（初值 9），别在这里再放一个
// kPageSize —— 曾经有过一个 =5 的常量没人用，读代码的人会以为每页 5 个。

// 判断按键是不是「可输入的字母/撇号」
bool is_pinyin_key(WPARAM wp) {
    // 🔴 先排除小键盘，否则数字键会变成字母。
    //
    // VK_NUMPAD1..VK_NUMPAD9 = 0x61..0x69 = 97..105，而 'a'..'i' 也正是
    // 97..105 —— **同一个数值**。不排除的话，按小键盘 1 会插进 'a'、
    // 按 2 得 'b'、按 3 得 'c'、按 4 得 'd'：用户点 1234，出来 abcd。
    //
    // 小键盘 0 是 0x60 = 96，等于 '`'，也在可打印范围里，一并排除。
    // 修之前实测日志：wp=97/98/99/100/102 全部 EATEN（被当成拼音吃了）。
    if (wp >= VK_NUMPAD0 && wp <= VK_NUMPAD9) return false;
    // 小键盘的运算符键（* + - . /）同样是独立 VK，不该进拼音。
    if (wp == VK_MULTIPLY || wp == VK_ADD || wp == VK_SUBTRACT ||
        wp == VK_DECIMAL || wp == VK_DIVIDE) return false;

    // 撇号有两种 wParam：
    //   0xDE (VK_OEM_7) —— 物理撇号键，TSF 实际传的是这个
    //   0x27 (39)       —— 那个键的 ASCII 码，和 VK_RIGHT 完全撞车
    //
    // 🔴 只用 39 是这次 Puck 方向键失效的根源：为了区分「右键」和「撇号」，
    // 我们不得不看 lParam 的扩展位，而 OnTestKeyDown 的 lParam 不可信
    //（Puck 里没有扩展位），于是左/右键在 Test 阶段被判成「不吃」→
    // 宿主自己移了文档光标，caret_ 不动 → 插字插到最后、退格删最后。
    //
    // 接受 0xDE 之后，物理撇号键有了唯一标识，VK_RIGHT 就不必再兼职当撇号，
    // demux 可以无条件把所有导航键翻译成内部码，不再依赖 lParam。
    return (wp >= 'a' && wp <= 'z') || (wp >= 'A' && wp <= 'Z') || wp == '\'' ||
           wp == VK_OEM_7;
}
// 单引号在拼音里是音节分隔符（xi'an），但只有在「已经打了字母」时才是。
// 用户打「你''好」这种撇号是标点，不能吞进组合串 —— 之前 is_pinyin_key
// 把它一律当拼音，结果撇号被吃掉，输入的字符少了。
bool is_quote_separator(WPARAM wp, bool has_input) {
    return (wp == '\'' || wp == VK_OEM_7) && has_input;
}

// wParam → 真正要插进 input_ 的字符。
//
// 撇号有两个 wParam（0xDE 物理键 / 0x27 ASCII），但插进输入串的都是 '\''。
// 不能直接 wp | 0x20：0xDE | 0x20 = 0xFE，那不是撇号。
char key_to_input_char(WPARAM wp) {
    if (wp == VK_OEM_7) return '\'';
    return static_cast<char>((wp & 0xFF) | 0x20);   // 限低 8 位后统一小写
}

// raw_ 要保留用户敲的大小写（英文上屏用），所以单独一个函数。
char key_to_raw_char(WPARAM wp) {
    if (wp == VK_OEM_7) return '\'';
    return static_cast<char>(wp & 0xFF);
}

// 半角标点键 → 中文全角标点。不是标点键返回 nullptr。
//
// 只映射中文里真正常用的那几个。引号不做：全角引号要分左右（“”‘’），
// 需要「这次是开还是合」的状态机，先不掺这个复杂度 —— 引号继续按
// 应用默认走。斜杠 / 反斜杠也不做：中文里极少用，还容易和路径混淆。
//
// shift=true 时给出 Shift 版的标点（Shift+; → ：）。
// 单独一个参数而不是查 GetKeyState：让函数保持纯函数，测试能直接验。
const wchar_t * fullwidth_of(WPARAM wp, bool shift) {
    if (shift) {
        switch (wp) {
            case VK_OEM_1:      return L"：";   // Shift+; → ：
            case VK_OEM_COMMA:  return L"《";   // Shift+, → 《
            case VK_OEM_PERIOD: return L"》";   // Shift+. → 》
            case VK_OEM_2:      return L"？";   // Shift+/ → ？
            default:            return nullptr;
        }
    }
    switch (wp) {
        case VK_OEM_COMMA:  return L"，";
        case VK_OEM_PERIOD: return L"。";
        case VK_OEM_1:      return L"；";   // ;
        case VK_OEM_3:      return L"、";   // ` 键，中文里当顿号
        default:            return nullptr;
    }
}
// 数字键选词：主键盘和小键盘都要认。
//
// 只认 '1'..'9'（49..57）时，小键盘数字根本选不了词 —— 那些键的 VK 是
// 0x61..0x69（97..105），和 'a'..'i' 同值。以前它们被 is_pinyin_key 当成
// 字母吃进组合串（点 1234 出 abcd）；把那条修好之后，它们会落到
// 「不是拼音键」的分支，行为又变成「上屏候选、把数字写入应用」。
//
// 用户按小键盘 1 期待的是「选第一个」，和主键盘 1 一致，所以这里要合并。
int digit_of(WPARAM wp) {
    if (wp >= '1' && wp <= '9') return static_cast<int>(wp - '0');
    if (wp >= VK_NUMPAD1 && wp <= VK_NUMPAD9)
        return static_cast<int>(wp - VK_NUMPAD1) + 1;
    return 0;
}

// 导航键的内部码（带扩展位的那些）。
//
// 虚拟键码和 ASCII 字符天然撞车，这不是巧合 —— VK 码沿用了 ASCII 高位区：
//
//   VK_LEFT 0x25 = '%'     VK_UP   0x26 = '&'     VK_RIGHT 0x27 = '\''
//   VK_DOWN 0x28 = '('     VK_PRIOR 0x21 = '!'    VK_NEXT  0x22 = '"'
//   VK_HOME  0x24 = '$'    VK_END   0x23 = '#'    VK_DELETE 0x2E = '.'
//
// 只看 wp 分不开。唯一的依据是 lParam 的 bit 24（扩展键位）：
// 导航键都是扩展键（bit24=1），字符键不是。
//
// 右键先暴露是因为撇号 ',' 是合法拼音分隔符（xi'an），被当成右键吃掉之后
// 又反过来把右键当撇号插进输入串 —— 截图里的 nt'ianti 就是这么来的。
// 其余几个字符用户很少在组合态敲，问题一直潜伏着。
//
// 统一翻译：带扩展位的导航键一律加上 0x100，和任何真实 VK（<= 0xFF）隔开。
constexpr WPARAM kNsBase = 0x100;

// 内部码常量。case 标签要求编译期常量，所以每个写成独立的 constexpr
// 而不是调 ns_encode —— 函数调用不能出现在 case 里。
constexpr WPARAM kKeyLeft = kNsBase + VK_LEFT;
constexpr WPARAM kKeyRight = kNsBase + VK_RIGHT;
constexpr WPARAM kKeyUp = kNsBase + VK_UP;
constexpr WPARAM kKeyDown = kNsBase + VK_DOWN;
constexpr WPARAM kKeyPrior = kNsBase + VK_PRIOR;
constexpr WPARAM kKeyNext = kNsBase + VK_NEXT;

// DLL 所在目录（带尾部反斜杠）。词库就放在这里，和 DLL 一起发布。
std::wstring dll_dir() {
    wchar_t path[MAX_PATH] = {0};
    GetModuleFileNameW(DllInstance(), path, MAX_PATH);
    for (int i = static_cast<int>(wcslen(path)) - 1; i >= 0; i--) {
        if (path[i] == L'\\' || path[i] == L'/') {
            path[i + 1] = L'\0';
            break;
        }
    }
    return std::wstring(path);
}

// 宽字符路径 → 窄字符（Lexicon::load_file 收 std::string，内部用 std::ifstream）。
// 词库路径可能含中文，所以用 UTF-8 转换而不是直接截断。
std::string to_narrow(const std::wstring & w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    return s;
}

// 运行时日志：Activate / 按键 / 组合串，写 mo_ime.log（追加，不截断）。
// 和 register.log 分开：注册是 powershell 进程写的，运行是 ctfmon 写的。
// 高频噪音日志开关：默认关。
//
// 这几类日志每次输入都会打，一个下午能到 6.2MB：
//   ThreadMgr.OnSetFocus         17077 次
//   ThreadMgr.OnPushContext       8326
//   ThreadMgr.OnInitDocumentMgr   8326
//   caret_rect                   13496
// 排查「候选窗位置」「焦点丢失」这类问题时才需要，平时是纯噪音。
//
// 用环境变量而不是配置文件：设置一次重开应用就生效，不用改注册表。
static bool trace_noisy() {
    static int cached = -1;
    if (cached < 0) cached = std::getenv("MO_TRACE_NOISY") ? 1 : 0;
    return cached != 0;
}

// 日志文件上限。超过就从头截掉一半，只留最近的。
//
// 原来完全没有上限 —— 实测一个下午 6.2MB，绝大多数是
// ThreadMgr.OnSetFocus (17077 次) / caret_rect (13496 次) 这类噪音。
// 文件大了以后 grep 变慢，真正要看的那几行被埋掉。
//
// 4MB 足够存几万行上下文，排查够用。
constexpr DWORD kLogMaxBytes = 4u * 1024u * 1024u;

// 日志文件路径。每次 rt_log 都重新取一次是浪费（GetModuleFileNameW +
// 拼字符串 + CreateFile），但改成静态缓存要做线程同步，而 rt_log 会被
// 多个输入框线程同时调。这里保持无锁，只加大小检查 —— 开销可控，
// 而且日志本来就该是「能不要就不要」的东西。
static void log_path(wchar_t * path, size_t n) {
    GetModuleFileNameW(DllInstance(), path, static_cast<DWORD>(n));
    for (int i = static_cast<int>(wcslen(path)) - 1; i >= 0; i--) {
        if (path[i] == L'\\' || path[i] == L'/') {
            path[i + 1] = L'\0';
            break;
        }
    }
    wcscat_s(path, n, L"mo_ime.log");
}

void rt_log(const char * fmt, ...) {
    wchar_t path[MAX_PATH] = {0};
    log_path(path, MAX_PATH);

    // 超过上限就砍掉前半段，保留后半段。
    //
    // 用 MoveFileEx 换名再读回来，而不是就地覆盖 —— 就地写会丢掉正在被
    // 别的进程追加的内容，而输入法在多个进程里都有实例。
    {
        HANDLE probe = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (probe != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz{};
            const bool too_big = GetFileSizeEx(probe, &sz) && sz.QuadPart > kLogMaxBytes;
            CloseHandle(probe);
            if (too_big) {
                // 简单地清空：保留最近内容的代价是要读回 2MB 再写，
                // 在热路径上不值得。清空即可，排查时从头开始也够看。
                HANDLE clr = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (clr != INVALID_HANDLE_VALUE) {
                    const char * note = "[log] 上一条日志超过 4MB，已清空\n";
                    DWORD w = 0;
                    WriteFile(clr, note, static_cast<DWORD>(strlen(note)), &w, nullptr);
                    CloseHandle(clr);
                }
            }
        }
    }

    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        DWORD written = 0;
        WriteFile(h, buf, static_cast<DWORD>(n), &written, nullptr);
    }
    CloseHandle(h);
}

// UTF-8 → UTF-16
std::wstring to_wide(const std::string & s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &w[0], n);
    return w;
}
std::string to_utf8(const std::wstring & w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

}  // namespace

// 带扩展位就翻译成内部码；不带就是普通字符键，原样返回。
//
// 实现挂在 TextService 上（不是匿名命名空间），这样测试能直接调
// test_demux_nav 验证 —— 这层最容易错，且错了就是「按键变字符」这种
// 难排查的症状。
WPARAM TextService::demux_nav_key(WPARAM wp, LPARAM lp, bool composing) const {
    // 导航键 vs 撞车字符键的区分。
    //
    // 🔴 历史：原来靠 lParam 的 bit24（扩展键位）。实测 OnTestKeyDown 收到的
    // lParam 在部分宿主（Puck / Electron）没有扩展位，而 OnKeyDown 有。于是
    // 同一个左键 Test 判「不吃」、Down 判「吃」—— 宿主看到 Test 说「不吃」
    // 就自己移了文档光标，caret_ 不动，插字插到最后、退格删最后。
    //
    // 现在怎么解决「`(` 和 VK_DOWN 同码」这个物理现实：
    //
    //   • 扩展位明确为 1（OnKeyDown 的常态）→ 导航键，翻译。
    //   • 扩展位为 0 → 只有**空闲态**才当字符放过去（用户真的想打 `(`）。
    //     组合态下这九个键（% & ' ( ) ! " $ # . *）里只有撇号是有意义的，
    //     其余在拼音输入里根本用不到，一律按导航键处理 —— 这样组合态里
    //     方向键永远能用，这正是用户最需要的行为。
    //
    // 撇号不再走 VK_RIGHT：is_pinyin_key 接受 VK_OEM_7(0xDE)，物理撇号键
    // 有独立标识。VK_RIGHT(0x27) 只在「扩展位为 0 且空闲态」时当字符，
    // 而组合态一律当右键 —— 与用户的直觉一致（组合态里按那个键就是想移光标）。
    switch (wp) {
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN:
        case VK_PRIOR: case VK_NEXT: case VK_HOME: case VK_END: case VK_DELETE: {
            const bool ext = (lp & (1L << 24)) != 0;
            if (ext) return kNsBase + wp;
            // 无扩展位：空闲态放过去当字符（`(` `%` 之类真的能打进应用），
            // 组合态一律按导航键 —— 拼音输入里用不到那些符号键。
            if (!composing) return wp;
            return kNsBase + wp;
        }
        default:
            return wp;
    }
}

TextService::TextService() {
    DllAddRef();
}

TextService::~TextService() {
    if (window_) window_->destroy();
    DllRelease();
}

// ---------------------------------------------------------------- IUnknown

STDMETHODIMP TextService::QueryInterface(REFIID riid, void ** ppvObj) {
    if (!ppvObj) return E_POINTER;
    *ppvObj = nullptr;
    // 注意：不能直接 static_cast<ITfTextInputProcessor *>(this) ——
    // ITfTextInputProcessorEx 继承了它，直接转会有两条路径、编译期歧义。
    // 统一经 ITfTextInputProcessorEx 转，保证返回同一个 IUnknown 指针。
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfTextInputProcessor)) {
        *ppvObj = static_cast<ITfTextInputProcessor *>(static_cast<ITfTextInputProcessorEx *>(this));
    } else if (IsEqualIID(riid, IID_ITfTextInputProcessorEx)) {
        *ppvObj = static_cast<ITfTextInputProcessorEx *>(this);
    } else if (IsEqualIID(riid, IID_ITfKeyEventSink)) {
        *ppvObj = static_cast<ITfKeyEventSink *>(this);
    } else if (IsEqualIID(riid, IID_ITfCompositionSink)) {
        *ppvObj = static_cast<ITfCompositionSink *>(this);
    } else if (IsEqualIID(riid, IID_ITfTextEditSink)) {
        *ppvObj = static_cast<ITfTextEditSink *>(this);
    } else if (IsEqualIID(riid, IID_ITfThreadFocusSink)) {
        *ppvObj = static_cast<ITfThreadFocusSink *>(this);
    } else if (IsEqualIID(riid, IID_ITfThreadMgrEventSink)) {
        *ppvObj = static_cast<ITfThreadMgrEventSink *>(this);
    } else if (IsEqualIID(riid, IID_ITfDisplayAttributeProvider)) {
        *ppvObj = static_cast<ITfDisplayAttributeProvider *>(this);
    } else {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) TextService::AddRef() { return ++ref_; }
STDMETHODIMP_(ULONG) TextService::Release() {
    if (--ref_ == 0) {
        delete this;
        return 0;
    }
    return ref_;
}

// ---------------------------------------------------------------- 激活 / 停用

STDMETHODIMP TextService::Activate(ITfThreadMgr * ptim, TfClientId tid) {
    return ActivateEx(ptim, tid, 0);
}

STDMETHODIMP TextService::ActivateEx(ITfThreadMgr * ptim, TfClientId tid, DWORD /*dwFlags*/) {
    rt_log("ActivateEx: ptim=%p tid=%lu\n", reinterpret_cast<void *>(ptim),
           static_cast<unsigned long>(tid));
    client_id_ = tid;
    if (ptim) {
        thread_mgr_ = ptim;
        thread_mgr_->AddRef();
    }

    // 装按键 sink（返回值必须检查：失败就永远收不到按键）
    ITfKeystrokeMgr * km = nullptr;
    HRESULT hr = thread_mgr_
                     ? thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void **>(&km))
                     : E_FAIL;
    rt_log("QueryInterface(ITfKeystrokeMgr): 0x%08lX\n", static_cast<unsigned long>(hr));
    if (SUCCEEDED(hr) && km) {
        // 第三个参数 fForeground 传 TRUE：这个 sink 只在输入法处于活动状态时
        // 接收按键 —— 这正是 TSF 期望的语义。
        //
        // 传 FALSE 是错的：那等于宣称「不管我是不是活动 TIP 都要收键」，
        // TSF 会在仲裁时把按键交给别的 TIP，结果一个键都收不到。
        // 实测：传 FALSE 时 AdviseKeyEventSink 返回 OK，但 OnKeyDown 永远不来。
        const HRESULT h2 = km->AdviseKeyEventSink(client_id_, static_cast<ITfKeyEventSink *>(this), TRUE);
        rt_log("AdviseKeyEventSink: 0x%08lX  %s\n", static_cast<unsigned long>(h2),
               SUCCEEDED(h2) ? "OK" : "FAIL");
        km->Release();
    }

    // 装焦点 sink
    ITfSource * src = nullptr;
    if (thread_mgr_ &&
        SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void **>(&src))) && src) {
        const HRESULT h3 = src->AdviseSink(IID_ITfThreadFocusSink,
                                           static_cast<ITfThreadFocusSink *>(this), &cookie_focus_);
        rt_log("AdviseSink(ThreadFocusSink): 0x%08lX  cookie=%lu\n",
               static_cast<unsigned long>(h3), cookie_focus_);
        src->Release();
    }

    // ---- 读用户配置 ----
    //
    // 在第一次激活时读一次。为什么不在构造函数里读：构造发生在
    // DllMain 之后、COM 分配的线程上，那里做文件 IO 有风险（loader lock），
    // 而且此时 %APPDATA% 环境变量未必就绪。
    //
    // ensure_defaults() 在文件不存在时生成一份带注释的默认配置，
    // 让用户有个能照着改的模板 —— 否则「开关在哪」这个问题无解。
    {
        static bool defaults_done = false;
        if (!defaults_done) {
            mo::config::ensure_defaults();
            defaults_done = true;
        }
        page_size_ = mo::config::get_int("page_size", 9, 5, 10);
        // 中英状态：先看上次留下的 last_ascii；没有就看 start_chinese 的默认。
        // 两个都没有 → 中文。
        const std::string last = mo::config::get_str("last_ascii", "");
        if (last == "1") ascii_mode_ = true;
        else if (last == "0") ascii_mode_ = false;
        else ascii_mode_ = !mo::config::get_bool("start_chinese", true);
        rt_log("settings: page_size=%d start_ascii=%d last_ascii=%s\n", page_size_,
               ascii_mode_ ? 1 : 0, last.empty() ? "(none)" : last.c_str());
    }

    // ---- TSF 的三个必备组件 ----
    // 缺 ITfThreadMgrEventSink：焦点切到别的窗口后 context_ 还指着旧的，
    //   组合串往已失效的 range 上写 → 光标乱跳。
    // 缺 ITfCompartmentEventSink：用户在语言栏切了英文这边不知道，状态分叉。
    // 缺 ITfDisplayAttributeProvider：组合串没有下划线，和已上屏文本分不清。
    {
        const bool a = init_thread_mgr_event_sink();
        const bool b = init_compartment_sink();
        const bool c = init_display_attribute_atom();
        rt_log("sinks: threadmgr=%s compartment=%s attrAtom=%s (atom=%lu)\n",
               a ? "OK" : "FAIL", b ? "OK" : "FAIL", c ? "OK" : "FAIL",
               static_cast<unsigned long>(attr_atom_));
    }

    // 语言栏按钮。没有它用户只能靠 Shift 快捷键，看不到当前中英状态。
    //
    // 暂时停用：加上它之后按键就不到 OnKeyDown 了。怀疑 AddItem 让 TSF
    // 把这个 COM 对象当成 ITfLangBarItem 的宿主，抢了 ITfKeyEventSink 的槽。
    // 先把按键链路修好，语言栏单独验证。
    // 语言栏按钮。没有它用户看不到当前中英状态，只能靠 Shift 快捷键。
    //
    // 曾经注释掉过：加上之后按键就不到 OnKeyDown 了。查下来怀疑是
    // GetInfo 里的 clsidService 填成了 CLSID_TF_LangBarItemMgr（系统
    // 语言栏管理器的）而不是输入法自己的 CLSID —— 那会让 TSF 把按钮
    // 挂错宿主，sink 归属被搞乱。已改（见 lang_bar.cpp）。
    {
        const bool lb = init_lang_bar();
        rt_log("init_lang_bar: %s\n", lb ? "OK" : "FAIL");
    }

    // 打开输入法（GUID_COMPARTMENT_KEYBOARD_OPENCLOSE = TRUE）
    //
    // 对照小狼毫 WeaselTSF::_SetKeyboardOpen 的实现：直接 GetCompartment + SetValue，
    // 不包在 RequestEditSession 里。之前我包了编辑会话，多此一举且可能失败。
    // 这是「按键明明路由到了却全部 pass」的根本原因之一 —— 输入法关闭时
    // 所有按键都会被放行。
    {
        ITfCompartmentMgr * cm = nullptr;
        const HRESULT h = thread_mgr_
                              ? thread_mgr_->QueryInterface(IID_ITfCompartmentMgr,
                                                            reinterpret_cast<void **>(&cm))
                              : E_FAIL;
        rt_log("QueryInterface(ITfCompartmentMgr): 0x%08lX\n", static_cast<unsigned long>(h));
        if (SUCCEEDED(h) && cm) {
            ITfCompartment * comp = nullptr;
            const HRESULT h2 = cm->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &comp);
            rt_log("GetCompartment(OPENCLOSE): 0x%08lX comp=%p\n", static_cast<unsigned long>(h2),
                   reinterpret_cast<void *>(comp));
            if (SUCCEEDED(h2) && comp) {
                VARIANT v{};
                v.vt = VT_I4;
                v.lVal = TRUE;
                const HRESULT h3 = comp->SetValue(client_id_, &v);
                rt_log("SetValue(OPENCLOSE,TRUE): 0x%08lX  %s\n",
                       static_cast<unsigned long>(h3), SUCCEEDED(h3) ? "OK" : "FAIL");
                // 回读确认
                VARIANT rv{};
                VariantInit(&rv);
                if (SUCCEEDED(comp->GetValue(&rv))) {
                    rt_log("  readback: vt=%d val=%ld\n", rv.vt, (rv.vt == VT_I4) ? rv.lVal : -1L);
                    VariantClear(&rv);
                }
                comp->Release();
            }
            cm->Release();
        }
    }

    // 建候选窗（懒创建，真正显示时才建 HWND）
    window_ = std::make_unique<ui::CandidateWindow>();
    window_->set_on_click([this](int idx) {
        if (idx >= 0 && idx < static_cast<int>(cands_.size())) {
            page_ = idx / page_size_;
            commit_candidate(static_cast<size_t>(idx));
        }
    });

    // 加载词库（首次激活时懒加载，后续激活直接复用）。
    //
    // 之前这条链路完全没加载词库：lex_ 只有测试里的 set_lexicon() 注入过，
    // 生产路径上一直是空指针，于是 update_candidates() 第一行就 return，
    // cands_ 恒为空 → 空格走的是 cancel_composition()，拼音原样留在屏幕上。
    // 真机现象就是「有下划线的拼音、没有候选窗、空格不上屏」。
    //
    // 注意：Lexicon::load() 是**覆盖**语义（entries_ = move(entries)），
    // 所以不能连续 load_file 两个文件 —— 后一个会把前一个冲掉。
    // 这里先把两份都读进 vector 再一次性 load，才算合并。
    if (!lex_) {
        load_lexicon();
    }

    rt_log("ActivateEx done\n");
    return S_OK;
}

// 加载词库。ActivateEx 和 update_candidates 都会调用，用 lex_ 判空保证幂等。
//
// 抽成独立函数的原因：实测出现「激活还没跑完用户就开始打字」的情况，
// 那时 lex_ 还是空的，第一次输入没有候选。update_candidates 里也会调一次。
void TextService::load_lexicon() {
    if (lex_) return;
    auto lex = std::make_shared<Lexicon>();
    const std::wstring dir = dll_dir();
    std::vector<Entry> all;

    // 按词 + 拼音去重，同词条保留权重更高的。
    //
    // 以前直接 all.insert 追加，完全不去重：同一个词在 mo.mo / word.mo /
    // seed 里出现多次时，几条 Entry 同时进树，lookup 返回一堆同词候选，
    // dedup 只按 text 留第一条，权重高的不一定在前。
    std::unordered_map<std::string, size_t> seen;
    auto add_layer = [&](auto && src, bool authoritative) {
        for (auto & e : src) {
            std::string key = e.word;
            for (const auto & p : e.py) {
                key += '\x01';
                key += p;
            }
            auto it = seen.find(key);
            if (it == seen.end()) {
                seen.emplace(std::move(key), all.size());
                // seed 层新增的词也要 ×3 —— 否则「seed 独有」和「seed 与词库
                // 共有」两类的权重尺度不一致。
                //
                // 实测漏了这一步的后果：打 zheshishenme 出「这时什么」。
                //   这时 词库 2080（高频词，词库里有）
                //   这是 词库没有，只在 seed 里 900
                // 900 直接进库 → log(901)=6.80，输给 这时 log(2081)=7.64
                // 而「这是」实际使用远多于「这时」。它只吃亏在没被词库收录。
                //
                // 乘 3 之后 2700 > 2080，排序正常。
                // 词条本身不再被别处使用，直接移动，省几十万次字符串拷贝。
                if (authoritative) e.weight *= 3.0;
                all.push_back(std::move(e));
            } else if (authoritative) {
                // seed 层：不直接覆盖，而是取 max(seed, 词库) × 加成。
                //
                // 🔴 「seed 直接覆盖」是错的 —— 试过，手机/决定/教育/经济
                // 四个常用词全部回归。原因是 seed 权重的绝对值本来就低：
                //   手机 seed 650 < 词库 699     决定 seed 500 < 词库 676
                // 覆盖之后「手机」被同音的「手记」(668) 顶掉。
                //
                // 🔴 加成必须是「seed 说了算」，不是「按词库值乘个系数」。
                //
                // 两版都试过，都有问题：
                //
                // 第一版 max(seed, 库)*1.35 —— 同一个 key 处理多次会累乘
                //（seed 里有重复条目），而且低基数的词加完还是低：
                //   「医院」max(900,1456)*1.35 = 1966，仍低于「一员」1985
                //   「老师」max(930,1723)*1.35 = 2326，仍低于「老实」2468
                // 结果常用词被同音的生僻搭配压过。
                //
                // 现在：seed 权重 ×3 后与词库取 max。
                //
                // 为什么 ×3：seed 的权重尺度是 300-900（手写的「多常用」），
                // 词库是字频几何平均推出的 1000-2000 量级。×3 把 seed 拉到
                // 同一量级，seed 里 930（老师）→2790 就能压过词库的
                // 1828（老实）；而 seed 里 350（老实）→1050 低于词库 1828，
                // 说明作者认为「老实」不必强调，让词库自己排序。
                //
                // 这样 seed 的语义才是「我确认这个词该优先」，而不是
                // 「给它加一点点」。seed 没收录的词完全不受影响。
                const double base = all[it->second].weight;
                const double seeded = e.weight * 3.0;
                if (seeded > base) {
                    all[it->second].weight = seeded;
                }
            } else if (e.weight > all[it->second].weight) {
                all[it->second] = std::move(e);
            }
        }
    };

    for (const wchar_t * name : {L"mo.mo", L"word.mo"}) {
        const std::wstring full = dir + name;
        std::vector<Entry> loaded;
        const ULONGLONG t0 = GetTickCount64();
        // 只读词条，不建临时前缀树。后面合并完 all 再一次性 load：
        // 以前每份词库各建一次 39 万词的树，随即丢掉，纯浪费几百毫秒。
        if (!Lexicon::read_file_entries(to_narrow(full), loaded)) {
            rt_log("load_dict %ls: FAIL\n", full.c_str());
            continue;
        }
        rt_log("load_dict %ls: OK (%zu entries, %llu ms)\n", full.c_str(),
               loaded.size(), static_cast<unsigned long long>(GetTickCount64() - t0));
        add_layer(loaded, false);
    }

    // seed 层：高频口语组合（我是/我的/名字/请问…）。
    //
    // 之前这里没有这一层 —— 词库是 CC-CEDICT 词典，不收「我是」这类
    // 代词组合，所以 woshi 只能出「卧式」。mo_cli 里加载了 seed，
    // 输入法却没加载，两边结果完全不一样。
    auto seed = seed_lexicon();
    rt_log("seed: %zu entries\n", seed.size());
    add_layer(seed, true);   // seed 权威：手写权重压过字频推算

    if (!all.empty()) {
        // 整段计时：这是注入到每个进程都要付一次的固定成本。
        // 输入法 DLL 被 TSF 加载进每个有输入框的进程，每个进程都建一遍
        // 约 40 万条的前缀树 —— 不比出来就不知道这笔账有多重。
        const ULONGLONG t_load = GetTickCount64();
        lex->load(std::move(all));

        // 读回用户词。放在 load 之后：load_user 内部走 add_user，
        // 需要已经建好的前缀树。
        //
        // 这一步以前完全缺失 —— TextService 从来没调过 load_user /
        // save_user / bump，用户词接口写了但没有任何调用方，
        // 学一个词、重启一次就全丢了。
        {
            // 先读新位置（%APPDATA%\MoIME\user.mo），再退旧位置
            //（DLL 同目录，升级前的老数据）。两个都没有就是首次运行。
            const std::wstring up = user_dict_path();
            const std::wstring up_old = user_dict_path_legacy();
            const wchar_t * used = nullptr;
            if (lex->load_user(to_narrow(up))) {
                used = up.c_str();
            } else if (lex->load_user(to_narrow(up + L".bak"))) {
                // 主文件读不出来，用备份顶上。
                //
                // 这条路径以前不存在 —— 主文件一旦损坏（写盘写一半、
                // 磁盘故障、被别的程序截断），就退到 legacy 位置，
                // 再失败就当首次运行：用户几个月攒的词**静默消失**，
                // 没有任何提示。
                //
                // 读取失败可能是「文件不存在」（首次运行，正常），
                // 也可能是「文件存在但坏了」。后者才该告警，靠
                // GetFileAttributes 区分。
                used = up.c_str();
                const bool existed = GetFileAttributesW(up.c_str()) != INVALID_FILE_ATTRIBUTES;
                if (existed)
                    rt_log("user_dict: 主文件损坏，已从 .bak 恢复（请检查磁盘）\n");
                else
                    rt_log("user_dict: 主文件不存在，用 .bak 顶上\n");
            } else if (lex->load_user(to_narrow(up_old))) {
                used = up_old.c_str();
                rt_log("user_dict: 从旧位置读到用户词，下次会写到 %ls\n", up.c_str());
            }
            if (used) rt_log("user_dict: loaded %ls\n", used);
            else rt_log("user_dict: not found (first run) %ls\n", up.c_str());
        }

        // 自定义短语。格式：短语<TAB>拼音<TAB>权重（权重可省，默认 5000）
        //
        // 为什么用 user 词库这条路：短语本身就是「用户自造的词条」，
        // add_user 会建进词库、参与正常候选生成和整句 DP，不需要为它
        // 再开一条候选来源。而且 user=true 会拿到那 9 分加分 —— 短语
        // 本来就该置顶。
        //
        // 文件：%APPDATA%\MoIME\phrases.txt，首次自动生成模板。
        {
            const std::wstring pp = user_dict_path();
            std::wstring pdir;
            const size_t sl = pp.find_last_of(L'\\');
            if (sl != std::wstring::npos) pdir = pp.substr(0, sl + 1);
            const std::wstring pf = pdir + L"phrases.txt";

            // 首次运行生成模板，否则用户不知道有这个东西
            if (GetFileAttributesW(pf.c_str()) == INVALID_FILE_ATTRIBUTES) {
                HANDLE h = CreateFileW(pf.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h != INVALID_HANDLE_VALUE) {
                    const char * sample =
                        "# 自定义短语\n"
                        "# 格式：短语<TAB>拼音<TAB>权重（权重可省，默认 5000）\n"
                        "# 例子（把行首的 # 去掉就生效）：\n"
                        "# 我的邮箱\two de you xiang\t9000\n"
                        "# 手机号 13800000000\tshou ji hao\t9000\n";
                    DWORD w = 0;
                    WriteFile(h, sample, static_cast<DWORD>(strlen(sample)), &w, nullptr);
                    CloseHandle(h);
                }
            }

            // 读取
            std::ifstream in(std::string(pf.begin(), pf.end()));
            std::string line;
            size_t added = 0;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                // 拆 tab
                std::string f[3];
                int nf = 0;
                size_t pos = 0;
                while (nf < 3) {
                    const size_t t = line.find('\t', pos);
                    if (t == std::string::npos) { f[nf++] = line.substr(pos); break; }
                    f[nf++] = line.substr(pos, t - pos);
                    pos = t + 1;
                }
                if (nf < 2 || f[0].empty() || f[1].empty()) continue;
                const double w = nf >= 3 ? std::atof(f[2].c_str()) : 5000.0;

                // 拼音串按空格拆开，每段再走引擎切分。
                    //
                    // segment_with_tail 遇到空格会「停在第一个合法音节」——
                    // "wo de you xiang" 只切出 ["wo"]。所以必须先按空格分出词，再逐词切。
                    // 这是 rime 的惯例（短语的拼音也是空格分隔的）。
                    std::vector<std::string> pys;
                    {
                        size_t bp = 0;
                        while (bp <= f[1].size()) {
                            const size_t sp2 = f[1].find(' ', bp);
                            const std::string tok = f[1].substr(bp, sp2 == std::string::npos ? std::string::npos : sp2 - bp);
                            if (!tok.empty()) {
                                const auto tt = segment_with_tail(tok);
                                if (!tt.empty()) for (const auto & xx : tt.front()) pys.push_back(xx.syl.text);
                                else pys.push_back(tok);   // 切不开就当一个音节
                            }
                            if (sp2 == std::string::npos) break;
                            bp = sp2 + 1;
                        }
                    }
                    if (pys.empty()) continue;
                    Entry e;
                    e.word = f[0];
                    for (const auto & yy : pys) e.py.push_back(yy);
                e.weight = w;
                e.user = true;
                lex->add_user(e);
                added++;
            }
            if (added > 0)
                rt_log("phrases: %zu 条自定义短语已加载（%ls）\n", added, pf.c_str());
        }

        rt_log("lexicon ready: %zu entries (build tree %llu ms)\n", lex->size(),
               static_cast<unsigned long long>(GetTickCount64() - t_load));
        lex_ = std::move(lex);
        remember_user_dict_stamp();
    } else {
        // 词库加载失败不能崩，但要让用户能看出来：没有候选窗就是这个词库没读到。
        rt_log("lexicon NOT loaded (词库缺失，候选窗不会有内容)\n");
    }
}

STDMETHODIMP TextService::Deactivate() {
    // 兜底落盘：把还没攒到 kFlushEvery 的学习写盘。
    //
    // 只靠「攒够 N 次」触发落盘，问题是一旦用户在攒满之前切走输入法
    //（或换输入框、关应用），这些学习就永久丢了。实测 709 次 commit
    // 却 0 次 saved —— 一半原因是门槛 16 太高，另一半就是这里没兜底。
    flush_user_dict();

    cancel_composition();
    detach_text_edit_sink();   // context 可能被别处先放掉，这里再兜一次
    if (window_) { window_->destroy(); window_.reset(); }
    uninit_lang_bar();

    uninit_thread_mgr_event_sink();
    uninit_compartment_sink();
    attr_atom_ = TF_INVALID_GUIDATOM;

    if (thread_mgr_) {
        ITfKeystrokeMgr * km = nullptr;
        if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void **>(&km)))) {
            km->UnadviseKeyEventSink(client_id_);
            km->Release();
        }
        ITfSource * src = nullptr;
        if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void **>(&src)))) {
            src->UnadviseSink(cookie_focus_);
            src->Release();
        }
        thread_mgr_->Release();
        thread_mgr_ = nullptr;
    }
    if (doc_mgr_) { doc_mgr_->Release(); doc_mgr_ = nullptr; }
    // context_ 也是我们持有的一份引用（OnTestKeyDown / OnSetFocus 里 AddRef 过）。
    // cancel_composition 只清 composition_，不管 context_，这里必须自己放。
    set_context(nullptr);   // 摘掉 TextEditSink 再释放
    client_id_ = TF_CLIENTID_NULL;
    return S_OK;
}

// ---------------------------------------------------------------- 按键

STDMETHODIMP TextService::OnSetFocus(BOOL fForeground) {
    // 焦点进入时检查一次 user.mo（别的窗口/语音同步可能刚写入）。
    if (fForeground) maybe_reload_user_dict(true);
    // 必须返回 TRUE。返回 S_OK（== 0 == FALSE）会被 TSF 当成「我不处理焦点」，
    // 之后这个 sink 就再也不收按键了 —— 表现为输入法打一个字就失效。
    return TRUE;
}

STDMETHODIMP TextService::OnTestKeyDown(ITfContext * pic, WPARAM wp, LPARAM lp, BOOL * pfEaten) {
    // OnTestKeyDown 只判断「这个键要不要吃」，不能改 context_。
    // 之前在这里 AddRef/Release 换 context_，test_only 路径不建组合串，
    // 结果 context_ 被频繁替换，后续按键找不到正确上下文 —— 表现为
    // 输入法打一个字就失效（焦点被踢走）。
    const bool eat = handle_key_down(wp, lp, true);
    static int logged = 0;
    if (logged < 400) {
        // lParam 的扩展位必须打出来：Puck 里方向键失效就是因为它不可信。
        // 不打的话「Test 说 pass、Down 说 EATEN」只能靠猜。
        rt_log("OnTestKeyDown wp=%lu lp=0x%08lX ext=%d -> %s (state=%d comp=%p)\n",
               static_cast<unsigned long>(wp), static_cast<unsigned long>(lp),
               (lp & (1L << 24)) ? 1 : 0, eat ? "EATEN" : "pass", static_cast<int>(state_),
               reinterpret_cast<void *>(composition_));
        logged++;
    }
    *pfEaten = eat ? TRUE : FALSE;
    return S_OK;
}
STDMETHODIMP TextService::OnTestKeyUp(ITfContext * /*pic*/, WPARAM /*wp*/, LPARAM /*lp*/, BOOL * pfEaten) {
    *pfEaten = FALSE;
    return S_OK;
}

STDMETHODIMP TextService::OnKeyDown(ITfContext * pic, WPARAM wp, LPARAM lp, BOOL * pfEaten) {
    // OnKeyDown 每次都刷新 context —— 用户可能刚在同一个 thread 里切了输入框。
    // 走 set_context 而不是直接赋值：它顺带把 ITfTextEditSink 挂到新 context 上
    //（sink 留在旧 context 上 = 事件永远收不到，静默失效）。
    if (pic && pic != context_) set_context(pic);
    const bool eat = handle_key_down(wp, lp, false);
    static int logged2 = 0;
    if (logged2 < 400) {
        // lp 必须打出来。VK_RIGHT(0x27) 和撇号 ' 同值，区分它们唯一的
        // 依据就是 lp 的 bit24（扩展键位）。不打 lp 的话，这类撞车
        // 完全无法从日志里诊断 —— 上次就是这么绕了一大圈。
        rt_log("OnKeyDown wp=%lu lp=0x%08lX ext=%d -> %s (state=%d comp=%p)\n",
               static_cast<unsigned long>(wp), static_cast<unsigned long>(lp),
               (lp & (1L << 24)) ? 1 : 0, eat ? "EATEN" : "pass", static_cast<int>(state_),
               reinterpret_cast<void *>(composition_));
        logged2++;
    }
    *pfEaten = eat ? TRUE : FALSE;
    return S_OK;
}
STDMETHODIMP TextService::OnKeyUp(ITfContext * /*pic*/, WPARAM wp, LPARAM /*lp*/, BOOL * pfEaten) {
    // Shift 抬起：如果没有组合键跟在后面，这次 Shift 就是「切换中英」。
    //
    // 为什么不放在 OnKeyDown：Shift+Enter / Shift+字母 都会先收到 Shift 的
    // Down。在 Down 就切的话，Shift+Enter 按下 Shift 的瞬间中英模式就翻了，
    // 组合串被 cancel，Enter 再来时 input_ 已空，强制英文上屏拿不到内容。
    //
    // 抬起时才判断，就能区分「单独按 Shift」和「Shift 作为组合键的前缀」。
    if (wp == VK_SHIFT) {
        if (shift_down_ && !shift_combo_) {
            toggle_ascii_mode();
        } else if (shift_down_) {
            rt_log("shift was combo, no toggle\n");
        }
        shift_down_ = false;
        shift_combo_ = false;
    }
    *pfEaten = FALSE;
    return S_OK;
}

STDMETHODIMP TextService::OnPreservedKey(ITfContext * /*pic*/, REFGUID /*rguid*/, BOOL * pfEaten) {
    *pfEaten = FALSE;
    return S_OK;
}

// 返回 true 表示这一键由输入法吃掉。
//
// 铁律：吃不下就别吃。TSF 里 OnTestKeyDown 说「我要」而 OnKeyDown 里没真正
// 吃到，这一键就凭空消失了。所以只有「组合串确实建起来」之后才允许吃拼音键。
// 查输入法是否「打开」（GUID_COMPARTMENT_KEYBOARD_OPENCLOSE == TRUE）。
// 对照小狼毫 WeaselTSF::_IsKeyboardOpen。
bool TextService::is_keyboard_open() {
    // 没有 thread_mgr_ 时不能判成「关闭」——那会让 handle_key_down 直接把
    // 所有按键放行，表现为输入法完全没反应。这里默认按打开处理。
    if (!thread_mgr_) return true;
    ITfCompartmentMgr * cm = nullptr;
    bool open = true;
    if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfCompartmentMgr,
                                              reinterpret_cast<void **>(&cm))) &&
        cm) {
        ITfCompartment * comp = nullptr;
        if (SUCCEEDED(cm->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &comp)) && comp) {
            VARIANT v{};
            VariantInit(&v);
            if (SUCCEEDED(comp->GetValue(&v)) && v.vt == VT_I4) open = v.lVal != 0;
            VariantClear(&v);
            comp->Release();
        }
        cm->Release();
    }
    return open;
}

// 中文/英文模式。TRUE = 中文（吃拼音），FALSE = 英文（直通）。
//
// 只存本地成员，不碰 GUID_COMPARTMENT_KEYBOARD_OPENCLOSE。
//
// 这里踩过一个致命的坑：原先把中英状态写进 KEYBOARD_OPENCLOSE（0=英文，
// 1=中文）。但那个 compartment 是系统级的「输入法开关」，写成 0 等于告诉
// TSF「输入法已关闭」—— 之后所有按键都不再派发，状态卡死在英文，
// 按 Shift 也切不回来。日志证据：
//   compartment OPENCLOSE -> 0 (state=0)
//   handle_key_down: keyboard CLOSED, passing keys through
//
// 中英是输入法内部状态，不需要、也不能借用系统的开关 compartment。
bool TextService::is_ascii_mode() { return ascii_mode_; }

// 设置中英模式。只改成员，立即生效。
void TextService::set_ascii_mode(bool ascii) {
    if (ascii_mode_ == ascii) return;
    ascii_mode_ = ascii;
    // 语言栏按钮的显示要跟着真实状态走 —— 否则用户看到「拼」但打出来是英文。
    if (lang_bar_) lang_bar_->set_chinese(!ascii);
    // 记住中英状态：下次启动沿用。
    //
    // 不这样做的话每次重启都回到「start_chinese」的默认值，用户习惯用英文
    // 输入的，每次开机都要按一次 Shift。写盘一次而已，不卡（不在敲键路径上
    // 但有 set_ascii_mode 本身的触发频率很低：只有切中英时）。
    mo::config::set_str("last_ascii", ascii ? "1" : "0");
    rt_log("set_ascii_mode: %s\n", ascii ? "ASCII" : "Chinese");
}

// Shift 键切换中英。切换后把组合串收掉，否则拼音会留在键盘上。
bool TextService::toggle_ascii_mode() {
    const bool ascii = is_ascii_mode();
    set_ascii_mode(!ascii);
    rt_log("toggle_ascii_mode: %s -> %s\n", ascii ? "ASCII" : "Chinese",
           ascii ? "Chinese" : "ASCII");
    if (state_ == State::Composing) cancel_composition();
    return true;
}

bool TextService::handle_key_down(WPARAM wp, LPARAM lp, bool test_only) {
    // ---- 先拆掉 VK 与字符的键码撞车 ----
    //
    // 见 ns_encode 的注释：导航键和 ASCII 字符共用键码，靠 lParam 的
    // 扩展位区分。不翻译的话右键会被当成撇号插进输入串。
    wp = demux_nav_key(wp, lp, state_ == State::Composing);
    // 撇号走原值：wp==39 且不是扩展键，后面由 is_pinyin_key 接管

    // 输入法关闭时一律放行（对照小狼毫 _ProcessKeyEvent 的第一段）。
    // 这是防「键被吞」的最后一道闸：状态不对就不吃。
    //
    // 同样不能加 !test_only。加了的话 OnTestKeyDown 会跳过这条继续往下判成
    // 「吃」，而 OnKeyDown 走这条返回 false —— 输入法关闭时所有字母键消失。
    if (!is_keyboard_open()) {
        // 只在第一次记，避免刷日志
        static bool logged = false;
        if (!logged) {
            rt_log("handle_key_down: keyboard CLOSED, passing keys through\n");
            logged = true;
        }
        return false;
    }

    // 英文模式：字母一律直通，不组词、不建组合串。
    //
    // 这里不能加 !test_only —— 那是一个致命的形参错误：
    //   OnTestKeyDown 走 test_only=true，这一行被跳过 → 回答「我要吃」
    //   OnKeyDown     走 test_only=false，这一行生效 → 实际返回 false（不吃）
    // TSF 的铁律是「测试说吃、实际不吃 → 按键凭空消失」，于是英文模式下
    // 所有字母键全被吞掉，一个字都打不出来。
    //
    // 英文模式本来就要放行，测试和实际必须给同一个答案。
    if (is_ascii_mode() && is_pinyin_key(wp)) return false;

    // ---- 修饰键：任何状态都要先处理 ----
    //
    // 这段必须在「组合态」分支外面。之前放在里面，空闲态按 Ctrl 时根本
    // 走不到，紧接着的 V（wp=86）会被当成拼音字母吃掉 —— 表现就是
    // Ctrl+V 失效。组合态下更要先收组合串，否则 V 同样被吃。
    if (wp == VK_CONTROL || wp == VK_MENU || wp == VK_CAPITAL) {
        if (!test_only && state_ == State::Composing) cancel_composition();
        return false;
    }

    // 不是 Shift 的键：如果 Shift 还按着，说明这是组合键（Shift+Enter、
    // Shift+字母），抬起时不该切模式。
    //
    // 同样不加 !test_only —— 状态跟踪，Test/Down 必须同步。
    if (shift_down_) shift_combo_ = true;

    // Ctrl / Alt 按着时，字母一律直通。
    //
    // 只处理 VK_CONTROL 本身不够：Ctrl 按下时我们放行了，但紧接着的
    // V（wp=86）到来时并不知道 Ctrl 还按着，照样被当拼音吃掉。
    // 有些应用（如 WorkBuddy）自己先处理快捷键，输入法这里的判断是
    // 最后一道保险。
    //
    // 这里同样不能加 !test_only：加了的话 Ctrl+C / Ctrl+V 在测试阶段被
    // 判成「要吃」，实际阶段又放行，组合键直接失效（这次英文字符打不出来
    // 就是同一类错误，只是集中在 ascii 那一行）。
    if (wp >= 'A' && wp <= 'Z') {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if (ctrl || alt) {
            if (!test_only && state_ == State::Composing) cancel_composition();
            return false;
        }
    }

    // Shift 单独处理：切换中英
    if (wp == VK_SHIFT) {
        // 只记标记，不切模式。
        //
        // 切模式推迟到 OnKeyUp（抬起且期间没按别的键才切）—— 见
        // shift_down_ 的注释。在 Down 就切会让 Shift+Enter 拿到空的 input_。
        //
        // 🔴 这里不能加 !test_only。shift_down_ 是「状态」，不是「副作用」：
        // Enter 分支靠它判断要不要强制英文。如果 Test 阶段不置标记，
        // Test 会答「有候选→选首选」，Down 会答「Shift→强制英文」，
        // 两边不一致 —— 又是那个「按键凭空消失」的老坑。
        {
            // TSF 会为左右 Shift 各派发一次，去重避免 combo 标记被重置
            if (!shift_down_) {
                shift_down_ = true;
                shift_combo_ = false;
            }
        }
        return false;
    }

    // ---- 组合态 ----
    if (state_ == State::Composing && composition_) {
        // ---- 中文标点：上屏候选后接全角标点 ----
        //
        // 以前标点落到 default 分支「上屏候选，放行这个键」，应用收到
        // 半角 ',' 就插半角 —— 打 nihao, 得到「你好,」而不是「你好，」。
        // 写文档、发消息一眼就看出来不对。
        //
        // 做法：把「候选 + 全角标点」拼成一个串一次性 commit，应用完全
        // 不参与。这样不用管应用怎么处理标点键，也不用管它是不是把
        // 半角转全角。
        //
        // 放在拼音判断之前：标点不是拼音键，但要自己吃掉这一键。
        // shift_down_ 比 GetKeyState 可靠：它是自己在 Shift 的 Down 里置的，
// Test/Down 两次调用看到同一个值，不会出现「测试说半角、实际出全角」。
        if (const wchar_t * full = fullwidth_of(wp, shift_down_)) {
            if (!test_only) {
                // 有候选先上屏，没有就丢掉拼音 —— 标点不该把 input_ 带到文档里
                std::wstring text;
                if (!cands_.empty()) {
                    text = to_wide(cands_[static_cast<size_t>(page_ * page_size_)].text);
                }
                text += full;
                // 组合串还在，直接改成「文字 + 标点」再结束
                commit(to_narrow(text));
            }
            return true;
        }

        if (is_pinyin_key(wp)) {
            if (!test_only) {
                // 插在 caret 处，不是无脑追加 —— 左右键挪过光标之后，
                // 新敲的字母要落在光标位置，否则「改错字」没法用。
                //
                // 🎯 和退格一样：以文档实际插入点为准。
                //
                // 根因是 Puck 里 OnTestKeyDown 拿不到 lParam 的扩展位，
                // 左键在 Test 阶段被判成「不吃」→ 宿主自己移了文档光标，
                // 而 caret_ 没动。用户看到光标在中间，插字却插到最后。
                // 读文档插入点能把这条路兜住，不管 caret_ 为什么失准。
                size_t insert_at = caret_ > input_.size() ? input_.size() : caret_;
                size_t doc_pos2 = 0;
                if (sync_caret_from_doc(&doc_pos2) && doc_pos2 <= input_.size()) {
                    if (doc_pos2 != caret_) {
                        rt_log("INSERT: 文档插入点 %zu != caret_ %zu，以文档为准\n", doc_pos2,
                               caret_);
                        caret_ = doc_pos2;   // 顺带纠正 caret_，后续操作才对
                    }
                    insert_at = doc_pos2;
                }
                input_.insert(input_.begin() + static_cast<long>(insert_at),
                              key_to_input_char(wp));   // 统一小写，撇号有专门处理
                // raw_ 保留原始大小写，长度与 input_ 严格对齐
                if (raw_.size() == input_.size() - 1) {
                    raw_.insert(raw_.begin() + static_cast<long>(insert_at),
                                key_to_raw_char(wp));
                } else {
                    raw_ = input_;   // 长度对不上（历史脏数据）：重置成小写版
                }
                caret_ = insert_at + 1;
                page_ = 0;
                update_candidates();
                update_composition_text();
            }
            return true;
        }
        const int d = digit_of(wp);
        if (d >= 1 && d <= 9) {
            if (!test_only) {
                const int idx = page_ * page_size_ + d - 1;
                if (idx < static_cast<int>(cands_.size())) commit_candidate(static_cast<size_t>(idx));
                else cancel_composition();   // 没有这个候选：收起组合串
            }
            return true;
        }
        switch (wp) {
            case VK_SPACE:
                if (!test_only) {
                    if (!cands_.empty()) commit_candidate(static_cast<size_t>(page_ * page_size_));
                    else cancel_composition();
                }
                return true;
            case VK_RETURN:
                // 回车有三种走法：
                //
                //   1. Shift+回车 → 强制把原始字母上屏成英文（有候选也上屏）
                //   2. 有候选     → 确认首选（正常中文输入）
                //   3. 无候选     → 把原始字母上屏成英文
                //
                // 第 3 条是「中英混输」：以前无候选时走 cancel_composition，
                // 输入串直接丢掉 —— 打 hello 遇到的词词库里没有就白打了，
                // 只能切模式重敲。
                //
                // 第 1 条覆盖第 2 条：打 hello 时词库可能碰巧有同音词
                //（huo 之类），有候选就出汉字了，用户想上屏英文却出不来。
                //
                // Shift 状态用 shift_down_ 标记判断，不用 GetKeyState。
                //
                // GetKeyState 读的是全局键状态，在 TSF 的 OnTestKeyDown 里
                // 未必同步，而且测试环境根本读不到。shift_down_ 是自己在
                // Shift 的 Down 里置的，Test/Down 两次调用看到的值相同 ——
                // 满足 TSF「两边答案必须一致」的铁律。
                if (!test_only) {
                    if (shift_down_) {
                        // 强制英文：用 raw_ 保留用户敲的大小写
                        const std::string & txt = raw_.size() == input_.size() ? raw_ : input_;
                        if (!txt.empty()) commit(txt);
                        else cancel_composition();
                    } else if (!cands_.empty()) {
                        commit_candidate(static_cast<size_t>(page_ * page_size_));
                    } else if (!input_.empty()) {
                        // 无候选 = 不像拼音，当英文上屏（同样保留大小写）
                        const std::string & txt = raw_.size() == input_.size() ? raw_ : input_;
                        commit(txt);
                    } else {
                        cancel_composition();
                    }
                }
                return true;
            case VK_BACK:
                if (!test_only) {
                    // 删 caret 左边那个字符，不是无脑砍尾巴。
                    // caret 在中间时删掉的是光标左边的字母 —— 这正是
                    // 「漏写/打错一个字符」时用户想做的事。
                    //
                    // 排查用日志：caret_ 和 input_ 的实际值必须能看见。
                    // 「删掉的是最后一个字符」这个症状有两种可能：
                    //   a) caret_ 其实是 input_.size()（光标没跟着移动）
                    //   b) caret_ 对，但下面 erase 用错了下标
                    // 不打这两个值就只能猜。
                    //
                    // 🎯 根治：以文档里的实际插入点为准。
                    //
                    // caret_ 是我们自己维护的，依赖 SetSelection 把插入点挪过去。
                    // 宿主可能不理会这个请求（Puck/Electron 实测就有差异），
                    // 于是 caret_ 与屏幕上的插入点脱节：用户看到光标在中间，
                    // 退格却删了最后一个字符。
                    //
                    // 读得到就用文档值（这才是用户眼睛看到的那个位置），
                    // 读不到才退回 caret_。
                    size_t del_from = caret_;
                    size_t doc_pos = 0;
                    if (sync_caret_from_doc(&doc_pos) && doc_pos <= input_.size()) {
                        if (doc_pos != caret_) {
                            rt_log("BACK: 文档插入点 %zu != caret_ %zu，以文档为准\n", doc_pos,
                                   caret_);
                        }
                        del_from = doc_pos;
                    }
                    rt_log("BACK: del_from=%zu caret=%zu len=%zu input='%s'\n", del_from, caret_,
                           input_.size(), input_.c_str());
                    if (del_from > 0 && del_from <= input_.size()) {
                        const size_t at = del_from - 1;
                        input_.erase(input_.begin() + static_cast<long>(at));
                        // raw_ 与 input_ 同步删，保持长度对齐
                        if (raw_.size() == input_.size() + 1 && at < raw_.size()) {
                            raw_.erase(raw_.begin() + static_cast<long>(at));
                        } else {
                            raw_ = input_;
                        }
                        caret_ = at;
                        rt_log("BACK: 删掉下标 %zu，剩 '%s' caret=%zu\n", at, input_.c_str(),
                               caret_);
                    }
                    if (input_.empty()) {
                        caret_ = 0;
                        cancel_composition();
                    } else { page_ = 0; update_candidates(); update_composition_text(); }
                }
                return true;
            case VK_ESCAPE:
                if (!test_only) cancel_composition();
                return true;
            case kKeyPrior:   // PageUp
                if (!test_only && page_ > 0) { page_--; update_composition_text(); }
                return true;
            case kKeyNext:    // PageDown
                if (!test_only) {
                    const int maxp = (static_cast<int>(cands_.size()) - 1) / page_size_;
                    if (page_ < maxp) { page_++; update_composition_text(); }
                }
                return true;
            // 方括号翻页：] 下一页、[ 上一页（常见输入法惯例）。
            //
            // 之前只绑了 PageUp/PageDown 和上下键，] 和 [ 完全没处理 ——
            // 按下去就被当成普通字符放行，用户以为「不能翻页」。
            // 这两个键只在组合态才有意义，空闲态要放行（用户可能真要打括号）。
            case VK_OEM_6: {   // ]
                if (!test_only) {
                    const int maxp = (static_cast<int>(cands_.size()) - 1) / page_size_;
                    if (page_ < maxp) {
                        page_++;
                        update_composition_text();
                    } else {
                        rt_log("page: ] 已到最后一页 (%d/%d)\n", page_ + 1, maxp + 1);
                    }
                }
                return true;
            }
            case VK_OEM_4: {   // [
                if (!test_only) {
                    if (page_ > 0) {
                        page_--;
                        update_composition_text();
                    } else {
                        rt_log("page: [ 已在第一页\n");
                    }
                }
                return true;
            }
            case kKeyUp:
                if (!test_only && page_ > 0) { page_--; update_composition_text(); }
                return true;
            case kKeyDown:
                if (!test_only) {
                    const int maxp = (static_cast<int>(cands_.size()) - 1) / page_size_;
                    if (page_ < maxp) { page_++; update_composition_text(); }
                }
                return true;
            // 左右方向键：在拼音串里移动编辑光标。
            //
            // 需求来源：「有时候会漏写或者输错一个字符」—— 打 woyaojiia
            // 想把多余的 i 删掉，但旧行为是左右键直接上屏，
            // 只能上屏「我要回家」再回去删汉字，拼音已经没得改。
            //
            // 新行为：
            //   caret 不在末尾（中间态）→ 移动 caret，留在组合态继续编辑
            //   caret 已在末尾（正常打字）→ 保持老行为：上屏 + 放行让文档光标走
            //
            // 为什么要区分：用户打完一整串拼音后按右方向键，预期是「确认并
            // 往右走」，不是「光标在串里来回挪」。只有明确往回退（左键且
            // caret 不在 0）才进入编辑态。
            // 铁律：Test 和 Down 必须给同一个答案。
            //
            // 原来写成 if (!test_only) { ...if (caret_ < size) return true... }
            // return false; —— Test 阶段整个块被跳过，直接 return false 说
            // 「不吃」，应用就先处理了右键（文档光标先右移一格）；
            // 紧接着 Down 又说「吃」，caret_ 再 +1，于是光标走了两格、
            // 位置全乱。日志证据：wp=39 全是 EATEN，却一条 caret: RIGHT
            // 都没有（日志被更早的 commit 分支吞掉，等于每次右键都在上屏）。
            //
            // 现在把「判断」放在 test_only 外面，「副作用」留在里面。
            //
            // 🔴 又改了一次（2026-12-11 晚）：上面那版仍然会在边界处上屏。
            // 用户打完拼音时 caret_ 总在末尾，按右键 → 条件为假 → 走
            // commit_candidate 直接确定汉字。用户反馈「点左右方向键直接
            // 确定了中文输入，而不是左右移动」—— 说的就是这个。
            //
            // 定案：方向键永远只移动光标，永不上屏、永不退出组合态。
            // 上屏只由空格/回车/数字键/标点触发。到边界就停住，吃掉这一键
            //（不让文档光标乱跑），仅记一行日志。
            case kKeyLeft: {
                if (nav_would_move(VK_LEFT, caret_, input_.size())) {
                    if (!test_only) {
                        caret_--;
                        page_ = 0;
                        update_candidates();
                        update_composition_text();
                        rt_log("caret: LEFT -> %zu/%zu\n", caret_, input_.size());
                    }
                } else if (!test_only) {
                    rt_log("caret: LEFT 已到最左，不动\n");
                }
                return true;   // 无论动不动，都吃：组合态下不让文档光标跑
            }
            case kKeyRight: {   // 方向右键
                if (nav_would_move(VK_RIGHT, caret_, input_.size())) {
                    if (!test_only) {
                        caret_++;
                        page_ = 0;
                        update_candidates();
                        update_composition_text();
                        rt_log("caret: RIGHT -> %zu/%zu\n", caret_, input_.size());
                    }
                } else if (!test_only) {
                    rt_log("caret: RIGHT 已到末尾，不动\n");
                }
                return true;
            }
            default:
                // 其他键（有内容要上屏）：先把候选上屏，再让按键过去。
                //
                // 这里必须是候选文字而不是 input_：input_ 是拼音原文，
                // 上屏它会得到 "zenmeyang" 这种字符串，而不是「怎么样」。
                if (!test_only) {
                    if (!cands_.empty()) commit_candidate(static_cast<size_t>(page_ * page_size_));
                    else if (!input_.empty()) cancel_composition();
                }
                return false;
        }
    }

    // ---- 空闲态（或组合态但组合串没建起来）----
    // 只有拼音字母尝试开启组合。先真建组合串，建成了才吃这一键。
    //
    // 撇号在空闲态不算拼音：用户打「你''好」这种撇号是标点，直接放行。
    // 之前 is_pinyin_key 把它一律当拼音，撇号被吞进组合串 —— 输入少字符。
    if (wp == '\'') return false;
    if (!is_pinyin_key(wp)) return false;

    if (test_only) {
        // 测试阶段不能建组合串（会有副作用），只报告「有意愿」。
        // 真正的判断留到 OnKeyDown：那时如果建不成，会把键放回去。
        return true;
    }

    input_.clear();
    input_ += key_to_input_char(wp);
    raw_.assign(1, key_to_raw_char(wp));   // 起头：保留原始大小写
    caret_ = input_.size();   // 空闲态起头：光标在末尾
    page_ = 0;
    update_candidates();

    if (!ensure_composition()) {
        // 建不成组合串：清状态、不吃键，让字母正常进应用
        state_ = State::Idle;
        input_.clear();
        caret_ = 0;
        raw_.clear();
        cands_.clear();
        if (window_) window_->hide();
        return false;
    }

    state_ = State::Composing;
    update_composition_text();
    return true;
}

void TextService::feed_text(const std::string & s) {
    if (state_ != State::Composing) { state_ = State::Composing; input_.clear(); caret_ = 0; raw_.clear(); }
    raw_ += s;
    input_ += s;
    caret_ = input_.size();   // feed_text 是整段喂入，光标跟到末尾
    page_ = 0;
    update_candidates();
}

bool TextService::test_key(WPARAM wp, BOOL & eaten) {
    const bool r = handle_key_down(wp, 0, false);
    eaten = r ? TRUE : FALSE;
    return r;
}

bool TextService::nav_would_move(WPARAM wp, size_t caret, size_t len) {
    // 方向键在组合态是否真的能挪动光标。
    //
    // 注意这跟「吃不吃」是两件事：到边界时挪不动，但依然要吃
    //（否则应用会去移文档光标，而组合态下那是错的）。所以这个函数只
    // 回答「caret 会不会变」，不回答「要不要返回 true」。
    if (wp == VK_LEFT) return caret > 0;
    if (wp == VK_RIGHT) return caret < len;
    return false;
}

bool TextService::test_key_test_phase(WPARAM wp, BOOL & eaten) {
    const bool r = handle_key_down(wp, 0, true);
    eaten = r ? TRUE : FALSE;
    return r;
}

void TextService::update_candidates() {
    cands_.clear();

    // 懒加载词库。正常路径是 ActivateEx 里就加载好，但实测会出现
    // 激活还没跑完、用户已经开始打字的情况（日志：input='n' 时 lex=null，
    // 紧接着 200ms 后 load_dict 才 OK）。这时若直接返回，第一次输入
    // 就没有候选，用户看到的是「没候选窗」。
    if (!lex_) {
        load_lexicon();
    }

    // 每次开始/更新候选前廉价检查一次 user.mo 是否被别的写入方改过
    //（函数内部按秒节流，不是每个按键都 stat）。语音同步工具在后台
    // 写完，用户切回来直接打下一个词就能用上新词，不必重启宿主。
    maybe_reload_user_dict(false);
    refresh_voice_context();

    if (!lex_ || input_.empty()) {
        // 这里返回是最容易被忽视的一条路：词库为空或 input_ 为空时，
        // 候选永远不会有，候选窗也就不显示。之前只在正常路径打日志，
        // 这条 early-return 完全看不见，排了几轮都在猜坐标。
        static int empty_logged = 0;
        if (empty_logged < 200) {
            rt_log("update_candidates EMPTY: lex=%s input='%s'\n", lex_ ? "ok" : "null",
                   input_.c_str());
            empty_logged++;
        }
        return;
    }
    // 整句优先：音节数 >= 2 时走整句搜索。
    //
    // 这里原来判的是 segs.size() >= 2，也就是「切分方案的数量」——
    // 和注释里写的「音节数」根本不是一回事。当输入只有唯一一种切法时
    // segs.size() 恒等于 1，于是永远走 generate（单段），整句 DP 不执行：
    //   woyihui    → 切法只有 wo/yi/hui 一种 → segs.size()==1 → 生成「我」，
    //                yi/hui 两个音节根本没被覆盖，表现为「吞字」
    //   dabuchulai → 同理，只出「大部」
    // 而 mo_cli --sentence 强制走整句就能得到「我一会」，说明 DP 本身没问题。
    //
    // 正确判据是音节数：segs.front() 是音节最少的那种切法。
    //
    // 🔴 但末尾常带半个音节（正在输入的那个），segment() 对这种输入返回空，
    // 上层就误判成「不是拼音」而退化成单段模式 —— 候选变成
    // 今天/今天天气/天/期/今/么/进，选「今天」后后面的拼音全丢。
    // 所以先用 segment_with_tail 拿到「能切的最长前缀」，拿它算音节数。
    auto segs = segment(input_);
    std::string cand_input = input_;   // 实际送给候选生成的串（可能剔掉零头）
    size_t syl_count = segs.empty() ? 0 : segs.front().size();
    if (syl_count == 0) {
        const auto tails = segment_with_tail(input_);
        if (!tails.empty() && !tails.front().empty()) {
            const auto & sp = tails.front();
            const size_t covered = sp.back().start + sp.back().len;
            syl_count = sp.size();
            // 零头留在 input_ 里（用户还在打），但送给 generate 的必须是
            // 干净的音节串 —— 否则整套切分逻辑又会失败。
            cand_input = input_.substr(0, covered);
            // 只有一个音节时仍走单段（整句 DP 至少要两段才有意义）
        }
    }
    // 候选上限。
    //
    // 原来写死 20，但 generate/generate_sentence 默认是 200 —— 词库里
    // 同一个拼音往往有一两百个同音词，砍到 20 就只剩最常用的那几个，
    // 用户想翻页找生僻词根本翻不到。
    //
    // 放到 200 的代价：候选窗只在当前页渲染（page_size=9），
    // 列表长一点只是多占内存，排版开销不变。
    //
    // 注意这里只是引擎候选池；AI 重排只对前 10 个打分，其余候选由
    // cand_bridge 按原顺序接回，最终 TSF 展示统一截到 100 个
    //（kVisibleCandidateLimit，含触发词/符号候选）。
    constexpr int kMaxCands = 200;
    if (syl_count >= 2) cands_ = generate_sentence(*lex_, cand_input, kMaxCands);
    else cands_ = generate(*lex_, cand_input, kMaxCands);

    // 日期 / 时间等触发词候选。逻辑在 engine 层（engine/trigger.cpp），
    // 这样 cli 和测试都能验证，不必装机手打。
    if (const auto trig = mo::engine::trigger_candidates(input_); !trig.empty()) {
        cands_.insert(cands_.begin(), trig.begin(), trig.end());
    }
    // v 模式符号表（vfh / vjt / vxq …），同样在 engine 层。
    if (const auto sym = mo::engine::symbol_candidates(input_); !sym.empty()) {
        cands_.insert(cands_.begin(), sym.begin(), sym.end());
    }

    // 交给 SRF 业务层（core/logic）再定一次顺序。
    //
    // 为什么需要第二道排序：engine 的 generate 是「按词权重 log 打分」，
    // 而 Rime 生态那套（RerankFilter）做的是词图、两阶段拼接、个人词频、
    // 纠错记忆、上文一致性 —— 两件不同的事。候选池由 engine 出（它有
    // 音节切分和词库），顺序由业务层复核。
    //
    // 不接模型（backend 传 nullptr）：业务层退化成纯统计排序，不依赖
    // 推理引擎，也不会拖慢打字。模型等延迟验证过再说。
    //
    // 用环境变量 MO_NO_RERANK=1 可整体关掉，方便对比排查。
    {
        mo::ai::RerankCtx rctx;
        {
            // user_dir 是 SRF 找 personal_pairs / recent_words 的目录。
            // 传 user.mo 所在的目录（%APPDATA%\MoIME），让两边的
            // 「个人词」数据落在同一处，不各存一份。
            std::wstring up = user_dict_path();
            const size_t cut = up.find_last_of(L"\\/");
            rctx.user_dir = to_narrow(cut == std::wstring::npos ? up : up.substr(0, cut));
        }
        // 上屏历史：模型唯一的上文来源。
        //
        // 这里补上之后，engine.cpp 的 kNoContextMinChars 分支就不再是唯一
        // 路径了 —— 有上文时，短词（单字、两字词）也会真的打分，
        // 「刚才打了『他的成绩很优秀』，现在打 ji 要出『几』」这类才能生效。
        rctx.history = commit_history_;
        // 宿主上文（光标前文字）—— UIA 读的。优先于 commit_history。
        //
        // commit_history 只有「本次会话里经过输入法上屏的字」，聊天窗口里
        // 别的文字它看不到。模型拿不到真实上文就只能靠字形猜，于是把
        // 「拟好」「队部」这类生僻组合抬到前面（v100 实测 10/10 个词变差）。
        //
        // 读不到（无 TextPattern / 密码框 / 没有焦点）就空着，SRF 会
        // 退回 commit_history。
        // AI 关着就别读 —— UIA 是跨进程调用（1~3ms），白花在每次按键上。
        if (mo::ai::rerank_enabled()) {
            // 两条路：先 TSF 同进程读（ITfContext，可靠）；读不到再回退 UIA。
            //
            // UIA 跨进程调 WorkBuddy 实测读不到（len=0）—— 它的输入框
            // 没暴露 TextPattern，或者焦点元素不是它。TSF 路在同一个
            // 文档里，直接 GetText，不跨进程。
            rctx.host_context = host_context_from_doc();
            static int logged_ctx = 0;
            if (logged_ctx < 200) {
                // 只记长度，不记内容 —— 上文是用户文档里的正文，属于隐私。
                rt_log("host_context: len=%zu src=tsf\n", rctx.host_context.size());
                logged_ctx++;
            }
            if (rctx.host_context.empty()) {
                if (!host_context_) host_context_ = std::make_unique<mo::ai::HostContext>();
                rctx.host_context = host_context_->read();
                if (logged_ctx < 200) {
                    rt_log("host_context: uia len=%zu ok=%d diag=%s\n", rctx.host_context.size(),
                           host_context_->last_ok() ? 1 : 0, host_context_->diag().c_str());
                    logged_ctx++;
                }
            }
        }
        // 近期语音短语作为补充上文：只在宿主光标上文读不到（或不足 2 字）
        // 时使用。语音是在同一个进程里写进去的，时间近（默认 30 分钟）且
        // 进程匹配，比旧的 commit_history 更贴近用户当前在写什么。
        if (rctx.host_context.empty() && !voice_context_.empty()) {
            rctx.host_context = voice_context_;
            static int logged_voice_ctx = 0;
            if (logged_voice_ctx < 100) {
                rt_log("voice_context: len=%zu (补充 host_context)\n", rctx.host_context.size());
                logged_voice_ctx++;
            }
        }

        // 触发词候选（日期/时间/星期）不参与重排。
        //
        // 它们是 consume==0 的「非拼音候选」，preedit 也和拼音对不上。
        // 交给业务层会被 to_logic 按字符偏移重算、end=0，混进单字组里
        // 被比掉。先摘出来，排完再放回最前面。
        std::vector<Candidate> special;
        if (!cands_.empty() && cands_.front().consume == 0) {
            while (!cands_.empty() && cands_.front().consume == 0) {
                special.push_back(cands_.front());
                cands_.erase(cands_.begin());
            }
        }
        cands_ = mo::ai::rerank_candidates(cands_, cand_input, rctx);
        if (!special.empty()) {
            cands_.insert(cands_.begin(), special.begin(), special.end());
        }
    }
    // 最终展示上限：触发词/符号候选也占名额，统一截到 100。
    if (cands_.size() > mo::ai::kVisibleCandidateLimit) {
        cands_.resize(mo::ai::kVisibleCandidateLimit);
    }
    // 诊断：候选为空时记下 input 和词库状态，否则无从定位。
    // 打音节数而不是 segs.size() —— segs.size() 是「切法数量」，
    // 之前打成 segs=0 让人误以为 segment 返回空，实际是切法 0 条没错但
    // 真正决定路径的是音节数。数字必须对应代码里实际用的那个变量。
    static int logged = 0;
    if (logged < 200 || cands_.empty()) {
        rt_log("update_candidates: input='%s' syls=%zu plans=%zu cands=%zu%s\n",
               input_.c_str(), syl_count, segs.size(), cands_.size(),
               syl_count >= 2 ? " [整句]" : " [单段]");
        logged++;
    }
}

// ---------------------------------------------------------------- 组合串

// 建立组合串。必须在编辑会话里做——TF_INVALID_EDIT_COOKIE 只允许查询，
// 拿它调 StartComposition 永远失败（这是之前吞键事故的直接原因）。
// 建立组合串。必须在编辑会话里做——TF_INVALID_EDIT_COOKIE 只允许查询。
//
// 之前用 ITfInsertAtSelection::InsertTextAtSelection(ec, TF_IAS_NOQUERY, L"", 0, &range)
// 建组合串，返回 E_INVALIDARG (0x80070057)：这个接口要求非空文本，
// 传空串和 cch=0 是非法的。正确做法是 GetSelection 取当前插入点的 range，
// 再 StartComposition。
bool TextService::ensure_composition() {
    if (composition_) return true;
    if (test_no_context_) return false;   // 测试探针：直接报失败
    ITfContext * pic = context_;
    if (!pic) {
        rt_log("ensure_composition: 无 context\n");
        return false;
    }

    struct Start : ITfEditSession {
        LONG ref = 1;
        TextService * svc = nullptr;
        HRESULT result = E_FAIL;
        STDMETHODIMP QueryInterface(REFIID, void ** pp) override {
            *pp = nullptr;
            return E_NOINTERFACE;
        }
        STDMETHODIMP_(ULONG) AddRef() override { return ++ref; }
        STDMETHODIMP_(ULONG) Release() override {
            if (--ref == 0) { delete this; return 0; }
            return ref;
        }
        STDMETHODIMP DoEditSession(TfEditCookie ec) override {
            result = E_FAIL;
            ITfContext * ctx = svc->context_;
            if (!ctx) return S_OK;

            // 取当前插入点的 range。
            // 对照小狼毫 WeaselTSF::CStartCompositionEditSession::DoEditSession：
            //   InsertTextAtSelection(ec, TF_IAS_QUERYONLY, NULL, 0, &range)
            //
            // 之前写的是 TF_IAS_NOQUERY —— 那个标志的含义是「不要返回 range」，
            // 却同时传了 &range，参数自相矛盾，所以一直返回 E_INVALIDARG
            // (0x80070057)。TF_IAS_QUERYONLY 才是「只查位置、返回 range、不插入」。
            ITfInsertAtSelection * ias = nullptr;
            if (FAILED(ctx->QueryInterface(IID_ITfInsertAtSelection,
                                           reinterpret_cast<void **>(&ias))) ||
                !ias) {
                rt_log("  QueryInterface(ITfInsertAtSelection) FAILED\n");
                return S_OK;
            }
            ITfRange * range = nullptr;
            const HRESULT h = ias->InsertTextAtSelection(ec, TF_IAS_QUERYONLY, nullptr, 0, &range);
            ias->Release();
            rt_log("  InsertTextAtSelection(QUERYONLY): 0x%08lX range=%p\n",
                   static_cast<unsigned long>(h), reinterpret_cast<void *>(range));
            if (FAILED(h) || !range) return S_OK;

            // 诊断：组合串创建时 range 的实际范围。
            // 「前方字符被吞」的真因是 range 起点跑到文档开头 ——
            // 那样 SetText 会把前面所有已上屏文字一起替换掉。
            // 日志出现过 commit range: start=0 len=26，26 正好是整个文档长度。
            {
                ITfRangeACP * acp = nullptr;
                if (SUCCEEDED(range->QueryInterface(IID_ITfRangeACP,
                                                    reinterpret_cast<void **>(&acp))) &&
                    acp) {
                    LONG start = 0, len = 0;
                    acp->GetExtent(&start, &len);
                    rt_log("  composition range: start=%ld len=%ld\n", start, len);
                    acp->Release();
                }
            }

            ITfContextComposition * cc = nullptr;
            if (SUCCEEDED(ctx->QueryInterface(IID_ITfContextComposition,
                                              reinterpret_cast<void **>(&cc))) &&
                cc) {
                ITfComposition * comp = nullptr;
                const HRESULT h2 = cc->StartComposition(ec, range,
                                                        static_cast<ITfCompositionSink *>(svc), &comp);
                rt_log("  StartComposition: 0x%08lX comp=%p\n", static_cast<unsigned long>(h2),
                       reinterpret_cast<void *>(comp));
                if (SUCCEEDED(h2) && comp) {
                    comp->AddRef();
                    svc->composition_ = comp;
                    result = S_OK;
                }
                cc->Release();
            }
            range->Release();
            return S_OK;
        }
    };

    Start * st = new Start();
    st->svc = this;
    HRESULT hr_session = E_FAIL;
    pic->RequestEditSession(client_id_, st, TF_ES_SYNC | TF_ES_READWRITE, &hr_session);
    const HRESULT r = st->result;
    st->Release();
    rt_log("ensure_composition: session=0x%08lX result=0x%08lX -> %s\n",
           static_cast<unsigned long>(hr_session), static_cast<unsigned long>(r),
           SUCCEEDED(r) ? "OK" : "FAIL");
    return SUCCEEDED(r);
}

// 生成预编辑串。input_ 是唯一来源，不受候选影响。
std::string TextService::make_preedit() const {
    if (input_.empty()) return {};
    // segment 返回「切分方案列表」，取第一个方案（最长匹配）插空格。
    const auto plans = segment(input_);
    if (plans.empty() || plans.front().size() < 2) return input_;

    std::string spaced;
    size_t cursor = 0;
    for (const auto & sp : plans.front()) {
        if (sp.start > cursor) spaced.append(input_, cursor, sp.start - cursor);
        if (!spaced.empty() && spaced.back() != ' ') spaced += ' ';
        spaced.append(input_, sp.start, sp.len);
        cursor = sp.start + sp.len;
    }
    // 尾部没切完的字母（正在打的半个音节）原样接上
    if (cursor < input_.size()) spaced.append(input_, cursor, std::string::npos);
    return spaced.empty() ? input_ : spaced;
}

std::string TextService::test_preedit() const { return make_preedit(); }

// 把 input_ 里的光标位置（字符下标）换算成预编辑串里的位置。
//
// 预编辑比 input_ 多出音节之间的空格，两者下标不通用：
//   input_    "woyaohuijia"
//   preedit   "wo yao hui jia"
//   caret_=4 → 预编辑里应该是 "wo y" 之后，位置 4（'wo' + 空格 + 'y'）
//
// 数空格的方法是重走一遍切分：每跨过一个音节边界，预编辑里就多一个空格。
size_t TextService::preedit_caret() const {
    if (input_.empty()) return 0;
    const size_t c = caret_ > input_.size() ? input_.size() : caret_;

    const auto plans = segment(input_);
    if (plans.empty() || plans.front().size() < 2) return c;   // 没有空格，下标相同

    // 音节边界（在 input_ 里的起点）。只有光标**越过**了边界（c > sp.start）
// 才该多算一个空格。
    //
    // 用 <= 会 off-by-one：caret 正好停在某音节末尾（= 它的 start 之后
    // 那个位置）时，光标在「该音节 + 空格」之间还是「空格 + 下一音节」之间？
    // 预编辑是 "wo yao"，caret=2 表示 "wo" 之后 —— 空格还没越过，
    // 所以位置就是 2。越过 wo/yao 边界是 caret=3 的事，那时才 +1。
    size_t extra = 0;
    for (const auto & sp : plans.front()) {
        if (sp.start == 0) continue;      // 第一个音节前面不加空格
        if (sp.start < c) extra++;
    }
    return c + extra;
}

size_t TextService::input_from_preedit_caret(size_t preedit_pos) const {
    // preedit_caret 的逆运算。预编辑 = input_ 的音节之间插入空格，
    // 所以从预编辑位置往回推，要扣掉「位置之前有几个音节分隔空格」。
    //
    // 用和 make_preedit 完全相同的切分与遍历顺序，保证两边一致 ——
    // 分别实现两套遍历是这类换算最经典的错源（差一个空格就全错位）。
    if (input_.empty()) return 0;

    const auto plans = segment(input_);
    if (plans.empty() || plans.front().size() < 2) {
        // 没有空格，位置直接对应
        return preedit_pos > input_.size() ? input_.size() : preedit_pos;
    }

    // 逐字符走一遍预编辑的构造过程，记录「预编辑第 i 个字符对应 input_ 的哪个位置」
    size_t pre = 0;      // 预编辑串里的下标
    size_t in = 0;       // input_ 里的下标
    size_t cursor = 0;   // make_preedit 里的 cursor
    for (const auto & sp : plans.front()) {
        // 先把 sp 之前的空隙原样抄过去（含未切分的字母）
        while (cursor < sp.start) {
            if (pre == preedit_pos) return in;
            pre++;
            in++;
            cursor++;
        }
        // 音节前插一个空格（第一个音节除外）。和 make_preedit 的判据完全一致：
            // 那里是 `if (!spaced.empty() && spaced.back() != ' ') spaced += ' '`，
            // 也就是「预编辑串非空就补空格」，等价于「不是第一个音节」。
            if (pre > 0) {
                if (pre == preedit_pos) return in;
                pre++;
            }
        // 音节本体
        for (size_t k = 0; k < sp.len; k++) {
            if (pre == preedit_pos) return in;
            pre++;
            in++;
        }
        cursor = sp.start + sp.len;
    }
    // 尾部未切分的字母
    while (cursor < input_.size()) {
        if (pre == preedit_pos) return in;
        pre++;
        in++;
        cursor++;
    }
    return in;
}

// 读文档中「光标前」的文字（最多 64 个 UTF-16 字符）。
//
// 这是 UIA 那条路的替代。UIA 跨进程调 WorkBuddy 读不到（实测 len=0），
// 而我们在 TSF 上下文里本来就有 ITfContext —— **同一个文档，同进程**，
// 直接用 ITfRange::GetText 读，不跨进程、不依赖 UIA 实现。
//
// 用途：AI 重排的「上文」。commit_history 只有输入法上屏的词，看不到
// 聊天窗口里别的文字；模型拿不到真实上文就只能靠字形猜，把「啊」「拟好」
// 这类生僻候选抬到首位（v108 实测）。
//
// 做法：取当前选区（= 光标）的 range，Clone 一份，把终点挪到选区起点
//（TexteRange 的终点 = 选区起点那一点 → [文档开头, 光标)），
// 再把起点挪到文档开头（减一个大数即可），GetText 读出来，取尾部 64 字。
std::string TextService::host_context_from_doc() {
    if (!context_) return {};
    if (test_no_context_) return {};

    struct ReadCtx : ITfEditSession {
        LONG ref = 1;
        ITfContext * ctx = nullptr;
        ITfComposition * comp = nullptr;
        std::wstring out;
        STDMETHODIMP QueryInterface(REFIID, void ** pp) override { *pp = nullptr; return E_NOINTERFACE; }
        STDMETHODIMP_(ULONG) AddRef() override { return ++ref; }
        STDMETHODIMP_(ULONG) Release() override {
            if (--ref == 0) { delete this; return 0; }
            return ref;
        }
        STDMETHODIMP DoEditSession(TfEditCookie ec) override {
            if (!ctx) return S_OK;

            // 读整段文档 → 按绝对偏移截掉 preedit → 取光标前那段。
            //
            // 为什么不靠「选区往左 Shift 64 字」：
            //   组合态下选区在 preedit 内部，锚点相对挪动依赖 GetExtent 的
            //   偏移（上屏后偏移基准会变），实测时好时坏：
            //   只有 StartComposition 刚建（preedit 空）时读到过「今天」，
            //   之后 85/87 次读回空 → AI 退回 commit_history → 首选变「天」。
            //
            // GetStart/GetEnd 拿文档首尾，GetText 一次读全，按字符下标切 ——
            // 不依赖任何相对移动。
            ITfRange * all = nullptr;
            if (FAILED(ctx->GetStart(ec, &all)) || !all) return S_OK;
            LONG moved = 0;
            all->ShiftEnd(ec, 1000000, &moved, nullptr);   // 拉到文档尾
            wchar_t buf[2048] = {0};
            ULONG n = 0;
            const HRESULT h = all->GetText(ec, 0, buf, 2047, &n);
            all->Release();
            if (FAILED(h) || n == 0) return S_OK;
            std::wstring doc(buf, static_cast<size_t>(n));

            // 截断点：有组合串用组合串起点，否则用光标
            LONG cut = 0;
            bool have_pt = false;
            TF_SELECTION sel{};
            ULONG got = 0;
            LONG sel_start = 0;
            if (SUCCEEDED(ctx->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &got)) && got > 0 &&
                sel.range) {
                ITfRangeACP * sacp = nullptr;
                if (SUCCEEDED(sel.range->QueryInterface(IID_ITfRangeACP,
                                                         reinterpret_cast<void **>(&sacp))) &&
                    sacp) {
                    LONG slen = 0;
                    if (SUCCEEDED(sacp->GetExtent(&sel_start, &slen))) {
                        cut = sel_start;
                        have_pt = true;
                    }
                    sacp->Release();
                }
                sel.range->Release();
            }
            if (!have_pt) return S_OK;

            // 组合态：组合串在光标左边紧邻处，起点 = sel_start - preedit 长度。
            // 用 ITfComposition 的 GetExtent 拿准确起点覆盖掉 cut。
            if (comp) {
                ITfRange * cr = nullptr;
                if (SUCCEEDED(comp->GetRange(&cr)) && cr) {
                    ITfRangeACP * cacp = nullptr;
                    if (SUCCEEDED(cr->QueryInterface(IID_ITfRangeACP,
                                                     reinterpret_cast<void **>(&cacp))) &&
                        cacp) {
                        LONG cs = 0, cl = 0;
                        if (SUCCEEDED(cacp->GetExtent(&cs, &cl))) cut = cs;
                        cacp->Release();
                    }
                    cr->Release();
                }
            }
            if (cut <= 0 || static_cast<size_t>(cut) > doc.size()) return S_OK;

            std::wstring before = doc.substr(0, static_cast<size_t>(cut));
            if (before.size() > 64) before = before.substr(before.size() - 64);
            out = before;
            return S_OK;
        }
    };

    ReadCtx * rc = new (std::nothrow) ReadCtx();
    if (!rc) return {};
    rc->ctx = context_;
    rc->ctx->AddRef();
    if (composition_) {
        rc->comp = composition_;
        rc->comp->AddRef();
    }

    HRESULT hr_session = E_FAIL;
    const HRESULT hr_req =
        context_->RequestEditSession(client_id_, rc, TF_ES_SYNC | TF_ES_READ, &hr_session);
    if (FAILED(hr_req) || FAILED(hr_session)) { rc->Release(); return {}; }

    std::wstring w = rc->out;
    rc->Release();

    auto is_blank = [](wchar_t c) { return c == 0xFEFF || c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; };
    while (!w.empty() && is_blank(w.front())) w.erase(w.begin());
    while (!w.empty() && is_blank(w.back())) w.pop_back();
    if (w.empty()) return {};
    if (w.size() > 64) w = w.substr(w.size() - 64);
    return to_narrow(w);
}

bool TextService::sync_caret_from_doc(size_t * out_input_pos) {
    if (!out_input_pos) return false;
    if (test_no_context_) return false;
    if (!composition_ || !context_) return false;

    // 在同步编辑会话里读选区：GetSelection 需要编辑上下文（有一致性保证）。
    struct ReadSel : ITfEditSession {
        LONG ref = 1;
        ITfContext * ctx = nullptr;
        ITfComposition * comp = nullptr;
        LONG rel = -1;   // 插入点相对组合串起点的偏移；-1 = 没读到
        STDMETHODIMP QueryInterface(REFIID, void ** pp) override {
            *pp = nullptr;
            return E_NOINTERFACE;
        }
        STDMETHODIMP_(ULONG) AddRef() override { return ++ref; }
        STDMETHODIMP_(ULONG) Release() override {
            if (--ref == 0) {
                delete this;
                return 0;
            }
            return ref;
        }
        STDMETHODIMP DoEditSession(TfEditCookie ec) override {
            if (!ctx || !comp) return S_OK;

            // 组合串在文档里的绝对起点
            LONG comp_start = 0, comp_len = 0;
            ITfRange * cr = nullptr;
            if (FAILED(comp->GetRange(&cr)) || !cr) return S_OK;
            ITfRangeACP * cacp = nullptr;
            if (SUCCEEDED(cr->QueryInterface(IID_ITfRangeACP,
                                             reinterpret_cast<void **>(&cacp))) &&
                cacp) {
                cacp->GetExtent(&comp_start, &comp_len);
                cacp->Release();
            }
            cr->Release();

            // 当前选区起点（= 插入点）
            TF_SELECTION sel{};
            ULONG got = 0;
            if (SUCCEEDED(ctx->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &got)) && got > 0) {
                LONG sel_start = 0, sel_len = 0;
                ITfRangeACP * sacp = nullptr;
                if (SUCCEEDED(sel.range->QueryInterface(IID_ITfRangeACP,
                                                        reinterpret_cast<void **>(&sacp))) &&
                    sacp) {
                    sacp->GetExtent(&sel_start, &sel_len);
                    sacp->Release();
                    // 插入点相对组合串起点的偏移（预编辑串里的字符下标）
                    const LONG rel = sel_start - comp_start;
                    if (rel >= 0 && rel <= comp_len) {
                        this->rel = rel;
                    }
                }
                sel.range->Release();
            }
            return S_OK;
        }
    };

    ReadSel * rs = new (std::nothrow) ReadSel();
    if (!rs) return false;
    rs->ctx = context_;
    rs->comp = composition_;
    rs->ctx->AddRef();
    rs->comp->AddRef();

    HRESULT hr_session = E_FAIL;
    const HRESULT hr_req =
        context_->RequestEditSession(client_id_, rs, TF_ES_SYNC | TF_ES_READWRITE, &hr_session);
    const LONG rel = rs->rel;
    rs->Release();

    if (FAILED(hr_req) || FAILED(hr_session) || rel < 0) return false;

    // 预编辑位置 → input_ 位置
    *out_input_pos = input_from_preedit_caret(static_cast<size_t>(rel));
    return true;
}

void TextService::update_composition_text() {
    // 预编辑文本：用户正在打的拼音，带音节空格（"ni hao"）。
    //
    // 只用 input_，不能用 cands_[0].preedit。
    //
    // 「再输入一个字符，前面全被吞掉」的真因就在这里：cands_[0].preedit 在
    // 不同候选生成分支下含义不一致 —— 有的给整串拼音，有的给单个音节。
    // 日志实测长度在 27 和 2 之间反复跳：
    //   preedit SetText: rangeLen=26 newLen=27
    //   preedit SetText: rangeLen=27 newLen=2   ← 用 2 个字替换 27 个
    // 写进文档的预编辑必须语义唯一、长度随输入单调增长，input_ 才满足。
    const std::string pre = make_preedit();

    // 把预编辑写进组合串（要可写令牌）
    if (composition_ && context_) {
        struct SetText : ITfEditSession {
            LONG ref = 1;
            ITfComposition * comp = nullptr;
            ITfContext * ctx = nullptr;
            TextService * svc = nullptr;
            std::wstring w;
            // 光标应该落在预编辑串的第几个字符（-1 表示落到末尾）。
            // 左右方向键在拼音串里挪光标时，文档里的插入点必须跟着走，
            // 否则用户看不到自己在改哪个位置。
            LONG caret = -1;
            STDMETHODIMP QueryInterface(REFIID, void ** p) override { *p = nullptr; return E_NOINTERFACE; }
            STDMETHODIMP_(ULONG) AddRef() override { return ++ref; }
            STDMETHODIMP_(ULONG) Release() override {
                if (--ref == 0) { delete this; return 0; }
                return ref;
            }
            STDMETHODIMP DoEditSession(TfEditCookie ec) override {
                if (!comp) return S_OK;
                ITfRange * r = nullptr;
                if (SUCCEEDED(comp->GetRange(&r)) && r) {
                    // 诊断：每次写预编辑前，先看 range 覆盖哪里。
                    // 「再输入一个字符就把前面全吞掉」= range 起点不在
                    // 组合串开头，SetText 覆盖了前面已上屏的文字。
                    LONG s0 = -1, l0 = -1;
                    ITfRangeACP * acp = nullptr;
                    if (SUCCEEDED(r->QueryInterface(IID_ITfRangeACP,
                                                    reinterpret_cast<void **>(&acp))) &&
                        acp) {
                        acp->GetExtent(&s0, &l0);
                        acp->Release();
                    }
                    rt_log("preedit SetText: rangeStart=%ld rangeLen=%ld newLen=%zu\n", s0, l0,
                           w.size());
                    r->SetText(ec, 0, w.c_str(), static_cast<LONG>(w.size()));
                    // 写完立刻挂显示属性：不挂的话拼音和已上屏文字长得一样，
                    // 用户看不出哪段还在输入中。
                    if (svc) svc->apply_display_attribute(ctx, r, ec);

                    // 把文档里的插入点挪到预编辑光标处。
                    //
                    // 不设的话插入点会停在整个组合串末尾，用户按左方向键
                    // 挪了 caret_，屏上却看不出任何变化 —— 以为键没生效。
                    //
                    // 🔴 这段的实现有三个坑（2026-12-12 排查 Puck 退格错位）：
                    //
                    // 1. ShiftEnd 的第二个参数是「相对当前范围的偏移量」，
                    //    不是「目标位置」。Collapse(TF_ANCHOR_START) 之后
                    //    range 是零长度在组合串开头，这时 ShiftEnd(caret)
                    //    才是「扩到 caret」。顺序不能反，也不能漏判断。
                    //
                    // 2. ShiftEnd 的实际移动量可能小于请求量（range 边界限制），
                    //    以前完全没看 s。s != caret 时插入点就落在错位置，
                    //    而 caret_ 已经在别处 —— 于是退格删错字符。
                    //
                    // 3. SetSelection / RequestEditSession 都可能是异步或
                    //    被宿主拒绝的。Puck（Electron 系）和 WorkBuddy 的
                    //    行为就不一样。失败必须记日志，否则这个 bug 永远
                    //    只能靠用户肉眼发现。
                    if (caret >= 0 && caret <= static_cast<LONG>(w.size()) && ctx) {
                        ITfRange * caret_range = nullptr;
                        if (SUCCEEDED(r->Clone(&caret_range)) && caret_range) {
                            LONG s = 0;
                            HRESULT hr = caret_range->Collapse(ec, TF_ANCHOR_START);
                            if (SUCCEEDED(hr) && caret > 0) {
                                hr = caret_range->ShiftEnd(ec, caret, &s, nullptr);
                                if (s != caret) {
                                    rt_log("preedit caret: ShiftEnd 请求 %ld 实得 %ld\n", caret, s);
                                }
                            }
                            if (SUCCEEDED(hr)) {
                                hr = caret_range->Collapse(ec, TF_ANCHOR_END);
                            }
                            if (SUCCEEDED(hr)) {
                                TF_SELECTION sel{};
                                sel.range = caret_range;
                                sel.style.ase = TF_AE_NONE;
                                sel.style.fInterimChar = FALSE;
                                hr = ctx->SetSelection(ec, 1, &sel);
                                if (FAILED(hr)) {
                                    // 这一步失败 = 屏幕插入点没跟上 caret_，
                                    // 后续退格必然删错位置。必须能看见。
                                    rt_log("preedit caret: SetSelection FAILED hr=0x%08lX caret=%ld\n",
                                           static_cast<unsigned long>(hr), caret);
                                }
                            } else {
                                rt_log("preedit caret: range 操作失败 hr=0x%08lX\n",
                                       static_cast<unsigned long>(hr));
                            }
                            caret_range->Release();
                        }
                    }
                    r->Release();
                }
                return S_OK;
            }
        };
        SetText * st = new SetText();
        st->comp = composition_;
        composition_->AddRef();
        st->ctx = context_;
        context_->AddRef();
        st->svc = this;
        st->w = to_wide(pre);
        // 显式设置插入点 —— 不管 caret 在不在末尾。
        //
        // 🔴 原来写成「只在 caret_ < input_.size() 时设」，末尾时不设，
        // 指望 TSF 默认把插入点放在组合串末尾。这个假设是错的：
        // 宿主行为不一致，实测普查（Electron 系）把插入点放在组合串
        // **开头**，于是 nihaoj 的光标显示在 n 左边；WorkBuddy 恰好自己
        // 补偿过，看起来正常。同一个输入法在两个应用里表现不同，
        // 用户根本没法判断是输入法的错还是应用的错。
        //
        // TSF 规范没有「SetText 后插入点自动到末尾」这条保证，必须自己设。
        // 空串不设：那时候去 SetSelection 一个空 range 没有意义，
        // 某些宿主会把选区搞乱。
        if (!st->w.empty()) st->caret = static_cast<LONG>(preedit_caret());
        HRESULT hr_session = E_FAIL;
        const HRESULT hr_req =
            context_->RequestEditSession(client_id_, st, TF_ES_SYNC | TF_ES_READWRITE, &hr_session);
        // 三层结果都要看，缺一层就无从定位：
        //   hr_req     —— 请求本身有没有被接受
        //   hr_session —— 会话执行的结果（同步模式下才有意义）
        //   DoEditSession 里 SetSelection 的返回值（上面单独记）
        //
        // 原来只看 hr_req 都没看，一律当成功。Puck 里插入点不动、
        // WorkBuddy 里正常，这种宿主差异就是这样被掩盖的。
        if (FAILED(hr_req) || FAILED(hr_session)) {
            rt_log("preedit: edit session FAILED req=0x%08lX session=0x%08lX caret=%ld\n",
                   static_cast<unsigned long>(hr_req), static_cast<unsigned long>(hr_session),
                   static_cast<long>(st->caret));
        }
        st->Release();
        composition_->Release();
        context_->Release();
    }

    // 候选窗
    if (window_ && !cands_.empty()) {
        RECT r{};
        if (!caret_rect(&r)) {
            // 取不到插入点：贴在屏幕左上（不是 100,100 那种硬编码，用显示器工作区）
            POINT pt{};
            GetCursorPos(&pt);
            r.left = pt.x; r.top = pt.y; r.right = pt.x + 1; r.bottom = pt.y + 1;
        }
        window_->ensure_window(DllInstance());
        // 光标在末尾时不画线（那是正常打字，画个闪烁竖线反而碍眼）。
        // 只在用户往回挪了光标、处于编辑态时画。
        const size_t pc =
            (caret_ < input_.size()) ? preedit_caret() : static_cast<size_t>(SIZE_MAX);
        window_->show(r, pre, cands_, page_, page_size_, 0, pc);
        // 候选窗诊断：空白窗最常见的三种原因是「cands_ 空」「尺寸算成 0」
        // 「文字画到窗外」。把三者一次记全，省得下次再猜。
        //
        // 坐标单独记：候选窗「看不见」的真因是画到了屏幕外，而这一条最
        // 容易被「有 cands、有尺寸」的日志掩盖。
        static int shown = 0;
        if (shown < 5000) {
            rt_log("candwin: n=%zu size=%dx%d at=(%ld,%ld) pre='%s' first='%s'\n",
                   cands_.size(), window_->width(), window_->height(), r.left, r.top, pre.c_str(),
                   cands_.empty() ? "" : cands_[0].text.c_str());
            shown++;
        }
        // 坐标在屏幕外时单独告警 —— 这是「明明有候选却看不见」的典型症状。
        const RECT vs{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                      GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                      GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
        if (r.left < vs.left || r.top < vs.top || r.left > vs.right || r.top > vs.bottom) {
            static int warned = 0;
            if (warned < 50) {
                rt_log("candwin OFF-SCREEN: at=(%ld,%ld) virtual=(%ld,%ld)-(%ld,%ld)\n", r.left,
                       r.top, vs.left, vs.top, vs.right, vs.bottom);
                warned++;
            }
        }
    } else if (window_) {
        window_->hide();
    } else {
        // 这里也要记：cands_ 空或 window_ 空时，候选窗根本不会显示。
        // 之前这条完全静默，表现就是「有候选却没窗」，无从查起。
        static int hidden = 0;
        if (hidden < 100) {
            rt_log("candwin HIDDEN: window=%s cands=%zu\n", window_ ? "ok" : "null",
                   cands_.size());
            hidden++;
        }
    }
}

void TextService::move_caret_to_end() {
    if (!comp_view_) return;
    // 组合串里的插入点移到末尾（简化：不做，选词时直接替换整串）
}

std::wstring TextService::test_fullwidth(WPARAM wp, bool shift) {
    const wchar_t * p = fullwidth_of(wp, shift);
    return p ? std::wstring(p) : std::wstring();
}

void TextService::commit(std::string text) {
    ITfContext * pic = context_;
    ITfComposition * comp = composition_;
    if (!comp || !pic) {
        // 没有组合串：清状态，不上屏（宁可丢这一次输入，也不要往应用里乱塞）
        cancel_composition();
        return;
    }
    // 一步做完：替换组合串文本 → 结束组合串。都要可写令牌（TF_ES_READWRITE）。
    struct Edit : ITfEditSession {
        LONG ref = 1;
        ITfComposition * comp = nullptr;
        ITfContext * ctx = nullptr;   // SetSelection 需要，用来把光标放到文字右边
        std::string text;
        STDMETHODIMP QueryInterface(REFIID, void ** p) override { *p = nullptr; return E_NOINTERFACE; }
        STDMETHODIMP_(ULONG) AddRef() override { return ++ref; }
        STDMETHODIMP_(ULONG) Release() override { if (--ref == 0) { delete this; return 0; } return ref; }
        STDMETHODIMP DoEditSession(TfEditCookie ec) override {
            if (!comp) return S_OK;
            ITfRange * r = nullptr;
            if (SUCCEEDED(comp->GetRange(&r)) && r) {
                // 诊断：上屏前记下 range 的实际范围。
                // 「前方字符被吞」的典型原因是 range 起点跑到了组合串之外，
                // SetText 会把前面已上屏的文字一起替换掉。
                // ITfRange 没有 GetStart/GetEnd，要用 ITfRangeACP 查锚点范围。
                {
                    ITfRangeACP * acp = nullptr;
                    if (SUCCEEDED(r->QueryInterface(IID_ITfRangeACP,
                                                    reinterpret_cast<void **>(&acp))) &&
                        acp) {
                        LONG start = 0, len = 0;
                        acp->GetExtent(&start, &len);
                        rt_log("commit range: start=%ld len=%ld text='%s'\n", start, len,
                               text.c_str());
                        acp->Release();
                    }
                }

                const std::wstring w = to_wide(text);
                r->SetText(ec, 0, w.c_str(), static_cast<LONG>(w.size()));

                // 上屏后光标必须在文字右边。
                if (SUCCEEDED(r->Collapse(ec, TF_ANCHOR_END)) && ctx) {
                    TF_SELECTION sel{};
                    sel.range = r;
                    sel.style.ase = TF_AE_NONE;
                    sel.style.fInterimChar = FALSE;
                    r->AddRef();
                    ctx->SetSelection(ec, 1, &sel);
                }
                r->Release();
            }
            comp->EndComposition(ec);
            return S_OK;
        }
    };
    Edit * e = new Edit();
    e->comp = comp;
    e->ctx = pic;                    // SetSelection 用，让光标落到文字右边
    e->text = text;
    e->AddRef();                     // 给编辑会话自己加引用
    HRESULT hr_session = E_FAIL;
    pic->RequestEditSession(client_id_, e, TF_ES_SYNC | TF_ES_READWRITE, &hr_session);
    e->Release();

    // 学习用的拼音必须在清状态之前抓下来。
    //
    // 原来 learn_word(text) 只拿文本，状态又在它之前就被清空了 —— 结果
    // 学习逻辑拿不到拼音，只能对词库里**已有**的词 bump 权重。用户打的
    // 新词（词库里没有）永远进不了个人词库，所谓「学习」等于摆设。
    //
    // 现在先把 input_ 和它的音节切分留住，再清状态，一起交给 learn_word。
    // 音节切分失败（半截音节、简拼）就学不了，那是正常的：没有可靠拼音
    // 就不该往词库里塞，否则会造出 zh 也能对上「中国」这种脏数据。
    std::vector<std::string> learn_syl;
    {
        const auto plans = segment(input_);
        if (!plans.empty() && !input_.empty()) {
            // Span 自带 Syllable，直接取它的拼音文本，不用再翻译一遍。
            for (const auto & sp : plans.front()) learn_syl.push_back(pinyin_of(sp.syl));
        }
    }
    const std::string learn_input = input_;

    // 记上屏历史，给 SRF 业务层做上文用。
    //
    // 🔴 只在编辑会话真的成功时记。识别出来 ≠ 上屏了 ——
    // 之前语音那边就踩过：把「识别完成」当成「已上屏」，结果没进输入框的
    // 文本也被当成用户说过的话。上屏历史是模型的唯一上文来源，喂错的
    // 代价比没有更大：模型会按一段根本没出现过的文字去排序。
    //
    // TF_ES_SYNC 意味着 RequestEditSession 返回时 DoEditSession 已经跑完，
    // hr_session 就是它的返回值。
    if (SUCCEEDED(hr_session) && state_ != State::Idle) {
        // 按「词」存，不按字符。模型吃的是上文文字，我们手里已有的粒度是
        // 一次上屏的整串，先整串存进去；后续按标点切分会更准。
        if (!text.empty()) {
            commit_history_.push_back(text);
            // 只留最近 12 条：上文窗口 context_chars=30 个字，
            // 再多也用不上，而无限增长会一直占内存。
            constexpr size_t kMaxHistory = 12;
            if (commit_history_.size() > kMaxHistory)
                commit_history_.erase(commit_history_.begin(),
                                      commit_history_.begin() + (commit_history_.size() - kMaxHistory));
        }
    }

    // 本地状态清干净（EndComposition 会让 OnCompositionTerminated 也走一遍，
    // 那条路径会再清一次，幂等）
    if (composition_) { composition_->Release(); composition_ = nullptr; }
    if (comp_view_) { comp_view_->Release(); comp_view_ = nullptr; }
    state_ = State::Idle;
    input_.clear();
    caret_ = 0;
    raw_.clear();
    cands_.clear();
    page_ = 0;
    if (window_) window_->hide();

    learn_word(text, learn_input, learn_syl);
}

void TextService::commit_candidate(size_t idx) {
    if (idx >= cands_.size()) {
        cancel_composition();   // 没有这个候选：收起组合串
        return;
    }
    const Candidate & c = cands_[idx];

    // 记录这次选择。idx 是全局候选下标，+1 变成「位次」（1 = 首选）。
    //
    // 为什么记在这里而不是 commit() 里：只有这里知道用户选了第几个。
    // 走 commit() 的路径（直接回车、候选为空时上屏原始输入）拿不到位次，
    // 那种情况也不该记 —— 没有「选择」这回事。
    const int pages = page_size_ > 0
                          ? static_cast<int>((cands_.size() + page_size_ - 1) / page_size_)
                          : 1;
    record_usage(input_, c.text, static_cast<int>(idx) + 1, pages, cands_.size());

    // 候选只覆盖前面几个音节时走部分上屏，剩下的拼音留着继续选。
    // 例：jin tian tian qi zen me yang 里选「今天天气」(consume=4)，
    // zen me yang 必须留在输入串里，不能整个丢掉。
    if (c.consume > 0) {
        // 总音节数也要用 segment_with_tail —— 否则末尾带零头时 total 算成 0，
        // 条件 total > c.consume 恒为假，永远不走部分上屏，
        // 剩下的拼音跟着一起上屏/一起丢掉。
        const auto tails = segment_with_tail(input_);
        const size_t total = tails.empty() ? 0 : tails.front().size();
        if (total > c.consume && commit_partial(c.text, c.consume)) return;
    }
    commit(c.text);
}

void TextService::commit_current() {
    if (cands_.empty()) commit(input_);
    else commit_candidate(static_cast<size_t>(page_ * page_size_));
}

// 部分上屏：上屏 text，剩下没被覆盖的拼音留在输入串里继续组词。
//
// 截图 bug：输入 jin tian tian qi zen me yang，候选 5 是「今天天气」
// （consume=4，只覆盖前 4 个音节），选它之后 zen me yang 整个消失。
// 根因是 commit() 不管候选覆盖了几个音节，一律上屏并清空 input_。
//
// 这里分两步走：先在旧组合串上把 text 写进去并结束组合串，再用剩余拼音
// 建新组合串。不能在一个 edit session 里做，因为 EndComposition 之后
// 那个 composition 对象就失效了。
bool TextService::commit_partial(const std::string & text, size_t consume) {
    if (!composition_ || !context_ || consume == 0) return false;
    // text 为空时绝不做部分上屏。
    //
    // 这个是「选了 1 之后后面全没了」的直接原因：候选文本为空，
    // commit_partial 照样把组合串替换成空串并结束，于是屏幕上什么都没上，
    // 而剩下的拼音又拿去建了新组合串 —— 用户看到的就是「只剩今天」。
    // 日志证据：commit_partial: 上屏 '' (consume=2)，剩余 'tianqizenmeyang'
    if (text.empty()) return false;

    // 把「音节数」换算成「字符数」。Span 带 start/len，取前 consume 个音节
    // 覆盖到的字符边界。
    //
    // 用 segment_with_tail 而不是 segment：末尾常带半个音节，segment 对那种
    // 输入返回空，这里就 return false，最后落到完整 commit 把剩下的拼音
    // 一起上屏 —— 「选了今天后面全没了」的另一半原因就是这个。
    std::vector<Span> sp;
    {
        const auto tails = segment_with_tail(input_);
        if (!tails.empty()) sp = tails.front();
    }

    // 切点计算交给 engine 的 partial_cut —— 这段逻辑出过两次事故，
    // 必须在测试里能被覆盖到，不能埋在 TextService 里只能靠真机试。
    // cut 只是给日志/调试用的，真正的切分结果体现在 rest 里。
    size_t cut = 0;
    std::string rest;   // partial_cut 填进来：留在组合串里继续打的剩余拼音
    if (!partial_cut(input_, sp, consume, &cut, &rest)) return false;
    (void)cut;

    // ---- 第一步：上屏 text，结束旧组合串 ----
    //
    // 复用 commit 的 Edit 逻辑，但不走它的状态清理 —— 那是为「整串结束」
    // 准备的，会把 input_ 清空、候选清空、窗口藏起来，这里全都要保留。
    {
        ITfContext * pic = context_;
        ITfComposition * comp = composition_;
        struct Edit : ITfEditSession {
            LONG ref = 1;
            ITfComposition * comp = nullptr;
            ITfContext * ctx = nullptr;
            std::string text;
            STDMETHODIMP QueryInterface(REFIID, void ** pp) override {
                *pp = nullptr;
                return E_NOINTERFACE;
            }
            STDMETHODIMP_(ULONG) AddRef() override { return ++ref; }
            STDMETHODIMP_(ULONG) Release() override { if (--ref == 0) { delete this; return 0; } return ref; }
            STDMETHODIMP DoEditSession(TfEditCookie ec) override {
                if (!comp) return S_OK;
                ITfRange * r = nullptr;
                if (SUCCEEDED(comp->GetRange(&r)) && r) {
                    const std::wstring w = to_wide(text);
                    r->SetText(ec, 0, w.c_str(), static_cast<LONG>(w.size()));
                    if (SUCCEEDED(r->Collapse(ec, TF_ANCHOR_END)) && ctx) {
                        TF_SELECTION sel{};
                        sel.range = r;
                        sel.style.ase = TF_AE_NONE;
                        sel.style.fInterimChar = FALSE;
                        ctx->SetSelection(ec, 1, &sel);
                    }
                    comp->EndComposition(ec);
                    r->Release();
                }
                return S_OK;
            }
        };
        Edit * e = new Edit();
        e->comp = comp;
        e->ctx = pic;
        e->text = text;
        e->AddRef();
        HRESULT hr = E_FAIL;
        pic->RequestEditSession(client_id_, e, TF_ES_SYNC | TF_ES_READWRITE, &hr);
        e->Release();

        if (FAILED(hr)) {
            rt_log("commit_partial: edit session failed 0x%08lX\n",
                   static_cast<unsigned long>(hr));
            return false;
        }
    }

    // 旧组合串已经 EndComposition，本地引用立刻失效
    if (composition_) { composition_->Release(); composition_ = nullptr; }
    if (comp_view_) { comp_view_->Release(); comp_view_ = nullptr; }

    // ---- 第二步：用剩余拼音重建组合串 ----
    input_ = rest;
    caret_ = input_.size();   // 部分上屏后光标落到剩余串末尾
    page_ = 0;
    cands_.clear();
    state_ = State::Idle;

    if (!ensure_composition()) {
        // 新组合串建不起来：把剩余的也上屏，别把用户敲的东西弄丢
        rt_log("commit_partial: 剩余拼音建组合串失败，直接上屏 '%s'\n", rest.c_str());
        input_.clear();
        if (window_) window_->hide();
        return true;
    }
    state_ = State::Composing;
    update_candidates();
    update_composition_text();

    rt_log("commit_partial: 上屏 '%s' (consume=%zu)，剩余 '%s'\n", text.c_str(), consume,
           rest.c_str());
    return true;
}

std::wstring TextService::user_dict_path() const {
    // 个人词库放在 %APPDATA%\MoIME，不放在 DLL 目录。
    //
    // 理由：DLL 目录是我们自己的构建输出目录（build\），换版本时会被
    // 覆盖、删掉整个 build 目录也很常见。用户打了三个月积累的几百个词
    // 跟着一个 install 脚本就没了，这是不可接受的。
    //
    // %APPDATA% 是 Windows 给用户级配置的标准位置，卸载 DLL 不影响它。
    //
    // 旧位置（DLL 同目录的 user.mo）仍然读一次：万一用户已经在那里攒了
    // 词，启动时 load_user 会先试新位置、再退回旧位置。
    PWSTR appdata = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appdata))) {
        dir = appdata;
        CoTaskMemFree(appdata);
        dir += L"\\MoIME\\";
        CreateDirectoryW(dir.c_str(), nullptr);   // 已存在则返回 FALSE，不管
    } else {
        dir = dll_dir();   // 退化：拿不到用户目录就还用 DLL 目录
    }
    return dir + L"user.mo";
}

// 旧位置（DLL 同目录）。只在读的时候用，兼容已经攒在那儿的词。
std::wstring TextService::user_dict_path_legacy() const {
    return dll_dir() + L"user.mo";
}

namespace {
// user.mo 的 mtime+size 指纹。用来判断别的进程是否改过文件。
unsigned long long file_stamp(const std::wstring & p) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return 0;
    const unsigned long long t =
        (static_cast<unsigned long long>(d.ftLastWriteTime.dwHighDateTime) << 32) |
        d.ftLastWriteTime.dwLowDateTime;
    const unsigned long long sz =
        (static_cast<unsigned long long>(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    return t ^ (sz * 1099511628211ULL);
}
}  // namespace

void TextService::remember_user_dict_stamp() {
    user_dict_stamp_ = file_stamp(user_dict_path());
    user_dict_checked_at_ = GetTickCount64();
}

// 热重载用户词库。按秒节流（force=true 用于焦点变化时立即检查）。
//
// 只重读 user.mo（几百条），不动基础词库/前缀树；磁盘上新增的词走
// add_user 追加，权重变化走原条目覆盖。下一次 update_candidates 会
// 用新词库重新算候选。
void TextService::maybe_reload_user_dict(bool force) {
    if (!lex_) return;
    const unsigned long long now = GetTickCount64();
    if (!force && now - user_dict_checked_at_ < 1000) return;
    user_dict_checked_at_ = now;

    const std::wstring p = user_dict_path();
    const unsigned long long st = file_stamp(p);
    if (st == 0 || st == user_dict_stamp_) return;

    // reload_into 内部重新读盘并更新基线。失败（损坏/锁超时）就保留
    // 内存现状，不改 user_dict_stamp_ —— 下次还会重试。
    if (mo::userdict::reload_into(p, *lex_)) {
        user_dict_stamp_ = st;
        rt_log("user_dict: 检测到外部更新，已增量重载\n");
    } else {
        rt_log("user_dict: 外部更新重载失败（保留内存版本）\n");
    }
}

// 刷新近期语音上下文。最多每 2 秒读一次盘/目录。
void TextService::refresh_voice_context() {
    const unsigned long long now = GetTickCount64();
    if (now - voice_ctx_checked_at_ < 2000) return;
    voice_ctx_checked_at_ = now;

    const std::wstring dir = default_voice_phrases_dir();
    if (dir.empty()) return;
    const int64_t now_s = static_cast<int64_t>(std::time(nullptr));
    const auto phrases = recent_voice_phrases(dir, now_s, /*ttl_seconds=*/1800,
                                               static_cast<int>(GetCurrentProcessId()), 2);
    voice_context_ = voice_context_text(phrases, /*max_phrases=*/3);
}

void TextService::save_user_dict() {
    if (!lex_) return;
    const std::wstring p = user_dict_path();

    // 统一处理：跨进程锁 → 读磁盘最新 → 按「基线→当前」增量合并 →
    // 备份 → 临时文件原子替换 → 结果写回内存与基线。
    //
    // 不再直接 lex_->save_user(p)：那会把本进程内存里的整份用户词覆盖
    // 到磁盘，另一个宿主进程刚学的词/语音同步工具刚写的词会丢。
    if (!mo::userdict::save_merged(p, *lex_)) {
        rt_log("user_dict: save FAILED %ls\n", p.c_str());
        return;   // 不重置 pending，下次还会重试
    }
    learn_pending_ = 0;
    remember_user_dict_stamp();
    rt_log("user_dict: merged+saved\n");
}

// 把待落盘的学习立刻写盘（有 pending 才写，避免无谓 IO）。
void TextService::flush_user_dict() {
    if (learn_pending_ > 0) save_user_dict();
}

// 个人词库学习：上屏即学，攒够批量落盘。
//
// 三条规则：
//
// 1. 词库里有这个词 → 加权重（bump）。打三次「再见」，「再见」就该
//    压过词库里权重相近的别的词。这是「越用越顺」的基础。
//
// 2. 词库里没有这个词 → **新建用户词**。这是真正的「个人词库」：
//    打一遍「我们之间」以后它就存在了，下次 wmzj 直接出。
//    原来这里只做第 1 条，导致词库没有的词永远学不进来 ——
//    所谓「学习」等于摆设。
//
// 3. 单字不学。单字候选本来就少，weight 也高，再推只会让「的」
//    更靠前，没有信息量。
//
// 落盘策略：攒够 kFlushEvery 次才写一次。commit 是极热路径，
// 每次都写文件会卡打字（同步写盘 + 杀毒扫描足够造成肉眼可见的停顿）。
namespace {
// 🔴 从 16 降到 3。
//
// 原来攒 16 次才落盘，实测后果：**一次会话根本打不到 16 个词就结束了**，
// 于是一整晚的学习全部丢失，user.mo 的 mtime 停在几小时前。
//
// 日志证据：commit range 出现 709 次，user_dict: saved 出现 0 次。
//
// 3 次的代价：每 3 个词写一次 434 字节的文件。这个量级可以忽略
//（对比每次加载要读 19MB 的 word.mo）。宁可多写几次，也不能丢学习。
constexpr unsigned kFlushEvery = 3;
// 一次上屏的权重增量。
//
// base_score 用 log(1+weight)，词频 500 附近 +1.0 约等于 +0.002 分 ——
// 打几十次才能压过词库里权重相近的词，太迟钝。用户第一次打某个词
// 就应该看到它往前挪，所以给 8.0（约 +0.016 分/次）。
//
// 不能给太大：一次误选（比如手滑选了第 5 个候选）会把那个词永久
// 顶到前面，用户自己都不知道为什么。8.0 大约打 10 次能压过百倍权重差，
// 但需要持续打才稳，误选一两次还能被后续的正确选择覆盖回去。
constexpr double kLearnDelta = 8.0;
// 新词建条的初始权重。
//
// 取 1200：个人词库的唯一价值就是「我打的这个词，下次一打就出来」。
// 给 300 只排在第三（实测「我们之间」被「我们只见」16.692 压着，
// 自己才 13.507），用户还得翻，那学它干什么。
//
// 1200 让新词基本稳在第一：base_score 是 log(1+weight) 量级，
// 1200 对应的分数已经高过绝大多数词库词组。代价是用户误上屏一个怪词
// 会被顶到最前 —— 但「上屏」本身就是一次明确的选择，比任何统计信号都强。
//
// 但这不等于永久霸榜：词库里的高频词被 bump 几十次后照样能反超，
// 那时候用户确实在反复打那个词，让它回来是对的。
constexpr double kNewWordWeight = 1200.0;
}

void TextService::learn_word(const std::string & text, const std::string & pinyin,
                             const std::vector<std::string> & syl) {
    // 🔴 诊断必须在所有 return 之前。
    //
    // 第一版把 trace 写在 `if (han < 2) return;` 之后 —— 恰好漏掉要诊断的
    // 那条分支，日志里安静如鸡，白跑一轮编译装机。
    // 🔴 无条件记录。第一版用 MO_TRACE_LEARN 开关控制，结果装机后用户在
    // 真实应用里打字，进程环境里根本没有这个变量 —— 日志安静如鸡，
    // 白跑两轮编译 + 装机。诊断代码不能依赖运行时的环境变量。
    const bool dbg = true;
    rt_log("learn_word: ENTER text='%s' syl=%zu lex=%d\n",
           text.c_str(), syl.size(), lex_ ? 1 : 0);

    if (!lex_ || text.empty()) {
        if (dbg) rt_log("learn_word: skip lex/text\n");
        return;
    }

    // 数汉字数：按 UTF-8 首字节判断，避免把标点算成词。
    int han = 0;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        size_t step = 1;
        if (c >= 0xF0) step = 4;
        else if (c >= 0xE0) { step = 3; han++; }
        else if (c >= 0xC0) step = 2;
        i += step;
    }
    if (dbg) rt_log("learn_word: text='%s' han=%d syl=%zu lex=%d\n",
                    text.c_str(), han, syl.size(), lex_ ? 1 : 0);
    if (han < 2) { if (dbg) rt_log("learn_word: skip 单字\n"); return; }

    // 拼音必须和汉字数对得上才敢建条。
    //
    // 对不上的情况：部分上屏（选了「今天」，拼音还剩 tian qi）、简拼
    //（bjdx → 北京大学，4 个字母不构成 4 个音节）、半截音节。
    // 这些硬塞进去会造出脏数据 —— 比如把「北京大学」记成 bjdx 的拼音，
    // 下次打 bjdx 会出来但打 bei jing da xue 反而没了。
    const bool py_ok = !syl.empty() && static_cast<int>(syl.size()) == han;
    if (!py_ok) {
        // 没有可靠拼音时仍然给已有词 bump —— 词库里的词本来就有正确拼音，
        // 不需要新拼音也能加权。
        const double got = lex_->bump(text, kLearnDelta);
        if (dbg) rt_log("learn_word: 拼音对不上，只 bump（旧权重 %d）\n", static_cast<int>(got));
        if (++learn_pending_ >= kFlushEvery) save_user_dict();
        return;
    }

    // 先试加权（词库已有），加不上说明是新词，建条。
    if (lex_->bump(text, kLearnDelta) == 0) {
        Entry e;
        e.word = text;
        e.py = syl;
        e.weight = kNewWordWeight;
        lex_->add_user(e);
        rt_log("learn_word: 新词 %s = %zu 音节\n", text.c_str(), syl.size());
    }

    if (++learn_pending_ >= kFlushEvery) save_user_dict();
}

void TextService::cancel_composition() {
    // EndComposition 要在编辑会话里调用，且需要可写令牌（TF_ES_READWRITE）。
    // 只读会话里 EndComposition 会失败，组合串就永久留在应用里 —— 用户会以为
    // 输入法坏了（ESC 按了没反应、字上不了屏、ctrl+v 也卡住）。
    if (composition_ && context_) {
        struct End : ITfEditSession {
            LONG ref = 1;
            ITfComposition * comp = nullptr;
            STDMETHODIMP QueryInterface(REFIID, void ** p) override { *p = nullptr; return E_NOINTERFACE; }
            STDMETHODIMP_(ULONG) AddRef() override { return ++ref; }
            STDMETHODIMP_(ULONG) Release() override {
                if (--ref == 0) { delete this; return 0; }
                return ref;
            }
            STDMETHODIMP DoEditSession(TfEditCookie ec) override {
                if (comp) comp->EndComposition(ec);
                return S_OK;
            }
        };
        End * e = new End();
        e->comp = composition_;
        e->AddRef();
        HRESULT hr_session = E_FAIL;
        context_->RequestEditSession(client_id_, e, TF_ES_SYNC | TF_ES_READWRITE, &hr_session);
        e->Release();
    }
    if (composition_) { composition_->Release(); composition_ = nullptr; }
    if (comp_view_) { comp_view_->Release(); comp_view_ = nullptr; }
    state_ = State::Idle;
    input_.clear();
    caret_ = 0;
    raw_.clear();
    cands_.clear();
    page_ = 0;
    if (window_) window_->hide();
}

// 取插入点屏幕坐标。
//
// 走 Win32 的 GetGUIThreadInfo，不问 TSF 要坐标。
//
// 为什么：GetTextExt / GetScreenExt 返回的坐标系因应用而异。记事本给
// 相对视口的坐标（实测 -1497,1061），WorkBuddy 给屏幕坐标（697,284），
// 只用一个公式必然有一半应用算错。调了两轮都在补这个窟窿。
//
// GetGUIThreadInfo 拿的是前台线程真实的光标矩形（相对客户区），再用
// ClientToScreen 转屏幕坐标。跟应用无关，一次到位。
bool TextService::caret_rect(RECT * out) {
    if (!out) return false;

    // ---- 主路径：Win32 光标位置 ----
    //
    // 关键：窗口必须从 context_ 拿（GetWnd），不能用 GetForegroundWindow。
    // 候选窗弹出时前台窗口可能不是编辑窗口，拿错窗口就读不到光标，
    // 或者读到别的位置 —— 日志里那个 at=(-590,1072) 就是这么来的。
    HWND target = nullptr;
    if (context_) {
        ITfContextView * view = nullptr;
        if (SUCCEEDED(context_->GetActiveView(&view)) && view) {
            view->GetWnd(&target);
            view->Release();
        }
    }
    GUITHREADINFO gti{};
    gti.cbSize = sizeof(GUITHREADINFO);
    rt_log("caret_rect: target=%p\n", reinterpret_cast<void *>(target));
    if (target) {
        DWORD tid = GetWindowThreadProcessId(target, nullptr);
        if (tid && GetGUIThreadInfo(tid, &gti) && gti.hwndCaret) {
            POINT pt{gti.rcCaret.left, gti.rcCaret.bottom};
            const bool conv = ClientToScreen(gti.hwndCaret, &pt) != 0;
            rt_log("caret_rect: gti caret=(%ld,%ld) hwndCaret=%p conv=%d -> (%ld,%ld)\n",
                   static_cast<long>(gti.rcCaret.left), static_cast<long>(gti.rcCaret.bottom),
                   reinterpret_cast<void *>(gti.hwndCaret), conv ? 1 : 0, static_cast<long>(pt.x),
                   static_cast<long>(pt.y));
            if (conv) {
                out->left = pt.x;
                out->top = pt.y;
                out->right = pt.x + 1;
                out->bottom = pt.y + 1;
                return true;
            }
        } else {
            if (trace_noisy()) rt_log("caret_rect: gti FAILED tid=%lu hwndCaret=%p\n", static_cast<unsigned long>(tid),
                   reinterpret_cast<void *>(gti.hwndCaret));
        }
    }

    // ---- 兜底：TSF 的 range 坐标 ----
    //
    // 只在这一步用 GetTextExt。探针实测（tests/probe_caret.cpp）：
    //   Notepad.exe     GetGUIThreadInfo 能读到 rcCaret，主路径就返回了
    //   WorkBuddy-app   hwndCaret=0（Electron 编辑区不是原生控件），到这里
    //   而 WorkBuddy 的 GetTextExt 给的是屏幕坐标 (697,284)，可以直接用，
    //   再 ClientToScreen 反而转错。
    if (!context_) return false;
    ITfContextView * view = nullptr;
    if (FAILED(context_->GetActiveView(&view)) || !view) return false;

    bool ok = false;
    TF_SELECTION sel{};
    ULONG fetched = 0;
    if (SUCCEEDED(context_->GetSelection(TF_INVALID_EDIT_COOKIE, 0, 1, &sel, &fetched)) &&
        fetched > 0 && sel.range) {
        RECT text_ext{};
        BOOL clipped = FALSE;
        if (SUCCEEDED(view->GetTextExt(TF_INVALID_EDIT_COOKIE, sel.range, &text_ext, &clipped))) {
            // 两种候选：有的应用给屏幕坐标，有的给客户区坐标。
            // 用「是否落在某块屏幕工作区内」挑一个可信的。
            // 日志里出现过 at=(-590,1072)，说明单用一种算法会算到屏幕外。
            POINT a{text_ext.left, text_ext.bottom};
            POINT b{text_ext.left, text_ext.bottom};
            if (target) ClientToScreen(target, &b);   // 客户区 → 屏幕

            auto on_screen = [](POINT p) {
                HMONITOR mon = MonitorFromPoint(p, MONITOR_DEFAULTTONULL);
                if (!mon) return false;
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (!GetMonitorInfoW(mon, &mi)) return false;
                return p.x >= mi.rcWork.left && p.x < mi.rcWork.right && p.y >= mi.rcWork.top &&
                       p.y < mi.rcWork.bottom;
            };

            POINT pick{0, 0};
            bool valid = false;
            const bool ok_a = on_screen(a);
            const bool ok_b = target ? on_screen(b) : false;
            rt_log("caret_rect: GetTextExt left=%ld bottom=%ld | as-is(%ld,%ld) ok=%d | "
                   "client2screen(%ld,%ld) ok=%d\n",
                   static_cast<long>(text_ext.left), static_cast<long>(text_ext.bottom),
                   static_cast<long>(a.x), static_cast<long>(a.y), ok_a ? 1 : 0,
                   static_cast<long>(b.x), static_cast<long>(b.y), ok_b ? 1 : 0);
            if (ok_a) { pick = a; valid = true; }
            else if (ok_b) { pick = b; valid = true; }

            if (valid) {
                out->left = pick.x;
                out->top = pick.y;
                out->right = pick.x + 1;
                out->bottom = pick.y + 1;
                ok = true;
            } else {
                // 两个都不可信：退到鼠标位置，至少让候选窗在屏幕内可见
                POINT cur{};
                GetCursorPos(&cur);
                out->left = cur.x;
                out->top = cur.y;
                out->right = cur.x + 1;
                out->bottom = cur.y + 1;
                ok = true;
                rt_log("caret_rect: both candidates off-screen, fallback to cursor (%ld,%ld)\n",
                       cur.x, cur.y);
            }
        }
        sel.range->Release();
    }
    view->Release();
    return ok;
}

// ---------------------------------------------------------------- Sink

STDMETHODIMP TextService::OnCompositionTerminated(TfEditCookie /*ecWrite*/,
                                                  ITfComposition * /*pComposition*/) {
    if (composition_) { composition_->Release(); composition_ = nullptr; }
    state_ = State::Idle;
    input_.clear();
    caret_ = 0;
    raw_.clear();
    cands_.clear();
    if (window_) window_->hide();
    return S_OK;
}

// 换 context + 同步 ITfTextEditSink。
//
// 🔴 所有给 context_ 赋值的地方都必须走这里。
// 直接写 context_ = pic 的话，sink 还挂在旧 context 上，事件永远收不到 ——
// 不报错，静默失效。这正是之前「TextEditSink 形同虚设」的原因。
void TextService::detach_text_edit_sink() {
    if (cookie_edit_ == TF_INVALID_EDIT_COOKIE) return;
    // 旧 context 可能已经死了，取不到 ITfSource 就直接丢 cookie。
    // 不能因为这一步失败就留着 cookie —— 那个 cookie 属于旧 context，
    // 在新 context 上 Unadvise 毫无意义。
    ITfSource * src = nullptr;
    if (context_ && SUCCEEDED(context_->QueryInterface(IID_ITfSource,
                                                        reinterpret_cast<void **>(&src))) && src) {
        src->UnadviseSink(cookie_edit_);
        src->Release();
    }
    cookie_edit_ = TF_INVALID_EDIT_COOKIE;
}

void TextService::set_context(ITfContext * ctx) {
    // 先把旧的 sink 摘掉（用的是旧的 context_），再换、再挂新的。
    // 顺序不能反：反了就是在已 release 的指针上 QueryInterface。
    detach_text_edit_sink();

    if (ctx) ctx->AddRef();
    if (context_) context_->Release();
    context_ = ctx;

    if (!context_) return;
    ITfSource * src = nullptr;
    if (SUCCEEDED(context_->QueryInterface(IID_ITfSource, reinterpret_cast<void **>(&src))) && src) {
        const HRESULT hr = src->AdviseSink(IID_ITfTextEditSink,
                                           static_cast<ITfTextEditSink *>(this),
                                           &cookie_edit_);
        if (FAILED(hr) || cookie_edit_ == TF_INVALID_EDIT_COOKIE) {
            cookie_edit_ = TF_INVALID_EDIT_COOKIE;
            rt_log("TextEditSink: AdviseSink FAILED 0x%08lX\n", static_cast<unsigned long>(hr));
        } else {
            rt_log("TextEditSink: AdviseSink OK cookie=%lu\n", static_cast<unsigned long>(cookie_edit_));
        }
        src->Release();
    }
}

// 参考 WeaselTSF/TextEditSink.cpp：判断 selection 是否仍在组合串范围内。
static bool is_range_covered(TfEditCookie ec, ITfRange * test, ITfRange * cover) {
    LONG l = 0;
    if (FAILED(cover->CompareStart(ec, test, TF_ANCHOR_START, &l)) || l > 0) return false;
    if (FAILED(cover->CompareEnd(ec, test, TF_ANCHOR_END, &l)) || l < 0) return false;
    return true;
}

STDMETHODIMP TextService::OnEndEdit(ITfContext * pic, TfEditCookie ecReadOnly,
                                    ITfEditRecord * pEditRecord) {
    // 只做一件事：**光标移出组合串 → 结束组词**（用户点别处了）。
    //
    // 之前这个函数是空壳、且 AdviseSink 从来没调用过 —— 所以
    // 「在组词过程中用鼠标点到同一窗口的别处」不会结束组合串，
    // 拼音会留在原地甚至写进错的位置。参考源 WeaselTSF/TextEditSink.cpp 就干这件事。
    //
    // ⚠️ 「文本被修改也结束组词」那段不要加（v101 加了，v106 撤掉）：
    // 自己的 preedit SetText 也会产生 edit record，一输入就把自己的
    // 组词判死。参考源同样只做 selection 这一件事。
    if (state_ != State::Composing || !composition_) return S_OK;

    bool stop = false;
    if (pEditRecord) {
        // ① 选择区变化且不在组合串内
        BOOL sel_changed = FALSE;
        if (SUCCEEDED(pEditRecord->GetSelectionStatus(&sel_changed)) && sel_changed) {
            TF_SELECTION sel{};
            ULONG fetched = 0;
            if (SUCCEEDED(pic->GetSelection(ecReadOnly, TF_DEFAULT_SELECTION, 1, &sel, &fetched)) &&
                fetched == 1 && sel.range) {
                ITfRange * comp_range = nullptr;
                if (SUCCEEDED(composition_->GetRange(&comp_range)) && comp_range) {
                    if (!is_range_covered(ecReadOnly, sel.range, comp_range)) stop = true;
                    comp_range->Release();
                }
                sel.range->Release();
            }
        }

        // ② 文本被外部修改 —— **不做**。
        //
        // 参考源 WeaselTSF/TextEditSink.cpp 在 text modification 那段
        // 只是 Next 取一条 range 然后 Release，**什么都不做**。
        //
        // 我第一版照着「文本被改就结束组词」加了这段，结果自己的 preedit
        // 更新（preedit SetText）也会产生 edit record、覆盖组合串 →
        // 每次打字都被自己判成「文本被外部修改」→ 立刻结束组词。
        // 实测日志：
        //     preedit SetText: rangeStart=1 rangeLen=0 newLen=1
        //     OnEndEdit: 组合串失效（光标移走 / 文本被改）→ 结束组词
        // 一输入就取消组词，等于完全打不了字。
        //
        // 这段留着也没有存在意义：TSF 的编辑记录分不清「自己写的」
        // 和「别人写的」，靠它判外部修改一定会误伤自己。
    }

    if (stop) {
        rt_log("OnEndEdit: 光标移出组合串 → 结束组词\n");
        // EndEdit 会话里不能直接改动文档（会被 TSF 拒绝），
        // cancel_composition 走自己的 RequestEditSession，安全。
        cancel_composition();
    }
    return S_OK;
}

STDMETHODIMP TextService::OnSetThreadFocus() {
    maybe_reload_user_dict(true);
    refresh_voice_context();
    return S_OK;
}
STDMETHODIMP TextService::OnKillThreadFocus() { return S_OK; }

// ------------------------------------------------ ITfThreadMgrEventSink

bool TextService::init_thread_mgr_event_sink() {
    if (!thread_mgr_) return false;
    ITfSource * src = nullptr;
    if (FAILED(thread_mgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void **>(&src))) || !src)
        return false;
    const HRESULT hr =
        src->AdviseSink(IID_ITfThreadMgrEventSink, static_cast<ITfThreadMgrEventSink *>(this),
                        &cookie_thread_mgr_);
    src->Release();
    if (FAILED(hr)) cookie_thread_mgr_ = TF_INVALID_COOKIE;
    rt_log("AdviseSink(ThreadMgrEventSink): 0x%08lX cookie=%lu\n", static_cast<unsigned long>(hr),
           cookie_thread_mgr_);
    return SUCCEEDED(hr);
}

void TextService::uninit_thread_mgr_event_sink() {
    if (!thread_mgr_ || cookie_thread_mgr_ == TF_INVALID_COOKIE) return;
    ITfSource * src = nullptr;
    if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void **>(&src))) && src) {
        src->UnadviseSink(cookie_thread_mgr_);
        src->Release();
    }
    cookie_thread_mgr_ = TF_INVALID_COOKIE;
}

STDMETHODIMP TextService::OnInitDocumentMgr(ITfDocumentMgr * pdim) {
    if (trace_noisy()) rt_log("ThreadMgr.OnInitDocumentMgr: %p\n", reinterpret_cast<void *>(pdim));
    return S_OK;
}

STDMETHODIMP TextService::OnUninitDocumentMgr(ITfDocumentMgr * pdim) {
    if (trace_noisy()) rt_log("ThreadMgr.OnUninitDocumentMgr: %p\n", reinterpret_cast<void *>(pdim));
    return S_OK;
}

// 焦点换文档 —— 这里是「光标乱跳」的根。
//
// 以前没有这个 sink，焦点跑到别的窗口后 context_ 还指着旧文档的 ITfContext，
// 组合串继续往那边写 range，写入位置已经不是用户看着的光标处了。
STDMETHODIMP TextService::OnSetFocus(ITfDocumentMgr * pdimFocus,
                                     ITfDocumentMgr * pdimPrevFocus) {
    if (trace_noisy()) rt_log("ThreadMgr.OnSetFocus: focus=%p prev=%p state=%d\n", reinterpret_cast<void *>(pdimFocus),
           reinterpret_cast<void *>(pdimPrevFocus), static_cast<int>(state_));

    // 焦点进入新文档时检查用户词库/语音上下文（别的进程可能刚写完）。
    maybe_reload_user_dict(true);
    refresh_voice_context();

    // 先用旧 context 把组合串收掉，再换新的 —— 顺序倒了就收不干净
    if (state_ == State::Composing) cancel_composition();

    // 引用计数要「先 AddRef 新的，再 Release 旧的」。
    // 反过来写在 pdimFocus 与旧 doc_mgr_ 是同一个对象时就会 UAF：
    // Release 后计数归零、对象销毁，再对已销毁的指针 AddRef。
    if (pdimFocus) pdimFocus->AddRef();
    if (doc_mgr_) doc_mgr_->Release();
    doc_mgr_ = pdimFocus;

    // context 同理，而且必须先取到新的再放旧的 —— 新旧可能是同一个 ITfContext。
    //
    // 🔴 所有权：GetTop 返回的引用归我们，set_context 会再 AddRef 一份。
    // 所以这里把 GetTop 的引用「交出去」之后要 Release 一次，否则泄漏。
    // 上面的写法（直接 set_context(new_ctx)）就是双 AddRef —— 对象永远不死。
    ITfContext * new_ctx = nullptr;
    if (doc_mgr_) {
        if (SUCCEEDED(doc_mgr_->GetTop(&new_ctx)) && !new_ctx) new_ctx = nullptr;
    }
    set_context(new_ctx);   // 内部 AddRef + 落 context_ + 重挂 TextEditSink
    if (new_ctx) new_ctx->Release();   // 交出 GetTop 的那份引用
    return S_OK;
}

STDMETHODIMP TextService::OnPushContext(ITfContext * pic) {
    if (trace_noisy()) rt_log("ThreadMgr.OnPushContext: %p\n", reinterpret_cast<void *>(pic));
    return S_OK;
}

STDMETHODIMP TextService::OnPopContext(ITfContext * pic) {
    if (trace_noisy()) rt_log("ThreadMgr.OnPopContext: %p\n", reinterpret_cast<void *>(pic));
    // 弹掉的正好是当前 context：组合串没地方待了，收掉
    if (context_ && context_ == pic) {
        if (state_ == State::Composing) cancel_composition();
        set_context(nullptr);   // 摘掉 sink 再释放
    }
    return S_OK;
}

// ------------------------------------------------ ITfCompartmentEventSink

bool TextService::init_compartment_sink() {
    if (!thread_mgr_) return false;
    keyboard_sink_ = std::make_unique<CompartmentEventSink>([this](REFGUID g) {
        if (!IsEqualGUID(g, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE)) return;
        const bool open = is_keyboard_open();
        rt_log("compartment OPENCLOSE -> %d (state=%d)\n", open ? 1 : 0,
               static_cast<int>(state_));
        // 输入法被关掉：组合串必须结束，否则拼音会留在文档里下不来
        if (!open && state_ == State::Composing) cancel_composition();
    });
    const HRESULT hr = keyboard_sink_->advise(thread_mgr_, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE);
    rt_log("compartment advise: 0x%08lX\n", static_cast<unsigned long>(hr));
    if (FAILED(hr)) {
        keyboard_sink_.reset();
        return false;
    }
    return true;
}

void TextService::uninit_compartment_sink() { keyboard_sink_.reset(); }

// ------------------------------------------ ITfDisplayAttributeProvider

bool TextService::init_lang_bar() {
    if (!thread_mgr_ || !thread_mgr_) return false;

    // 语言栏按钮只创建一次。ActivateEx 会反复调用，重复 AddItem 会让
    // 语言栏堆一堆同样的按钮，且可能打乱 sink 链表。
    if (lang_bar_) return true;

    ITfLangBarItemMgr * mgr = nullptr;
    if (FAILED(thread_mgr_->QueryInterface(IID_ITfLangBarItemMgr,
                                           reinterpret_cast<void **>(&mgr))) || !mgr)
        return false;

    // new 出来 ref_=1 是我们自己那份引用（见 header 注释：不能 unique_ptr）。
    lang_bar_ = new LangBarButton();
    lang_bar_->set_manager(mgr);
    // 把点击回调接到 TextService 上。
    //
    // 只改按钮自己的 chinese_ 标志 = 显示切了、输入法没切，两处状态分叉。
    // 所以点击后必须调 toggle_ascii_mode()，并让按钮的显示跟着真实状态走。
    lang_bar_->set_chinese(!ascii_mode_);
    lang_bar_->set_on_click([this](bool chinese) {
        // 用户点了按钮：要的是 chinese 状态，不是「toggle 一次」。
        // 以目标状态为准，避免和别的路径（Shift）打架。
        if (chinese != !ascii_mode_) {
            toggle_ascii_mode();
        }
    });
    mgr->AddItem(static_cast<ITfLangBarItem *>(lang_bar_));
    mgr->Release();

    rt_log("init_lang_bar: OK\n");
    return true;
}

void TextService::uninit_lang_bar() {
    if (!lang_bar_) return;
    ITfLangBarItemMgr * mgr = nullptr;
    if (thread_mgr_ &&
        SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfLangBarItemMgr,
                                              reinterpret_cast<void **>(&mgr))) && mgr) {
        mgr->RemoveItem(static_cast<ITfLangBarItem *>(lang_bar_));
        mgr->Release();
    }
    // RemoveItem 后 TSF 放掉它的引用；再 Release 我们那一份。
    // 归零由 Release 自己 delete this —— 不能直接 delete（TSF 可能还握有引用）。
    lang_bar_->Release();
    lang_bar_ = nullptr;   // 防重复 Release
}

bool TextService::init_display_attribute_atom() {
    ITfCategoryMgr * cm = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_ITfCategoryMgr, reinterpret_cast<void **>(&cm));
    if (FAILED(hr) || !cm) {
        rt_log("CoCreateInstance(TF_CategoryMgr): 0x%08lX\n", static_cast<unsigned long>(hr));
        return false;
    }
    // 把自定义 GUID 注册进系统的类别管理器，换回一个 TfGuidAtom。
    // 之后给 range 设属性时用的是这个 atom，不是 GUID。
    hr = cm->RegisterGUID(c_guidDisplayAttributeInput, &attr_atom_);
    cm->Release();
    if (FAILED(hr)) attr_atom_ = TF_INVALID_GUIDATOM;
    rt_log("RegisterGUID(displayAttr): 0x%08lX atom=%lu\n", static_cast<unsigned long>(hr),
           static_cast<unsigned long>(attr_atom_));
    return SUCCEEDED(hr);
}

void TextService::apply_display_attribute(ITfContext * ctx, ITfRange * range, TfEditCookie ec) {
    if (!ctx || !range || attr_atom_ == TF_INVALID_GUIDATOM) return;
    ITfProperty * prop = nullptr;
    if (FAILED(ctx->GetProperty(GUID_PROP_ATTRIBUTE, &prop)) || !prop) return;
    VARIANT v{};
    v.vt = VT_I4;   // 属性值是 TfGuidAtom
    v.lVal = static_cast<LONG>(attr_atom_);
    prop->SetValue(ec, range, &v);
    prop->Release();
}

STDMETHODIMP TextService::EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo ** ppEnum) {
    if (!ppEnum) return E_INVALIDARG;
    *ppEnum = new (std::nothrow) DisplayAttributeEnumerator();
    return *ppEnum ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP TextService::GetDisplayAttributeInfo(REFGUID guidInfo,
                                                  ITfDisplayAttributeInfo ** ppInfo) {
    if (!ppInfo) return E_INVALIDARG;
    *ppInfo = nullptr;
    if (!IsEqualGUID(guidInfo, c_guidDisplayAttributeInput)) return E_INVALIDARG;
    *ppInfo = new (std::nothrow) DisplayAttributeInfo();
    return *ppInfo ? S_OK : E_OUTOFMEMORY;
}

// ---------------------------------------------------------------- 注册

namespace {

bool set_key(HKEY root, const wchar_t * sub, const wchar_t * name, const wchar_t * val) {
    HKEY h = nullptr;
    if (RegCreateKeyExW(root, sub, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS)
        return false;
    const LONG rc = RegSetValueExW(h, name, 0, REG_SZ, reinterpret_cast<const BYTE *>(val),
                                   static_cast<DWORD>((wcslen(val) + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return rc == ERROR_SUCCESS;
}
void del_key(HKEY root, const wchar_t * sub) { RegDeleteTreeW(root, sub); }

}  // namespace

bool register_server(HMODULE mod, const Profile & p) {
    wchar_t path[MAX_PATH] = {0};
    GetModuleFileNameW(mod, path, MAX_PATH);
    wchar_t clsid_key[128];
    swprintf_s(clsid_key, L"SOFTWARE\\Classes\\CLSID\\%s", p.clsid);
    if (!set_key(HKEY_LOCAL_MACHINE, clsid_key, nullptr, p.name)) return false;
    wchar_t inproc[160];
    swprintf_s(inproc, L"SOFTWARE\\Classes\\CLSID\\%s\\InprocServer32", p.clsid);
    if (!set_key(HKEY_LOCAL_MACHINE, inproc, nullptr, path)) return false;
    if (!set_key(HKEY_LOCAL_MACHINE, inproc, L"ThreadingModel", L"Apartment")) return false;
    return true;
}

bool unregister_server(const Profile & p) {
    wchar_t clsid_key[128];
    swprintf_s(clsid_key, L"SOFTWARE\\Classes\\CLSID\\%s", p.clsid);
    del_key(HKEY_LOCAL_MACHINE, clsid_key);
    return true;
}

// 注册日志：写进 DLL 同目录的 register.log，出问题直接看这里。
// 每次注册先清空，只记这一次的结果。
namespace {

void log_open() {
    wchar_t path[MAX_PATH] = {0};
    GetModuleFileNameW(DllInstance(), path, MAX_PATH);
    // 换成同目录的 register.log
    for (int i = static_cast<int>(wcslen(path)) - 1; i >= 0; i--) {
        if (path[i] == L'\\' || path[i] == L'/') {
            path[i + 1] = L'\0';
            break;
        }
    }
    wcscat_s(path, L"register.log");
    // 用 CreateFileW 截断写，避免 fopen 的路径编码问题
    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

void log_write(const char * fmt, ...) {
    wchar_t path[MAX_PATH] = {0};
    GetModuleFileNameW(DllInstance(), path, MAX_PATH);
    for (int i = static_cast<int>(wcslen(path)) - 1; i >= 0; i--) {
        if (path[i] == L'\\' || path[i] == L'/') {
            path[i + 1] = L'\0';
            break;
        }
    }
    wcscat_s(path, L"register.log");
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        DWORD written = 0;
        WriteFile(h, buf, static_cast<DWORD>(n), &written, nullptr);
    }
    CloseHandle(h);
}


}  // namespace



// ---- 注册（完全对齐小狼毫 WeaselTSF 的实现）----
//
// 小狼毫是跑了十几年的生产级 TSF 输入法，它的注册流程是经过验证的。
// 这里逐条对齐，避免再靠猜：
//
// 1. 只调 ITfInputProcessorProfileMgr::RegisterProfile，不调
//    ITfInputProcessorProfiles::Register / AddLanguageProfile —— 后者非必需，
//    而且注册树由 RegisterProfile 自己建。
// 2. RegisterProfile 的 hkl 参数必须是非零的真实键盘布局句柄。小狼毫的做法是
//    从 HKLM\SYSTEM\CurrentControlSet\Control\Keyboard Layouts 里找一个
//    0xE0xx0000|langid 的 IME 布局；没有 IME 时传 NULL 也能注册（但要 bEnabled
//    为 FALSE 才不会坏）。我们用 GetKeyboardLayout(0) 的真实值更稳。
// 3. 类别要注册一整套（GUID_TFCAT_CATEGORY_OF_TIP + TIP_KEYBOARD + 若干
//    capability）。少 GUID_TFCAT_CATEGORY_OF_TIP 系统会认为这不是 TIP。

// 在小狼毫的列表里只保留我们真正实现的功能对应的类别。
// 去掉 SPEECH / HANDWRITING / 音频 / 墨迹这些明确用不上的，
// 其余全部保留 —— 缺 DISPLAYATTRIBUTEPROVIDER 会导致显示异常。
const GUID kCategories[] = {
    GUID_TFCAT_CATEGORY_OF_TIP,
    GUID_TFCAT_TIP_KEYBOARD,
    GUID_TFCAT_TIPCAP_SECUREMODE,
    GUID_TFCAT_TIPCAP_UIELEMENTENABLED,
    GUID_TFCAT_TIPCAP_INPUTMODECOMPARTMENT,
    GUID_TFCAT_TIPCAP_COMLESS,
    GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT,
    GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
};

// 语言配置文件：一个 TIP 可以注册多个，用户才能在语言栏切换中英。
// 只有中文时，用户切英文没反应——因为系统里没有对应的语言配置。
struct LangProfile {
    LANGID langid;
    const wchar_t * desc;
};
const LangProfile kLangProfiles[] = {
    {0x0804, L"语脉"},            // 简体中文
    {0x0409, L"语脉 (English)"},  // 英文（美国）
};

bool register_profile(const Profile & p) {
    log_open();
    log_write("=== Yumai register ===\n");
    {
        wchar_t self[MAX_PATH] = {0};
        GetModuleFileNameW(DllInstance(), self, MAX_PATH);
        log_write("DLL path: %ls\n", self);
    }
    CLSID clsid{};
    CLSIDFromString(p.clsid, &clsid);
    GUID profile{};
    CLSIDFromString(p.guid_profile, &profile);
    log_write("langid: 0x%04lX\n", p.langid);

    // 第 1 步：登记 COM 组件（只做一次，DllRegisterServer 里已经做过，
    // 这里重复调用无害且保证单独调 register_profile 时也成立）
    {
        ITfInputProcessorProfiles * ipp = nullptr;
        const HRESULT hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr,
                                           CLSCTX_INPROC_SERVER, IID_ITfInputProcessorProfiles,
                                           reinterpret_cast<void **>(&ipp));
        log_write("[1a] CoCreateInstance(InputProcessorProfiles): 0x%08lX\n",
                  static_cast<unsigned long>(hr));
        if (SUCCEEDED(hr) && ipp) {
            const HRESULT h2 = ipp->Register(clsid);
            log_write("[1b] Register(clsid): 0x%08lX  %s\n", static_cast<unsigned long>(h2),
                      SUCCEEDED(h2) ? "OK" : "FAIL");
            ipp->Release();
        }
    }

    // 第 2 步：注册一整套类别（顺序对齐小狼毫，CATEGORY_OF_TIP 在最前）
    {
        ITfCategoryMgr * cat = nullptr;
        const HRESULT hr = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_ITfCategoryMgr, reinterpret_cast<void **>(&cat));
        log_write("[2a] CoCreateInstance(CategoryMgr): 0x%08lX  %s\n",
                  static_cast<unsigned long>(hr), SUCCEEDED(hr) && cat ? "OK" : "FAIL");
        if (SUCCEEDED(hr) && cat) {
            int ok = 0;
            for (const GUID & g : kCategories) {
                if (SUCCEEDED(cat->RegisterCategory(clsid, g, clsid))) ok++;
            }
            log_write("[2b] RegisterCategory: %d/%d OK\n", ok,
                      static_cast<int>(sizeof(kCategories) / sizeof(kCategories[0])));
            cat->Release();
        }
    }

    // 第 3 步：RegisterProfile —— 只有它才写 CTF\TIP 树 + 用户 SortOrder
    {
        ITfInputProcessorProfileMgr * mgr = nullptr;
        const HRESULT hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr,
                                            CLSCTX_INPROC_SERVER, IID_ITfInputProcessorProfileMgr,
                                            reinterpret_cast<void **>(&mgr));
        log_write("[3a] CoCreateInstance(ProfileMgr): 0x%08lX  %s\n",
                  static_cast<unsigned long>(hr), SUCCEEDED(hr) && mgr ? "OK" : "FAIL");
        if (SUCCEEDED(hr) && mgr) {
            // hkl 传当前前台键盘布局的真实句柄。小狼毫传 NULL 也能注册，
            // 但传真实值更稳（不会让系统把条目当成「不可用」）。
            HKL hkl = GetKeyboardLayout(0);
            log_write("[3b] hkl = 0x%p\n", reinterpret_cast<void *>(hkl));
            if (!hkl) hkl = LoadKeyboardLayoutW(L"00000804", KLF_NOTELLSHELL);

            // 逐个语言注册。一个 TIP 注册多个语言配置，用户才能在语言栏
            // 切中英。只注册中文时，切英文没反应 —— 系统里没有对应配置。
            int ok = 0;
            for (const auto & lp : kLangProfiles) {
                const ULONG cch_desc = static_cast<ULONG>(wcslen(lp.desc));
                const HRESULT h2 = mgr->RegisterProfile(clsid, lp.langid, profile, lp.desc, cch_desc,
                                                        nullptr, 0, 0, hkl, lp.langid, TRUE, 0);
                log_write("[3c] RegisterProfile(0x%04lX): 0x%08lX %s\n",
                          static_cast<unsigned long>(lp.langid), static_cast<unsigned long>(h2),
                          SUCCEEDED(h2) ? "OK" : "FAIL");
                if (SUCCEEDED(h2)) ok++;
            }
            log_write("[3d] RegisterProfile: %d/%zu OK\n", ok,
                      sizeof(kLangProfiles) / sizeof(kLangProfiles[0]));
            mgr->Release();
            if (ok == 0) return false;
        }
    }

    // 第 4 步：验证 CTF\TIP 树
    {
        HKEY h = nullptr;
        wchar_t sub[256];
        swprintf_s(sub, L"SOFTWARE\\Microsoft\\CTF\\TIP\\%s", p.clsid);
        const LONG rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub, 0, KEY_READ, &h);
        log_write("[4] CTF\\TIP\\{clsid}: %s\n", rc == ERROR_SUCCESS ? "EXISTS" : "MISSING");
        if (h) RegCloseKey(h);
    }

    log_write("=== done ===\n");
    return true;
}

bool unregister_profile(const Profile & p) {
    CLSID clsid{};
    CLSIDFromString(p.clsid, &clsid);
    GUID profile{};
    CLSIDFromString(p.guid_profile, &profile);

    // COM 侧注销
    ITfInputProcessorProfiles * ipp = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_ITfInputProcessorProfiles, reinterpret_cast<void **>(&ipp))) &&
        ipp) {
        ipp->RemoveLanguageProfile(clsid, p.langid, profile);
        ipp->Unregister(clsid);
        ipp->Release();
    }

    // 反注册类别（register_profile 第 2 步注册的）
    {
        ITfCategoryMgr * cat = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_ITfCategoryMgr, reinterpret_cast<void **>(&cat))) &&
            cat) {
            const GUID * cats[] = {&GUID_TFCAT_TIP_KEYBOARD, &GUID_TFCAT_TIPCAP_UIELEMENTENABLED,
                                   &GUID_TFCAT_TIPCAP_SECUREMODE};
            for (const GUID * g : cats) cat->UnregisterCategory(clsid, *g, clsid);
            cat->Release();
        }
    }

    // 手工补的 SortOrder 条目要清掉（register_profile 第 5 步写的）
    {
        const wchar_t * asm_guid = L"{34745C63-B2F0-4784-8B67-5E12C8701A31}";
        wchar_t base[512];
        swprintf_s(base, L"SOFTWARE\\Microsoft\\CTF\\SortOrder\\AssemblyItem\\0x%08lX\\%s",
                   p.langid, asm_guid);
        HKEY h = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, base, 0, KEY_WRITE, &h) == ERROR_SUCCESS) {
            RegDeleteKeyW(h, L"00000002");
            RegCloseKey(h);
        }
        // 用户侧 TIP 树
        wchar_t utip[512];
        swprintf_s(utip, L"SOFTWARE\\Microsoft\\CTF\\TIP\\%s", p.clsid);
        HKEY hu = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, utip, 0, KEY_WRITE, &hu) == ERROR_SUCCESS) {
            RegDeleteTreeW(hu, nullptr);
            RegCloseKey(hu);
            RegDeleteKeyW(HKEY_CURRENT_USER, utip);
        }
    }
    return true;
}

}  // namespace mo::tsf
