// 光标探针：验证 GetGUIThreadInfo 能读到目标窗口的光标矩形。
//
// 不用命令行传中文（cmd 传参是 ANSI 代码页，UTF-8 中文会被吞成空串，
// 实测 `probe_caret 记事本` 拿到的参数是空的）。
//
// 用法：
//   mo_probe_caret            探测前台窗口
//   mo_probe_caret -e exe名   在所有可见窗口里找进程名匹配的，逐个探测
#include <windows.h>

#include <cstdio>
#include <cstring>

namespace {

void probe_hwnd(HWND hwnd, const wchar_t * title, const wchar_t * exe) {
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(hwnd, &pid);

    GUITHREADINFO gti{};
    gti.cbSize = sizeof(GUITHREADINFO);
    if (!GetGUIThreadInfo(tid, &gti)) {
        std::printf("[%ls] tid=%lu GetGUIThreadInfo FAILED err=%lu\n", exe,
                    static_cast<unsigned long>(tid), static_cast<unsigned long>(GetLastError()));
        return;
    }

    std::printf("[%ls pid=%lu] hwnd=%p title=%ls\n", exe, static_cast<unsigned long>(pid),
                static_cast<void *>(hwnd), title);
    std::printf("  hwndCaret=%p rcCaret=(%ld,%ld)-(%ld,%ld) w=%ld h=%ld\n",
                static_cast<void *>(gti.hwndCaret), gti.rcCaret.left, gti.rcCaret.top,
                gti.rcCaret.right, gti.rcCaret.bottom,
                gti.rcCaret.right - gti.rcCaret.left, gti.rcCaret.bottom - gti.rcCaret.top);

    if (!gti.hwndCaret) {
        std::printf("  RESULT: no caret (fallback path)\n");
        return;
    }

    POINT pt{gti.rcCaret.left, gti.rcCaret.bottom};
    if (!ClientToScreen(gti.hwndCaret, &pt)) {
        std::printf("  ClientToScreen FAILED err=%lu\n",
                    static_cast<unsigned long>(GetLastError()));
        return;
    }
    std::printf("  screen pt = (%ld,%ld)\n", pt.x, pt.y);

    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi) &&
        (pt.x < mi.rcWork.left || pt.x >= mi.rcWork.right || pt.y < mi.rcWork.top ||
         pt.y >= mi.rcWork.bottom)) {
        std::printf("  WARN: outside work area (%ld,%ld)-(%ld,%ld)\n", mi.rcWork.left, mi.rcWork.top,
                    mi.rcWork.right, mi.rcWork.bottom);
    } else {
        std::printf("  RESULT: inside work area -> usable\n");
    }
}

struct Ctx {
    const wchar_t * exe_needle;
    int found = 0;
};

BOOL CALLBACK enum_proc(HWND hwnd, LPARAM lp) {
    auto * c = reinterpret_cast<Ctx *>(lp);
    if (!IsWindowVisible(hwnd)) return TRUE;

    wchar_t title[512] = {0};
    GetWindowTextW(hwnd, title, 511);
    if (!title[0]) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    wchar_t proc[512] = {0};
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return TRUE;
    DWORD n = 511;
    QueryFullProcessImageNameW(h, 0, proc, &n);
    CloseHandle(h);
    const wchar_t * base = wcsrchr(proc, L'\\');
    base = base ? base + 1 : proc;
    if (!wcsstr(base, c->exe_needle)) return TRUE;

    c->found++;
    probe_hwnd(hwnd, title, base);
    return TRUE;
}

}  // namespace

int main(int argc, char ** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== caret probe ===\n");

    if (argc >= 3 && std::strcmp(argv[1], "-e") == 0) {
        wchar_t needle[256] = {0};
        MultiByteToWideChar(CP_ACP, 0, argv[2], -1, needle, 255);
        Ctx c{needle};
        std::printf("searching exe containing: %ls\n", needle);
        EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&c));
        std::printf("\nmatched %d\n", c.found);
        return c.found ? 0 : 2;
    }

    HWND hwnd = GetForegroundWindow();
    if (!hwnd) {
        std::printf("no foreground window\n");
        return 1;
    }
    wchar_t title[512] = {0};
    GetWindowTextW(hwnd, title, 511);
    probe_hwnd(hwnd, title, L"foreground");
    return 0;
}