// LoadLibrary 诊断：把 DLL 加载失败的具体原因挖出来。
//
// 「不可用的输入法」= ctfmon 加载 DLL 或创建 COM 对象失败。LoadLibrary 失败时
// GetLastError 往往只有 ERROR_MOD_NOT_FOUND (126)，看不出缺哪个依赖。
// 这里逐条查：依赖是否存在、位数是否匹配、导出是否齐全。
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

static void print_err(const char * what, DWORD e) {
    char buf[512] = {0};
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, buf,
                   sizeof(buf), nullptr);
    // 去掉末尾换行
    for (int i = static_cast<int>(std::string(buf).size()) - 1; i >= 0; i--) {
        if (buf[i] == '\r' || buf[i] == '\n') buf[i] = 0;
        else break;
    }
    std::printf("  %s: %lu (%s)\n", what, e, buf);
}

int main(int argc, char ** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::printf("=== DLL 加载诊断 ===\n\n");

    if (argc < 2) {
        std::printf("用法: mo_diag_load <mo_ime_vNN.dll 的路径>\n");
        return 2;
    }
    std::string path = argv[1];
    std::printf("目标: %s\n", path.c_str());

    // 1. 文件存在与大小
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &fad)) {
        print_err("GetFileAttributesEx 失败", GetLastError());
        std::printf("\n按回车关闭...");
        (void)getchar();
        return 1;
    }
    const ULONGLONG size = (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    std::printf("  [1] 文件存在, %llu 字节\n", size);

    // 2. PE 位数
    HANDLE hf = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (hf == INVALID_HANDLE_VALUE) {
        print_err("CreateFile 失败", GetLastError());
        std::printf("\n按回车关闭...");
        (void)getchar();
        return 1;
    }
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS nt{};
    DWORD rd = 0;
    ReadFile(hf, &dos, sizeof(dos), &rd, nullptr);
    if (dos.e_magic == IMAGE_DOS_SIGNATURE) {
        SetFilePointer(hf, dos.e_lfanew, nullptr, FILE_BEGIN);
        ReadFile(hf, &nt, sizeof(nt), &rd, nullptr);
        const WORD machine = nt.FileHeader.Machine;
        std::printf("  [2] PE machine = 0x%04X (%s)\n", machine,
                    machine == IMAGE_FILE_MACHINE_AMD64 ? "x64"
                    : machine == IMAGE_FILE_MACHINE_I386 ? "x86"
                                                        : "其他");
    }
    CloseHandle(hf);

    // 3. LoadLibrary（关键）
    std::printf("\n  [3] LoadLibrary...\n");
    SetLastError(0);
    HMODULE h = LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) {
        const DWORD e = GetLastError();
        print_err("  LoadLibrary 失败", e);
        if (e == 126) {
            std::printf("  -> ERROR_MOD_NOT_FOUND：缺依赖 DLL。用 dumpbin /dependents 逐个核对。\n");
        } else if (e == 193) {
            std::printf("  -> ERROR_BAD_EXE_FORMAT：位数不匹配（32/64 混了）。\n");
        } else if (e == 1114) {
            std::printf("  -> ERROR_DLL_INIT_FAILED：DllMain 返回了 FALSE。\n");
        }
        std::printf("\n按回车关闭...");
        (void)getchar();
        return 1;
    }
    std::printf("  [3] LoadLibrary 成功, HMODULE=%p\n", reinterpret_cast<void *>(h));

    // 4. 导出函数
    std::printf("\n  [4] 导出检查\n");
    const char * exports[] = {"DllGetClassObject", "DllCanUnloadNow", "DllRegisterServer",
                              "DllUnregisterServer"};
    for (const char * n : exports) {
        const bool ok = GetProcAddress(h, n) != nullptr;
        std::printf("      %-22s %s\n", n, ok ? "OK" : "缺失");
    }

    // 5. 真建 COM 对象（模拟 ctfmon 做的事）
    std::printf("\n  [5] CoCreateInstance（模拟 ctfmon）\n");
    typedef HRESULT(STDAPICALLTYPE * PFN_GetClassObject)(REFCLSID, REFIID, void **);
    auto get_co = reinterpret_cast<PFN_GetClassObject>(GetProcAddress(h, "DllGetClassObject"));
    CLSID clsid{};
    CLSIDFromString(L"{B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}", &clsid);
    IID iid_factory{};
    CLSIDFromString(L"{00000001-0000-0000-C000-000000000046}", &iid_factory);

    // 用系统 CoCreateInstance 走真实路径（需要 CLSID 已在注册表里）
    IUnknown * obj = nullptr;
    const HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_IUnknown,
                                        reinterpret_cast<void **>(&obj));
    std::printf("      CoCreateInstance: 0x%08lX %s\n", static_cast<unsigned long>(hr),
                SUCCEEDED(hr) ? "OK" : "FAIL");
    if (SUCCEEDED(hr) && obj) obj->Release();

    FreeLibrary(h);
    std::printf("\n按回车关闭...");
    std::fflush(stdout);
    (void)getchar();
    return 0;
}