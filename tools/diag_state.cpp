// 输入法状态诊断：查 compartment 值、前台 CLSID、DLL 加载情况。
// 不需要重装，直接读系统当前状态。
#include <windows.h>
#include <msctf.h>

#include <tlhelp32.h>

#include <cstdio>
#include <string>

#pragma comment(lib, "ole32.lib")

static std::wstring clsid_str(REFCLSID c) {
    wchar_t buf[64] = {0};
    StringFromGUID2(c, buf, 64);
    return buf;
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    std::printf("=== 输入法状态诊断 ===\n\n");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    CLSID ours{};
    CLSIDFromString(L"{B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}", &ours);

    ITfThreadMgr * tm = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_ITfThreadMgr, reinterpret_cast<void **>(&tm));
    std::printf("[1] CoCreateInstance(ThreadMgr): 0x%08lX\n", static_cast<unsigned long>(hr));
    if (FAILED(hr) || !tm) {
        std::printf("  拿不到 ThreadMgr\n");
        goto end;
    }

    // 前台文档
    {
        ITfDocumentMgr * dm = nullptr;
        const HRESULT h = tm->GetFocus(&dm);
        std::printf("[2] GetFocus: 0x%08lX  dm=%p\n", static_cast<unsigned long>(h),
                    reinterpret_cast<void *>(dm));
        if (SUCCEEDED(h) && dm) {
            // 看该文档的顶部 context 归属哪个输入法
            ITfContext * ctx = nullptr;
            if (SUCCEEDED(dm->GetTop(&ctx)) && ctx) {
                std::printf("    有 top context\n");
                ctx->Release();
            }
            dm->Release();
        }
    }

    // 前台输入法 CLSID（ITfInputProcessorProfiles）
    {
        ITfInputProcessorProfiles * ipp = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_ITfInputProcessorProfiles,
                                       reinterpret_cast<void **>(&ipp))) && ipp) {
            LANGID lang = 0;
            CLSID fg{};
            const HRESULT h = ipp->GetCurrentLanguage(&lang);
            std::printf("[2b] GetCurrentLanguage: 0x%08lX langid=0x%04X\n",
                        static_cast<unsigned long>(h), lang);
            ipp->Release();
            (void)fg;
        }
    }

    // OPENCLOSE compartment
    {
        ITfCompartmentMgr * cm = nullptr;
        if (SUCCEEDED(tm->QueryInterface(IID_ITfCompartmentMgr, reinterpret_cast<void **>(&cm))) && cm) {
            ITfCompartment * comp = nullptr;
            const HRESULT h = cm->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &comp);
            std::printf("[3] GetCompartment(OPENCLOSE): 0x%08lX\n", static_cast<unsigned long>(h));
            if (SUCCEEDED(h) && comp) {
                VARIANT v{};
                VariantInit(&v);
                const HRESULT h2 = comp->GetValue(&v);
                std::printf("    GetValue: 0x%08lX  vt=%d value=%ld\n", static_cast<unsigned long>(h2),
                            v.vt, (v.vt == VT_I4) ? v.lVal : -999L);
                VariantClear(&v);
                comp->Release();
            }
            cm->Release();
        }
    }

    // 输入法开关状态（另一个 compartment）
    {
        ITfCompartmentMgr * cm = nullptr;
        if (SUCCEEDED(tm->QueryInterface(IID_ITfCompartmentMgr, reinterpret_cast<void **>(&cm))) && cm) {
            const GUID * guids[] = {&GUID_COMPARTMENT_KEYBOARD_DISABLED,
                                    &GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION};
            const char * names[] = {"KEYBOARD_DISABLED", "INPUTMODE_CONVERSION"};
            for (int i = 0; i < 2; i++) {
                ITfCompartment * comp = nullptr;
                if (SUCCEEDED(cm->GetCompartment(*guids[i], &comp)) && comp) {
                    VARIANT v{};
                    VariantInit(&v);
                    comp->GetValue(&v);
                    std::printf("[4-%d] %s = %ld\n", i + 1, names[i], (v.vt == VT_I4) ? v.lVal : -999L);
                    VariantClear(&v);
                    comp->Release();
                }
            }
            cm->Release();
        }
    }

    // 谁加载了我们的 DLL（用 Toolhelp 枚举模块，不依赖 psapi）
    {
        std::printf("\n[5] 加载了 mo_ime*.dll 的进程:\n");
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            bool any = false;
            if (Process32FirstW(snap, &pe)) {
                do {
                    HANDLE ms = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                                         pe.th32ProcessID);
                    if (ms == INVALID_HANDLE_VALUE) continue;
                    MODULEENTRY32W me{};
                    me.dwSize = sizeof(me);
                    if (Module32FirstW(ms, &me)) {
                        do {
                            if (wcsstr(me.szModule, L"mo_ime")) {
                                std::printf("    %ls (pid %lu) <- %ls\n", pe.szExeFile,
                                            pe.th32ProcessID, me.szModule);
                                any = true;
                            }
                        } while (Module32NextW(ms, &me));
                    }
                    CloseHandle(ms);
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
            if (!any) std::printf("    (无)\n");
        }
    }

end:
    if (tm) tm->Release();
    CoUninitialize();
    std::printf("\n按回车关闭...");
    std::fflush(stdout);
    (void)getchar();
    return 0;
}