"""独立的低级键盘钩子探针。

用途：判断「YY 收不到按键」是 YY 的问题，还是这台机器上
低级键盘钩子整体失效。

做法：装一个和 YY 完全一样的 WH_KEYBOARD_LL 钩子，
只关心 ↑ 键，捕获到就打印。跑 20 秒。

如果这里也什么都没打印，说明有别的程序在钩子链里
抢先消费了按键（或者安全软件拦了钩子）—— 那就不是 YY 能修的问题。
"""

import ctypes
import ctypes.wintypes as wt
import threading
import time

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32

kernel32.GetModuleHandleW.restype = ctypes.c_void_p
kernel32.GetCurrentThreadId.restype = wt.DWORD

WH_KEYBOARD_LL = 13
WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
WM_SYSKEYDOWN = 0x0104
WM_SYSKEYUP = 0x0105
VK_UP = 0x26

HOOKPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, ctypes.c_int,
                              wt.WPARAM, wt.LPARAM)

# 🔴 必须显式声明返回类型。
#
# ctypes 默认把返回值当 C int（32 位），而 GetModuleHandleW 返回的是
# 64 位句柄 —— 不声明就会被截断成负数（实测拿到 -712835072），
# 传给 SetWindowsHookExW 就是无效句柄，报 ERROR_MOD_NOT_FOUND(126)。
kernel32.GetModuleHandleW.restype = ctypes.c_void_p
kernel32.GetCurrentThreadId.restype = wt.DWORD
user32.SetWindowsHookExW.restype = ctypes.c_void_p
user32.SetWindowsHookExW.argtypes = [ctypes.c_int, HOOKPROC,
                                     ctypes.c_void_p, wt.DWORD]
user32.CallNextHookEx.restype = ctypes.c_ssize_t
user32.CallNextHookEx.argtypes = [ctypes.c_void_p, ctypes.c_int,
                                  wt.WPARAM, wt.LPARAM]
user32.UnhookWindowsHookEx.argtypes = [ctypes.c_void_p]


class KEYBDINPUT(ctypes.Structure):
    _fields_ = [("wVk", wt.WORD), ("wScan", wt.WORD), ("dwFlags", wt.DWORD),
                ("time", wt.DWORD), ("dwExtraInfo", ctypes.c_size_t)]


class INPUT(ctypes.Structure):
    class _U(ctypes.Union):
        _fields_ = [("ki", KEYBDINPUT)]
    _anonymous_ = ("u",)
    _fields_ = [("type", wt.DWORD), ("u", _U)]


class KBDLLHOOKSTRUCT(ctypes.Structure):
    _fields_ = [
        ("vkCode", wt.DWORD),
        ("scanCode", wt.DWORD),
        ("flags", wt.DWORD),
        ("time", wt.DWORD),
        ("dwExtraInfo", ctypes.c_size_t),
    ]


hits = []


def callback(code, wparam, lparam):
    if code >= 0:
        kb = ctypes.cast(lparam, ctypes.POINTER(KBDLLHOOKSTRUCT)).contents
        if kb.vkCode == VK_UP and wparam in (WM_KEYDOWN, WM_SYSKEYDOWN, WM_KEYUP, WM_SYSKEYUP):
            hits.append((wparam, kb.vkCode, kb.flags))
            kind = "按下" if wparam in (WM_KEYDOWN, WM_SYSKEYDOWN) else "松开"
            print("  捕获 ↑ %s flags=0x%X" % (kind, kb.flags), flush=True)
    return user32.CallNextHookEx(None, code, wparam, lparam)


def main():
    cb = HOOKPROC(callback)
    hmod = kernel32.GetModuleHandleW(None)
    hook = user32.SetWindowsHookExW(WH_KEYBOARD_LL, cb, hmod, 0)
    if not hook:
        print("钩子安装失败，错误码 %d" % kernel32.GetLastError())
        return 1

    print("钩子已安装。请在记事本里长按 ↑ 说话，监听 30 秒...", flush=True)

    # 自检：自己发一个 ↑，确认钩子机制本身是通的。
    # 如果连这个都收不到，说明钩子根本没工作（不是按键没到）。
    def self_test():
        time.sleep(1.0)
        print("  [自检] 模拟发送一个 ↑ ...", flush=True)
        inp = INPUT(type=1)
        inp.ki.wVk = VK_UP
        user32.SendInput(1, ctypes.byref(inp), ctypes.sizeof(inp))
        time.sleep(0.05)
        inp2 = INPUT(type=1)
        inp2.ki.wVk = VK_UP
        inp2.ki.dwFlags = 0x0002
        user32.SendInput(1, ctypes.byref(inp2), ctypes.sizeof(inp2))

    threading.Thread(target=self_test, daemon=True).start()

    # 低级钩子要求安装它的线程跑消息循环，否则回调永不触发。
    # 用 PeekMessage 泵消息 —— 这正是 YY 里 WPF Dispatcher 做的事。
    # 🔴 必须用阻塞的 GetMessage，不能用 PeekMessage + sleep。
    #
    # 低级键盘钩子的回调是系统**在安装钩子的线程上**调用的，靠往该线程
    # 的消息队列投递。PeekMessage 只在队列有消息时取，取不到就 sleep ——
    # 而钩子调用正需要在「没有普通消息」的时候发生。实测那样写连自己
    # SendInput 出去的键都收不到，看起来像钩子坏了，其实只是消息泵不对。
    #
    # 用 GetMessage 阻塞等待，钩子回调才会被调用。
    # 30 秒后由自检线程投递一个 WM_QUIT 结束循环（简单可靠）。
    msg = wt.MSG()

    def stopper():
        time.sleep(30)
        user32.PostThreadMessageW(kernel32.GetCurrentThreadId(), 0x0012, 0, 0)  # WM_QUIT

    threading.Thread(target=stopper, daemon=True).start()

    while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
        user32.TranslateMessage(ctypes.byref(msg))
        user32.DispatchMessageW(ctypes.byref(msg))

    user32.UnhookWindowsHookEx(hook)

    print("")
    if hits:
        print("结果：捕获 %d 次 ↑ 事件 —— 钩子在这台机器上工作正常" % len(hits))
        return 0
    print("结果：0 次 —— 低级键盘钩子收不到 ↑，问题不在 YY")
    return 2


if __name__ == "__main__":
    raise SystemExit(main())