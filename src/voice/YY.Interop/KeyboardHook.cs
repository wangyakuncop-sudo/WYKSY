using System.Runtime.InteropServices;
using YY.Core.Diagnostics;

namespace YY.Interop;

/// <summary>
/// 最小键盘钩子：**只处理一个按键**（默认 ↑），其余一律放行。
///
/// ── 为什么需要（2026-12-02）────────────────────────
/// "长按说话"的触发键是方向键（2026-12-12 起为 ↑，此前是右方向键）。但方向键的主要用途就是**按住连续移动光标**：
/// 不拦截的话，按住说话 3 秒，光标会在文本框里一路移动几十次，插入位置就错了。
///
/// ── 做法：吞掉 + 短按补发 ────────────────────────
/// · 按下 → 吞掉（应用收不到），记录时间；
/// · 按住超过阈值（由调用方传入，YY.App 用 300 ms）→ 判定"在说话"，不补发；
/// · 阈值内就松开 → 判定"想移动光标" → 用 SendInput 补发一次，光标照常移动一格。
///
/// 这样**短按的原有习惯完全保留**，只有"按住不放"才被解释为说话。
///
/// ── 带修饰键时让行（2026-12-12）────────────────────
/// 按下时 Shift / Ctrl / Alt / Win 有任一按着 → 这一下**整段放行**（不吞、不补发、不算说话）：
/// Shift+↑ 是各处通用的"向上选字"，也是本机 Puck 的语音热键 —— 不能被这里截走。
///
/// ── 安全边界（非常清楚）──────────────────────────
/// · 钩子只装在本进程，只判断一个键，不做任何输入记录；
/// · 补发的事件带 <see cref="InjectedMarker"/> 标记，钩子见到就放行，不会自吞；
/// · 卸载 YY 即恢复原状，不碰任何系统设置。
/// </summary>
public sealed class KeyboardHook : IDisposable
{
    private const int WH_KEYBOARD_LL = 13;
    private const int WM_KEYDOWN = 0x0100;
    private const int WM_KEYUP = 0x0101;
    private const int WM_SYSKEYDOWN = 0x0104;
    private const int WM_SYSKEYUP = 0x0105;

    /// <summary>补发事件的标记（ASCII "YYAR" = 0x59594152）。钩子看到它就放行，避免自己吞自己。</summary>
    private static readonly IntPtr InjectedMarker = (IntPtr)0x59594152;

    private delegate IntPtr HookProc(int code, IntPtr wParam, IntPtr lParam);

    private HookProc? _proc;
    private IntPtr _hook;
    private int _virtualKey;
    private int _thresholdMs;
    private bool _disposed;

    /// <summary>是否处于"已按下"状态（跨线程访问）。</summary>
    private volatile bool _down;
    private volatile bool _longPress;

    /// <summary>
    /// 这次物理按下已被放行（按下时带着修饰键）。它的自动重复和抬起也必须一路放行：
    /// 只放行按下、却吞掉抬起，应用会以为方向键一直按着（光标自己一路跑）。
    /// </summary>
    private bool _passedDown;

    private long _downAt;
    private int _seen;

    /// <summary>按住超过阈值：判定为"开始说话"。</summary>
    public event Action? HoldStarted;

    /// <summary>长按结束（松开）。</summary>
    public event Action? HoldEnded;

    /// <summary>
    /// 按下（**无论**最终判定成"说话"还是"移动光标"）。
    /// 给上层一个"按下就开始采集"的机会 —— 阈值前那 300 ms 的话不再丢。
    /// </summary>
    public event Action? Pressed;

    /// <summary>松开（无论长短按）。短按不会触发 <see cref="HoldEnded"/>，但一定会触发这个。</summary>
    public event Action? Released;

    /// <summary>安装钩子。必须在有消息循环的线程上调用（WPF 主线程即可）。</summary>
    public bool Register(int virtualKey, int thresholdMs)
    {
        if (_disposed)
        {
            return false;
        }

        _virtualKey = virtualKey;
        _thresholdMs = Math.Max(80, thresholdMs);
        _proc = HookCallback;

        _hook = SetWindowsHookExW(WH_KEYBOARD_LL, _proc, GetModuleHandleW(null), 0);

        if (_hook == IntPtr.Zero)
        {
            Log.Warn("键盘钩子安装失败，错误码 " + Marshal.GetLastWin32Error());
            _proc = null;
            return false;
        }

        Log.Info("键盘钩子已安装：拦截 vk=0x" + virtualKey.ToString("X2")
                 + "（阈值 " + _thresholdMs + "ms，短按会补发）");
        return true;
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        HoldStarted = null;
        HoldEnded = null;
        Pressed = null;
        Released = null;

        if (_hook != IntPtr.Zero)
        {
            UnhookWindowsHookEx(_hook);
            _hook = IntPtr.Zero;
        }

        _proc = null;
    }

    private IntPtr HookCallback(int code, IntPtr wParam, IntPtr lParam)
    {
        if (code < 0 || _disposed)
        {
            return CallNextHookEx(_hook, code, wParam, lParam);
        }

        var info = Marshal.PtrToStructure<KBDLLHOOKSTRUCT>(lParam);

        // 我们自己补发的事件：直接放行，否则会无限自吞
        if (info.dwExtraInfo == InjectedMarker)
        {
            return CallNextHookEx(_hook, code, wParam, lParam);
        }

        if ((int)info.vkCode != _virtualKey)
        {
            return CallNextHookEx(_hook, code, wParam, lParam);
        }

        var message = (int)wParam;

        // 只在第一次捕获时记一行：钩子跑在键盘热路径上，回调里不能频繁写盘
        if (Interlocked.Increment(ref _seen) == 1)
        {
            Log.Info("键盘钩子：已捕获触发键 vk=0x" + info.vkCode.ToString("X2"));
        }

        if (message is WM_KEYDOWN or WM_SYSKEYDOWN)
        {
            if (!_down && _passedDown)
            {
                // 这一下按下开头就放行了：后续的自动重复同样放行
                return CallNextHookEx(_hook, code, wParam, lParam);
            }

            if (!_down && IsModifierHeld())
            {
                // Shift+↑ / Ctrl+↑ … 是别的程序的快捷键或选字，不是"说话"
                _passedDown = true;
                return CallNextHookEx(_hook, code, wParam, lParam);
            }

            if (!_down)
            {
                _down = true;
                _longPress = false;
                _downAt = Environment.TickCount64;

                // 先通知"按下了"（上层据此提前开始采集），再排阈值判定
                Raise(Pressed, "按下");
                ScheduleThresholdCheck();
            }

            return (IntPtr)1;   // 吞掉，应用收不到
        }

        if (message is WM_KEYUP or WM_SYSKEYUP)
        {
            if (!_down)
            {
                // 这一下按下不是我们吞的（带修饰键被放行的那种）：抬起同样放行
                _passedDown = false;
                return CallNextHookEx(_hook, code, wParam, lParam);
            }

            _down = false;

            if (_longPress)
            {
                _longPress = false;

                // 长按结束：通知上层收尾，**不补发**
                try
                {
                    HoldEnded?.Invoke();
                }
                catch (Exception ex)
                {
                    Log.Warn("长按结束回调异常 " + ex.GetType().Name);
                }

                Raise(Released, "松开");
                return (IntPtr)1;
            }

            var held = Environment.TickCount64 - _downAt;

            if (held < _thresholdMs)
            {
                // 短按：用户想移动光标 → 补发一次（带标记，钩子会放行）
                ReplayKey();
            }

            // 短按也必须通知松开：上层要用它把预采集的音频丢弃（否则采集会一直开着）
            Raise(Released, "松开");
            return (IntPtr)1;
        }

        return CallNextHookEx(_hook, code, wParam, lParam);
    }

    /// <summary>阈值一到就检查：还按着 → 判定为"在说话"。</summary>
    private void ScheduleThresholdCheck()
    {
        var started = Environment.TickCount64;
        var threshold = _thresholdMs;
        var vk = _virtualKey;

        ThreadPool.QueueUserWorkItem(_ =>
        {
            Thread.Sleep(threshold + 5);

            if (_disposed || !_down || _longPress)
            {
                return;
            }

            // 期间没有松开 → 长按
            _longPress = true;

            try
            {
                HoldStarted?.Invoke();
            }
            catch (Exception ex)
            {
                Log.Warn("长按开始回调异常 " + ex.GetType().Name);
            }
        });
    }

    /// <summary>安全地触发上层回调：钩子跑在键盘热路径上，绝不能让异常冒出去。</summary>
    private static void Raise(Action? handler, string what)
    {
        if (handler is null)
        {
            return;
        }

        try
        {
            handler();
        }
        catch (Exception ex)
        {
            Log.Warn(what + "回调异常 " + ex.GetType().Name);
        }
    }

    /// <summary>补发一次该按键（down + up），让短按的原始行为照常发生。</summary>
    private void ReplayKey()
    {
        const uint KEYEVENTF_KEYUP = 0x0002;
        const uint KEYEVENTF_EXTENDEDKEY = 0x0001;

        var scan = (ushort)MapVirtualKeyW((uint)_virtualKey, 0);
        var extended = IsExtendedKey(_virtualKey) ? KEYEVENTF_EXTENDEDKEY : 0u;

        var inputs = new INPUT[2];

        inputs[0].type = 1;
        inputs[0].ki.wVk = (ushort)_virtualKey;
        inputs[0].ki.wScan = scan;
        inputs[0].ki.dwFlags = extended;
        inputs[0].ki.dwExtraInfo = InjectedMarker;

        inputs[1].type = 1;
        inputs[1].ki.wVk = (ushort)_virtualKey;
        inputs[1].ki.wScan = scan;
        inputs[1].ki.dwFlags = extended | KEYEVENTF_KEYUP;
        inputs[1].ki.dwExtraInfo = InjectedMarker;

        SendInput(2, inputs, (uint)Marshal.SizeOf<INPUT>());
    }

    /// <summary>此刻是否有 Shift / Ctrl / Alt / Win 按着（左右不分）。</summary>
    private static bool IsModifierHeld()
        => KeyState.IsDown(0x10) || KeyState.IsDown(0x11) || KeyState.IsDown(0x12)
           || KeyState.IsDown(0x5B) || KeyState.IsDown(0x5C);

    private static bool IsExtendedKey(int vk) => vk is 0x25 or 0x26 or 0x27 or 0x28  // 方向键
        or 0x21 or 0x22 or 0x23 or 0x24 or 0x2D or 0x2E                            // PgUp/PgDn/Ins/Del
        or 0x5B or 0x5C;                                                           // Win

    [StructLayout(LayoutKind.Sequential)]
    private struct KBDLLHOOKSTRUCT
    {
        public uint vkCode;
        public uint scanCode;
        public uint flags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct KEYBDINPUT
    {
        public ushort wVk;
        public ushort wScan;
        public uint dwFlags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Explicit, Size = 40)]
    private struct INPUT
    {
        [FieldOffset(0)] public uint type;
        [FieldOffset(8)] public KEYBDINPUT ki;
    }

    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr SetWindowsHookExW(int idHook, HookProc callback, IntPtr module, uint threadId);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool UnhookWindowsHookEx(IntPtr hook);

    [DllImport("user32.dll")]
    private static extern IntPtr CallNextHookEx(IntPtr hook, int code, IntPtr wParam, IntPtr lParam);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr GetModuleHandleW(string? name);

    [DllImport("user32.dll")]
    private static extern uint MapVirtualKeyW(uint code, uint mapType);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint SendInput(uint count, INPUT[] inputs, uint size);
}
