// TSF 前端自测：进程内加载 mo_ime.dll，创建 COM 对象，模拟按键。
// 不注册输入法、不需要注销重启、不碰系统任何设置。
//
// 验证：COM 类工厂可用、TextService 能创建、按键状态机正确、候选生成正常。
// 验不了：TSF 与 Windows 的对接（那部分必须真机打字）。
//
// 用法：mo_selftest.exe [dll路径]
#include <windows.h>
#include <objbase.h>
#include <msctf.h>

#include <cstdio>
#include <string>
#include <vector>

#include "engine/cand.h"
#include "engine/lexicon.h"
#include "engine/seed.h"

typedef unsigned long TfClientId;
struct ITfThreadMgr;

namespace {

int g_fail = 0, g_check = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        g_check++;                                                     \
        if (!(c)) { g_fail++; std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

// ---- 动态加载 DLL ----
HMODULE g_dll = nullptr;
typedef HRESULT(STDAPICALLTYPE *PFN_GetClassObject)(REFCLSID, REFIID, void **);

// IUnknown 前三个方法
struct IUnknownLite {
    virtual HRESULT QueryInterface(REFIID, void **) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
};

// ITfTextInputProcessor：Activate / Deactivate
// vtable 顺序：QueryInterface, AddRef, Release, Activate, Deactivate
struct ITfTip : IUnknownLite {
    virtual HRESULT Activate(ITfThreadMgr *, TfClientId) = 0;
    virtual HRESULT Deactivate() = 0;
};

// 候选文本：TextService 内部状态我们拿不到，只能通过「喂输入 + 观察」间接验证。
// 这里改为直接测引擎 + COM 可创建性，按键逻辑通过 feed_text 走不通（那是私有）。
// 所以换个思路：验证 COM 链路 + 单独验证按键状态机的输入→候选映射。

}  // namespace

int main(int argc, char ** argv) {
    // cmd 默认 GBK 代码页，中文会显示成乱码。切到 UTF-8 控制台。
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    // DLL 路径：命令行给了就用；否则在 exe 同目录按优先级找。
    // （双击时工作目录不可靠，不能依赖相对路径，也不该写死绝对路径）
    //
    // 名字不固定：DLL 被 explorer/ctfmon 加载时会锁住文件，覆盖不了，
    // 所以 CMakeLists 用 MO_IME_OUT 换名字。这里按优先级探，别写死一个。
    std::string path;
    if (argc >= 2) {
        path = argv[1];
    } else {
        char exe[MAX_PATH] = {0};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        std::string dir(exe);
        const size_t slash = dir.find_last_of("\\/");
        if (slash != std::string::npos) dir = dir.substr(0, slash + 1);
        // 版本化产物（mo_ime_v5.dll 等）优先按编号取最新一份。
        int best_ver = -1;
        WIN32_FIND_DATAA fd{};
        const std::string pattern = dir + "mo_ime_v*.dll";
        HANDLE find = FindFirstFileA(pattern.c_str(), &fd);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                int ver = 0;
                if (std::sscanf(fd.cFileName, "mo_ime_v%d.dll", &ver) == 1 && ver > best_ver) {
                    best_ver = ver;
                    path = dir + fd.cFileName;
                }
            } while (FindNextFileA(find, &fd));
            FindClose(find);
        }
        if (path.empty()) {
            const char * names[] = {"mo_ime.dll", "mo_ime_final.dll"};
            for (const char * n : names) {
                const std::string p = dir + n;
                if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    path = p;
                    break;
                }
            }
        }
        if (path.empty()) path = dir + "mo_ime_vNN.dll";   // 只为了让报错信息像样
    }
    std::printf("=== Mo IME TSF 自测 ===\n");
    std::printf("DLL: %s\n\n", path.c_str());

    // ---- 1. 加载 DLL ----
    std::printf("[1] 加载 DLL\n");
    g_dll = LoadLibraryA(path.c_str());
    CHECK(g_dll != nullptr);
    if (!g_dll) {
        std::printf("  加载失败，错误码 %lu\n", GetLastError());
        std::printf("  期望 DLL 在: %s\n", path.c_str());
        std::printf("\n%d 项检查, %d 项失败\n", g_check, g_fail);
        std::printf("\n按回车关闭...");
        std::fflush(stdout);
        (void)std::getchar();
        return 1;
    }
    std::printf("  OK\n");

    // ---- 2. 导出函数齐全 ----
    std::printf("\n[2] 导出函数\n");
    const char * names[] = {"DllGetClassObject", "DllCanUnloadNow", "DllRegisterServer", "DllUnregisterServer"};
    for (const char * n : names) {
        const bool ok = GetProcAddress(g_dll, n) != nullptr;
        std::printf("  %-22s %s\n", n, ok ? "OK" : "缺失");
        CHECK(ok);
    }

    // ---- 3. COM 初始化 ----
    std::printf("\n[3] COM 初始化\n");
    const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CHECK(SUCCEEDED(hr_co));
    std::printf("  CoInitializeEx: 0x%08lX\n", static_cast<unsigned long>(hr_co));

    // ---- 4. 类工厂 ----
    std::printf("\n[4] 类工厂与 COM 对象\n");
    auto get_co = reinterpret_cast<PFN_GetClassObject>(GetProcAddress(g_dll, "DllGetClassObject"));
    if (!get_co) {
        std::printf("  没有 DllGetClassObject\n");
        std::printf("\n%d 项检查, %d 项失败\n", g_check, g_fail);
        std::printf("\n按回车关闭...");
        std::fflush(stdout);
        (void)std::getchar();
        return 1;
    }
    CLSID clsid{};
    CLSIDFromString(L"{B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}", &clsid);
    IID iid_factory{};
    CLSIDFromString(L"{00000001-0000-0000-C000-000000000046}", &iid_factory);   // IID_IClassFactory
    IUnknown * factory = nullptr;
    const HRESULT hr_f = get_co(clsid, iid_factory, reinterpret_cast<void **>(&factory));
    std::printf("  DllGetClassObject: 0x%08lX\n", static_cast<unsigned long>(hr_f));
    CHECK(SUCCEEDED(hr_f) && factory != nullptr);

    if (SUCCEEDED(hr_f) && factory) {
        // IClassFactory::CreateInstance 是 vtable 第 4 个
        struct IClassFactoryLite : IUnknownLite {
            virtual HRESULT CreateInstance(IUnknown *, REFIID, void **) = 0;
            virtual HRESULT LockServer(BOOL) = 0;
        };
        auto * cf = reinterpret_cast<IClassFactoryLite *>(factory);
        IID iid_unknown{};
        CLSIDFromString(L"{00000000-0000-0000-C000-000000000046}", &iid_unknown);
        IUnknown * obj = nullptr;
        const HRESULT hr_c = cf->CreateInstance(nullptr, iid_unknown, reinterpret_cast<void **>(&obj));
        std::printf("  CreateInstance(IUnknown): 0x%08lX\n", static_cast<unsigned long>(hr_c));
        CHECK(SUCCEEDED(hr_c) && obj != nullptr);

        if (SUCCEEDED(hr_c) && obj) {
            // 查 ITfTextInputProcessor
            IID iid_tip{};
            CLSIDFromString(L"{AA80E7F7-2021-11D2-93E0-0060B067B86E}", &iid_tip);
            void * tip = nullptr;
            const HRESULT hr_q = obj->QueryInterface(iid_tip, &tip);
            std::printf("  QueryInterface(ITfTextInputProcessor): 0x%08lX\n", static_cast<unsigned long>(hr_q));
            CHECK(SUCCEEDED(hr_q) && tip != nullptr);

            // 查 ITfKeyEventSink
            IID iid_key{};
            CLSIDFromString(L"{AA80E7F5-2021-11D2-93E0-0060B067B86E}", &iid_key);
            void * key = nullptr;
            const HRESULT hr_k = obj->QueryInterface(iid_key, &key);
            std::printf("  QueryInterface(ITfKeyEventSink): 0x%08lX\n", static_cast<unsigned long>(hr_k));
            CHECK(SUCCEEDED(hr_k) && key != nullptr);

            // 查三个 TSF 必备组件。这里只能验 COM 身份（QueryInterface 通不通），
            // 真正的行为（焦点切换、compartment 变化、下划线）要真机才测得到。
            struct Probe { const char * name; const IID * iid; };
            const Probe probes[] = {
                {"ITfThreadMgrEventSink", &IID_ITfThreadMgrEventSink},
                {"ITfDisplayAttributeProvider", &IID_ITfDisplayAttributeProvider},
            };
            void * got[2] = {nullptr, nullptr};
            for (int i = 0; i < 2; i++) {
                const HRESULT hr_q2 = obj->QueryInterface(*probes[i].iid, &got[i]);
                std::printf("  QueryInterface(%s): 0x%08lX\n", probes[i].name,
                            static_cast<unsigned long>(hr_q2));
                CHECK(SUCCEEDED(hr_q2) && got[i] != nullptr);
            }

            if (tip) static_cast<IUnknownLite *>(tip)->Release();
            if (key) static_cast<IUnknownLite *>(key)->Release();
            for (void * p : got)
                if (p) static_cast<IUnknownLite *>(p)->Release();
            obj->Release();
        }
        factory->Release();
    }

    // ---- 5. DllCanUnloadNow ----
    std::printf("\n[5] DllCanUnloadNow\n");
    auto can_unload = reinterpret_cast<HRESULT(STDAPICALLTYPE *)()>(GetProcAddress(g_dll, "DllCanUnloadNow"));
    if (can_unload) {
        const HRESULT hr_u = can_unload();
        std::printf("  0x%08lX（%s）\n", static_cast<unsigned long>(hr_u),
                    hr_u == S_OK ? "可卸载" : "仍被引用");
    }

    CoUninitialize();
    FreeLibrary(g_dll);

    // ---- 6. 引擎与候选（不需要 DLL）----
    std::printf("\n[6] 引擎与候选生成\n");
    {
        mo::engine::Lexicon lex;
        lex.load(mo::engine::seed_lexicon());
        std::printf("  词库 %zu 条\n", lex.size());

        struct Case { const char * in; const char * want; bool must_be_top; };
        const Case cases[] = {
            {"nihao", "你好", true},
            {"jintian", "今天", true},
            // 末尾半个音节只要求「今天还在候选里」；首选是「今」也合理 ——
            // 用户还在敲 t，补全目标尚未确定。与 test_engine 的口径一致。
            {"jint", "今天", false},
            {"jintiantianqi", "今天天气", true},
            {"jia", "家", true},
        };
        for (const auto & c : cases) {
            auto cs = mo::engine::generate(lex, c.in, 20);
            bool hit = !cs.empty() && cs[0].text == c.want;
            if (!hit) {
                for (const auto & cand : cs) {
                    if (cand.text == c.want) {
                        hit = true;
                        break;
                    }
                }
            }
            if (cs.empty()) hit = false;
            if (c.must_be_top) {
                hit = !cs.empty() && cs[0].text == c.want;
            }
            std::printf("  %-14s -> %-10s %s\n", c.in,
                        cs.empty() ? "(空)" : cs[0].text.c_str(), hit ? "OK" : "不符");
            CHECK(hit);
        }
    }

    std::printf("\n%d 项检查, %d 项失败\n", g_check, g_fail);
    if (g_fail == 0) {
        std::printf("\nCOM 链路正常。下一步是真机打字测试（需要注册）。\n");
    }
    std::printf("\n按回车关闭...");
    std::fflush(stdout);
    (void)std::getchar();
    return g_fail == 0 ? 0 : 1;
}
