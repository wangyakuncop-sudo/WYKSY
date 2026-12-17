// 光标探针：验证 GetGUIThreadInfo 在多种窗口查找方式下的差异。
//
// 为什么需要这个：主路径用 GetForegroundWindow() 拿窗口，但输入法的
// 目标窗口不一定等于前台窗口（候选窗、终端、悬浮窗都可能当前台）。
// 需要对比「前台窗口」和「按 exe 名找的窗口」读到的 rcCaret 是否一致。
#include <windows.h>

#include <cstdio>

namespace {

void dump(const wchar_t * tag, HWND hwnd) {
    if (!hwnd) {
        std::printf("[%ls] hwnd=null\n", tag);
        return;
    }
    DWORD tid = GetWindowThreadProcessId(hwnd, nullptr);
    GUITHREADINFO gti{};
    gti.cbSize = sizeof(GUITHREADINFO);
    if (!GetGUIThreadInfo(tid, &gti)) {
        std::printf("[%ls] GetGUIThreadInfo FAILED err=%lu\n", tag,
                    static_cast<unsigned long>(GetLastError()));
        return;
    }
    std::printf("[%ls] tid=%lu hwndCaret=%p rcCaret=(%ld,%ld)-(%ld,%ld)\n", tag,
                static_cast<unsigned long>(tid), static_cast<void *>(gti.hwndCaret),
                gti.rcCaret.left, gti.rcCaret.top, gti.rcCaret.right, gti.rcCaret.bottom);
    if (gti.hwndCaret) {
        POINT pt{gti.rcCaret.left, gti.rcCaret.bottom};
        if (ClientToScreen(gti.hwndCaret, &pt))
            std::printf("  screen=(%ld,%ld)\n", pt.x, pt.y);
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== caret probe v2 ===\n");

    dump(L"foreground", GetForegroundWindow());
    dump(L"focus", GetFocus());

    // 当前线程（本进程）的 GUI 线程信息 —— 全 0 说明这条不可用
    GUITHREADINFO gti{};
    gti.cbSize = sizeof(GUITHREADINFO);
    if (GetGUIThreadInfo(0, &gti))
        std::printf("[self] hwndCaret=%p\n", static_cast<void *>(gti.hwndCaret));
    return 0;
}