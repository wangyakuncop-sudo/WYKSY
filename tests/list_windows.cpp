// 列出所有可见顶层窗口的标题与进程，帮探针定位目标窗口。
//
// 中文标题用宽字符直接打印，避免命令行参数传中文的编码问题（cmd 传参是
// ANSI 代码页，UTF-8 会被吞成空串 —— 实测 `probe_caret 记事本` 拿到空参数）。
#include <windows.h>

#include <cstdio>

BOOL CALLBACK enum_proc(HWND hwnd, LPARAM) {
    if (!IsWindowVisible(hwnd)) return TRUE;
    wchar_t title[512] = {0};
    GetWindowTextW(hwnd, title, 511);
    if (!title[0]) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    wchar_t proc[256] = {0};
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h) {
        DWORD n = 255;
        QueryFullProcessImageNameW(h, 0, proc, &n);
        CloseHandle(h);
    }
    const wchar_t * base = wcsrchr(proc, L'\\');
    base = base ? base + 1 : proc;

    std::printf("hwnd=%p pid=%-6lu %-24ls | %ls\n", static_cast<void *>(hwnd),
                static_cast<unsigned long>(pid), base, title);
    return TRUE;
}

int wmain() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetConsoleOutputCP(CP_UTF8);
    std::printf("=== visible top-level windows ===\n");
    EnumWindows(enum_proc, 0);
    return 0;
}