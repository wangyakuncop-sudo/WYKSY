// 模拟打字：往目标窗口发按键，用来验证输入法的 OnKeyDown 是否被触发。
//
// 为什么需要：之前每一轮都要人工开记事本、手动打拼音、再回报结果，
// 一个来回几分钟，而且「打了但日志没记」和「根本没打进去」分不清。
// 用 SendInput 能确定地把按键投递到前台窗口，日志里有没有 OnKeyDown
// 就能直接对应「sink 是否收键」，不掺杂人为操作。
//
// 注意：SendInput 走的是系统输入队列，和真实键盘事件等价，TSF 会正常
// 走 TestKeyDown / KeyDown 的派发流程。
#include <windows.h>

#include <cstdio>

namespace {

void send_key(WORD vk, bool down) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
    Sleep(30);
}

void type_char(char c) {
    if (c >= 'a' && c <= 'z') {
        const WORD vk = static_cast<WORD>(toupper(c));
        send_key(vk, true);
        send_key(vk, false);
    } else if (c == ' ') {
        send_key(VK_SPACE, true);
        send_key(VK_SPACE, false);
    }
}

}  // namespace

int main(int argc, char ** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char * text = (argc >= 2) ? argv[1] : "nihao";

    HWND fg = GetForegroundWindow();
    if (!fg) {
        std::printf("no foreground window\n");
        return 1;
    }
    wchar_t title[512] = {0};
    GetWindowTextW(fg, title, 511);
    std::printf("sending '%s' to foreground: %ls\n", text, title);

    for (const char * p = text; *p; ++p) type_char(*p);

    std::printf("done\n");
    return 0;
}