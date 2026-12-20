// mo_reg —— 注册/注销输入法 DLL，并列出仍占用旧 DLL 的进程。
//
// 存在的理由：之前用 install_v33.bat 调 reg_helper.ps1，而那个脚本靠
// Add-Type 在运行时编译 C#。PowerShell 的 Add-Type 会拉起 csc.exe，
// 于是用户装一次会看到黑窗口闪两下（注销一次、注册一次），看着像病毒。
//
// 这里用纯 Win32 直接 LoadLibrary + DllRegisterServer，没有子进程，
// 不会弹任何窗口。.bat 只需要一行 `mo_reg register <dll>`。
//
// 用法：
//   mo_reg register   <dll 路径>
//   mo_reg unregister [dll 路径]    省略路径时注销注册表当前指向的 DLL
//   mo_reg list                     列出加载 mo_ime*.dll 的进程
//
// 退出码：0 成功，1 失败，2 参数错。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kClsid[] = L"{B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}";

// 调 DLL 里的导出函数。返回 0 表示 S_OK。
int call_export(const std::wstring & dll, const char * func) {
    HMODULE mod = LoadLibraryW(dll.c_str());
    if (!mod) {
        std::printf("  ERROR: LoadLibrary failed for %ls (err %lu)\n", dll.c_str(),
                    GetLastError());
        return 1;
    }
    using Fn = HRESULT(STDAPICALLTYPE *)();
    auto fn = reinterpret_cast<Fn>(GetProcAddress(mod, func));
    if (!fn) {
        std::printf("  ERROR: export %s not found\n", func);
        FreeLibrary(mod);
        return 1;
    }
    const HRESULT hr = fn();
    // 不 FreeLibrary：DllUnregisterServer 之后立刻 Free 会让 DLL 里的
    // 静态对象析构顺序不可控；进程马上退出，交给系统清理更安全。
    if (FAILED(hr)) {
        std::printf("  FAILED: %s returned 0x%08lX\n", func,
                    static_cast<unsigned long>(hr));
        if (hr == E_ACCESSDENIED) {
            std::printf("    E_ACCESSDENIED - 需要管理员权限（注册写 HKLM）\n");
        }
        return 1;
    }
    std::printf("  OK: %s returned S_OK\n", func);
    return 0;
}

// 读注册表里当前登记的 DLL。给 uninstall.bat 用：不用预先知道 vNN，
// 就能注销当前真正生效的那一份。
std::wstring registered_dll() {
    wchar_t key[256];
    swprintf_s(key, L"SOFTWARE\\Classes\\CLSID\\%s\\InprocServer32", kClsid);
    HKEY h{};
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &h) != ERROR_SUCCESS) return {};
    wchar_t val[2048] = {0};
    DWORD cb = sizeof(val);
    DWORD type = 0;
    const LONG rc = RegQueryValueExW(h, nullptr, nullptr, &type,
                                     reinterpret_cast<BYTE *>(val), &cb);
    RegCloseKey(h);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return {};
    if (type == REG_EXPAND_SZ) {
        wchar_t expanded[2048] = {0};
        if (ExpandEnvironmentStringsW(val, expanded, 2048) > 0) return expanded;
    }
    return val;
}

// 列出加载了 mo_ime*.dll 的进程。
//
// 这一步很重要：TSF 输入法 DLL 是每个进程各自加载的，注册新 DLL
// 不会更新已经运行的进程。曾经出现一台机器上同时挂着 v24~v32 八份，
// 用户以为「改了没用」，其实改的代码压根没被执行。
//
// expect：当前应该跑的版本号片段（如 L"v36"）。
// 传空就只列清单、不判断新旧。
//
// 原来这里硬编码 "v33"，编到 v36 之后所有进程都被判成旧版本 ——
// 数字看着吓人但没意义。现在由 install 脚本把自己的 OUT 传进来。
int list_holders(const wchar_t * expect) {
    std::printf("\n=== 正在加载 mo_ime*.dll 的进程 ===\n");

    // 模块名按进程枚举要 Process32First 走一遍快照；
    // 这里用 Toolhelp 的模块快照更省事。
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        std::printf("  ERROR: CreateToolhelp32Snapshot failed\n");
        return 0;   // 列不出来不算失败
    }

    int count = 0;
    int stale = 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            HANDLE ps = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE,
                                    pe.th32ProcessID);
            if (!ps) continue;
            HANDLE ms = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                                 pe.th32ProcessID);
            if (ms != INVALID_HANDLE_VALUE) {
                MODULEENTRY32W me{};
                me.dwSize = sizeof(me);
                if (Module32FirstW(ms, &me)) {
                    do {
                        std::wstring name = me.szModule;
                        if (name.size() >= 6 && _wcsnicmp(name.c_str(), L"mo_ime", 6) == 0) {
                            std::printf("  %-24ls -> %ls\n", pe.szExeFile, me.szExePath);
                            count++;
                            // 「不是最新版本」的判据：文件名里没有当前版号。
                            // expect 为空时只列清单、不判新旧。
                            if (expect && *expect && wcsstr(me.szExePath, expect) == nullptr) {
                                stale++;
                            }
                        }
                    } while (Module32NextW(ms, &me));
                }
                CloseHandle(ms);
            }
            CloseHandle(ps);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    if (count == 0) {
        std::printf("  (没有进程加载，输入法当前未激活)\n");
    } else if (stale > 0) {
        std::printf("\n  其中 %d 个挂的不是最新版本 —— 这些应用必须重启才会用上新 DLL。\n",
                    stale);
    } else if (expect && *expect && count > 0) {
        std::printf("\n  全部是最新版本。\n");
    }
    return 0;
}

}  // namespace

int main(int argc, char ** argv) {
    // 本程序输出 UTF-8 中文；cmd 默认是 GBK(936)，不切码页会全变乱码。
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    if (argc < 2) {
        std::printf("用法：mo_reg register <dll> | mo_reg unregister [dll] | mo_reg list [当前版本]\n");
        std::printf("  unregister 省略 dll 时注销注册表当前指向的 DLL；\n");
        std::printf("  list 当前版本：如 v5。给了就标出哪些进程挂的是旧版本；不给就只列清单。\n");
        return 2;
    }
    const char * action = argv[1];

    if (std::strcmp(action, "list") == 0) {
        // 第三参数是期望的版本片段（install 脚本传自己的 %OUT%）。
        // 不传就只列清单。
        wchar_t expect[64] = {0};
        if (argc >= 3 && argv[2][0]) {
            MultiByteToWideChar(CP_ACP, 0, argv[2], -1, expect, 64);
        }
        return list_holders(expect);
    }

    if (std::strcmp(action, "register") != 0 && std::strcmp(action, "unregister") != 0) {
        std::printf("未知动作：%s\n", action);
        return 2;
    }

    std::wstring dll;
    if (argc >= 3) {
        // argv 是 ANSI(GBK)，路径含中文会坏。用宽字符版本重新取。
        wchar_t wide[MAX_PATH] = {0};
        const int n = MultiByteToWideChar(CP_ACP, 0, argv[2], -1, wide, MAX_PATH);
        if (n <= 0) {
            std::printf("路径转换失败\n");
            return 1;
        }
        dll = wide;
    } else if (std::strcmp(action, "unregister") == 0) {
        dll = registered_dll();
        if (dll.empty()) {
            std::printf("  ERROR: 注册表没有记录当前 DLL；请显式给出要注销的 dll 路径\n");
            return 1;
        }
    } else {
        std::printf("缺少 DLL 路径\n");
        return 2;
    }

    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::printf("  ERROR: DLL 不存在：%ls\n", dll.c_str());
        return 1;
    }

    const int rc = call_export(dll, std::strcmp(action, "register") == 0 ? "DllRegisterServer"
                                                                        : "DllUnregisterServer");

    // 注册后顺手验一下注册表指向，省得靠人肉 reg query
    if (rc == 0 && std::strcmp(action, "register") == 0) {
        wchar_t key[256];
        swprintf_s(key, L"SOFTWARE\\Classes\\CLSID\\%s\\InprocServer32", kClsid);
        HKEY h{};
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &h) == ERROR_SUCCESS) {
            wchar_t val[MAX_PATH] = {0};
            DWORD cb = sizeof(val);
            DWORD type = 0;
            if (RegQueryValueExW(h, nullptr, nullptr, &type, reinterpret_cast<BYTE *>(val), &cb) ==
                    ERROR_SUCCESS &&
                type == REG_SZ) {
                std::printf("  注册表指向：%ls\n", val);
            }
            RegCloseKey(h);
        }
    }
    return rc;
}