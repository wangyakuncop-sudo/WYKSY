// 输入法枚举自测：直接问 TSF「系统里有哪些输入法」，不依赖 Win+Space 界面。
//
// 这能区分两种情况：
//   a) 枚举不到 Mo  -> 注册数据有问题（查注册表）
//   b) 枚举得到 Mo  -> 注册没问题，是 UI 缓存或 DLL 加载失败
//
// 用法：mo_enum_ime.exe [CLSID]
#include <windows.h>
#include <msctf.h>

#include <cstdio>
#include <string>

#pragma comment(lib, "ole32.lib")

static std::wstring clsid_str(REFCLSID c) {
    wchar_t buf[64] = {0};
    StringFromGUID2(c, buf, 64);
    return buf;
}

int main(int argc, char ** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::printf("=== 系统输入法枚举 ===\n\n");

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // 目标 CLSID
    CLSID target{};
    const wchar_t * target_str = argc >= 2
        ? nullptr
        : L"{B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}";
    if (argc >= 2) {
        // UTF-8 -> UTF-16
        const int n = MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, nullptr, 0);
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, &w[0], n);
        CLSIDFromString(w.c_str(), &target);
    } else {
        CLSIDFromString(target_str, &target);
    }
    std::printf("目标 CLSID: %ls\n", clsid_str(target).c_str());

    // ---- 1. 通过 ITfInputProcessorProfileMgr 枚举 ----
    ITfInputProcessorProfileMgr * mgr = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_ITfInputProcessorProfileMgr, reinterpret_cast<void **>(&mgr));
    std::printf("\n[1] CoCreateInstance(ProfileMgr): 0x%08lX\n", static_cast<unsigned long>(hr));
    if (FAILED(hr) || !mgr) {
        std::printf("  拿不到 ProfileMgr，无法枚举\n");
        CoUninitialize();
        std::printf("\n按回车关闭...");
        (void)getchar();
        return 1;
    }

    // 枚举全部语言
    const LANGID langs[] = {0x0804, 0x0404, 0x0000};
    bool found = false;
    int total = 0;
    for (LANGID lang : langs) {
        if (lang == 0) break;
        IEnumTfInputProcessorProfiles * e = nullptr;
        const HRESULT hr2 = mgr->EnumProfiles(lang, &e);
        std::printf("\n[2] EnumProfiles(0x%04X): 0x%08lX\n", lang, static_cast<unsigned long>(hr2));
        if (FAILED(hr2) || !e) continue;

        TF_INPUTPROCESSORPROFILE pip{};
        ULONG fetched = 0;
        int i = 0;
        while (e->Next(1, &pip, &fetched) == S_OK && fetched == 1) {
            total++;
            const bool is_ours = IsEqualCLSID(pip.clsid, target);
            if (is_ours) found = true;
            wprintf(L"  [%d] %ls  type=%lu  langid=0x%04X  %s\n", i,
                         clsid_str(pip.clsid).c_str(), pip.dwProfileType, pip.langid,
                         is_ours ? L"<== 我们的" : L"");
            i++;
        }
        std::printf("  小计 %d 个\n", i);
        e->Release();
    }
    mgr->Release();

    std::printf("\n=== 结论 ===\n");
    std::printf("  枚举到输入法总数: %d\n", total);
    if (found) {
        std::printf("  Mo 已注册且系统能枚举到 ✓\n");
        std::printf("  -> 注册数据没问题。Win+Space 不显示的原因在 UI 缓存或 DLL 加载失败。\n");
    } else {
        std::printf("  Mo 没被枚举到 ✗\n");
        std::printf("  -> 注册数据有问题，检查 HKLM\\SOFTWARE\\Microsoft\\CTF\\TIP 下的条目。\n");
    }

    CoUninitialize();
    std::printf("\n按回车关闭...");
    std::fflush(stdout);
    (void)getchar();
    return found ? 0 : 1;
}