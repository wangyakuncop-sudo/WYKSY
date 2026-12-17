using System.Runtime.InteropServices;

namespace YY.Interop;

/// <summary>
/// 按键按下状态查询。
///
/// ── 为什么需要它 ──────────────────────────────
/// <c>RegisterHotKey</c> 只在**按下**时给一次 WM_HOTKEY，**没有松开事件**。
/// 「按住说话」必须知道什么时候松手，否则只能做成"再按一次停止"。
/// 这里的做法是：按下后开录 + 每 30 ms 轮询一次按键状态，松开即结束。
/// 相比低层键盘钩子（WH_KEYBOARD_LL），轮询不会被杀软盯上，代价是 0–30 ms 的松手延迟。
/// </summary>
public static class KeyState
{
    private const int VK_SHIFT = 0x10;
    private const int VK_CONTROL = 0x11;
    private const int VK_MENU = 0x12;
    private const int VK_LWIN = 0x5B;
    private const int VK_RWIN = 0x5C;

    [DllImport("user32.dll")]
    private static extern short GetAsyncKeyState(int vKey);

    /// <summary>某个虚拟键当前是否处于按下状态。</summary>
    public static bool IsDown(int virtualKey) => (GetAsyncKeyState(virtualKey) & 0x8000) != 0;

    /// <summary>
    /// 该组合是否仍然"按着"。判据：主键按着 **且** 声明的修饰键都按着。
    /// 只看主键就够用了 —— 用户松开 Ctrl 但还按着空格的情况极少，且此时结束录音也无害。
    /// </summary>
    public static bool IsComboDown(uint modifiers, int virtualKey)
    {
        if (!IsDown(virtualKey))
        {
            return false;
        }

        if ((modifiers & 0x0002) != 0 && !IsDown(VK_CONTROL))
        {
            return false;
        }

        if ((modifiers & 0x0001) != 0 && !IsDown(VK_MENU))
        {
            return false;
        }

        if ((modifiers & 0x0004) != 0 && !IsDown(VK_SHIFT))
        {
            return false;
        }

        if ((modifiers & 0x0008) != 0 && !IsDown(VK_LWIN) && !IsDown(VK_RWIN))
        {
            return false;
        }

        return true;
    }
}
