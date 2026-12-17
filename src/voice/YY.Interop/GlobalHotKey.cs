using System.Runtime.InteropServices;

namespace YY.Interop;

/// <summary>
/// 全局热键。用 <c>RegisterHotKey</c> + 隐藏消息窗口接收 <c>WM_HOTKEY</c>。
///
/// ── 为什么需要（源工程没有）──────────────────────────
/// 鸿蒙上靠「常驻悬浮球」做快速入口，没有全局热键的概念。
/// 桌面端用户更习惯键盘：截屏识图这类高频动作，按一下比找球快得多。
/// 所以这是**新增能力**，不是移植项。
///
/// ── 实现要点 ────────────────────────────────────────
/// · 必须有一个真实 HWND 收消息 —— 用 message-only 窗口（HWND_MESSAGE）。
/// · 注册失败通常是热键被别的程序占了，必须能降级到备选组合，
///   不能静默失效（用户会以为程序坏了）。
/// </summary>
public sealed class GlobalHotKey : IDisposable
{
    /// <summary>
    /// 热键消息窗口的类名。
    ///
    /// ⚠️ **不能用 HWND_MESSAGE（message-only 窗口）**。
    /// `WM_HOTKEY` 是投递给**注册线程**的消息，但 WPF 的 Dispatcher
    /// 只会派发它自己创建的 HwndSource 的消息。message-only 窗口虽然在同线程，
    /// 却不在派发链里 —— 消息进队列但永远不会送到我们的窗口过程，
    /// 表现为「注册成功、按下没反应」（实测确认：外部再注册同组合会失败，
    /// 证明占住了，但按键无响应）。
    ///
    /// 改为创建**普通隐藏窗口**（WS_POPUP 但不带 WS_VISIBLE）。
    /// </summary>
    private const string ClassName = "YY.HotKey.Class";


    private static bool _classRegistered;
    private static Native.WndProcDelegate? _wndProcKeepAlive;
    private static IntPtr _classNamePtr;
    private static readonly Dictionary<IntPtr, GlobalHotKey> Instances = new();

    private IntPtr _hwnd;
    private int _id;
    private bool _registered;
    private bool _disposed;

    /// <summary>热键触发（在窗口过程线程上，调用方需自行投递到 UI 线程）。</summary>
    public event Action? Pressed;

    /// <summary>实际注册成功的组合（可能与请求的不同 —— 冲突时降级）。</summary>
    public string RegisteredCombo { get; private set; } = string.Empty;

    /// <summary>
    /// 注册热键。失败时自动尝试备选组合。
    /// </summary>
    /// <param name="modifiers">修饰键（MOD_CONTROL / MOD_ALT / MOD_SHIFT / MOD_WIN）。</param>
    /// <param name="virtualKey">虚拟键码。</param>
    /// <param name="fallbacks">冲突时的备选（修饰键 + 键码）。</param>
    public bool Register(uint modifiers, uint virtualKey,
        params (uint Modifiers, uint Key)[] fallbacks)
    {
        EnsureClass();
        EnsureWindow();

        if (TryRegister(modifiers, virtualKey))
        {
            RegisteredCombo = Describe(modifiers, virtualKey);
            return true;
        }

        foreach (var (mods, key) in fallbacks)
        {
            if (TryRegister(mods, key))
            {
                RegisteredCombo = Describe(mods, key);
                YY.Core.Diagnostics.Log.Warn(
                    "热键 " + Describe(modifiers, virtualKey) + " 被占用，降级为 " + RegisteredCombo);
                return true;
            }
        }

        YY.Core.Diagnostics.Log.Error(
            "热键注册失败（试过 " + (1 + fallbacks.Length) + " 个组合）");
        return false;
    }

    private bool TryRegister(uint modifiers, uint key)
    {
        _id = unchecked(++_counter);

        // MOD_NOREPEAT = 0x4000：按住不放只触发一次。
        // 不加的话长按会产生几十次事件，截屏会连开一堆窗口。
        if (Native.RegisterHotKey(_hwnd, _id, modifiers | 0x4000, key))
        {
            _registered = true;
            Instances[_hwnd] = this;
            return true;
        }

        return false;
    }

    private static int _counter = 1000;

    /// <summary>
    /// 虚拟键 → 可读名字。数字/字母直接转字符，其余用名字。
    /// 不做这一步的话空格键（0x20）会被描述成一个空格，
    /// 于是 "Ctrl+Alt+Space" 与 "Ctrl+Alt+ " 对不上，日志里会误报"热键降级"。
    /// </summary>
    private static string KeyName(uint key) => key switch
    {
        0x20 => "Space",
        0x0D => "Enter",
        0x09 => "Tab",
        >= 0x70 and <= 0x87 => "F" + (key - 0x70 + 1),
        >= 0x30 and <= 0x5A => ((char)key).ToString(),
        _ => "VK" + key.ToString("X2"),
    };

    private static string Describe(uint modifiers, uint key)
    {
        var parts = new List<string>();
        if ((modifiers & 0x0002) != 0) parts.Add("Ctrl");
        if ((modifiers & 0x0001) != 0) parts.Add("Alt");
        if ((modifiers & 0x0004) != 0) parts.Add("Shift");
        if ((modifiers & 0x0008) != 0) parts.Add("Win");
        parts.Add(KeyName(key));
        return string.Join("+", parts);
    }

    private void EnsureWindow()
    {
        if (_hwnd != IntPtr.Zero)
        {
            return;
        }

        // 普通隐藏窗口：WS_POPUP 且**不带** WS_VISIBLE。
        // 关键是要进 WPF Dispatcher 的派发链，见 ClassName 的注释。
        // 位置放在屏幕外，即使意外可见也不会挡东西。
        _hwnd = Native.CreateWindowExW(
            0,
            _classNamePtr,
            IntPtr.Zero,
            Native.WS_POPUP,
            -10000, -10000, 1, 1,
            IntPtr.Zero, IntPtr.Zero, Native.GetModuleHandleW(null), IntPtr.Zero);

        if (_hwnd == IntPtr.Zero)
        {
            throw new InvalidOperationException(
                "创建热键消息窗口失败，错误码 " + System.Runtime.InteropServices.Marshal.GetLastWin32Error());
        }
    }

    private static void EnsureClass()
    {
        if (_classRegistered)
        {
            return;
        }

        _wndProcKeepAlive = new Native.WndProcDelegate(HotKeyWndProc);
        _classNamePtr = System.Runtime.InteropServices.Marshal.StringToHGlobalUni(ClassName);

        var wc = new Native.WNDCLASS
        {
            style = 0,
            lpfnWndProc = System.Runtime.InteropServices.Marshal.GetFunctionPointerForDelegate(_wndProcKeepAlive),
            hInstance = Native.GetModuleHandleW(null),
            lpszClassName = _classNamePtr,
        };

        var atom = Native.RegisterClassW(ref wc);
        if (atom == 0)
        {
            var err = System.Runtime.InteropServices.Marshal.GetLastWin32Error();
            if (err != 1410)
            {
                throw new InvalidOperationException("RegisterClassW 失败，错误码 " + err);
            }
        }

        _classRegistered = true;
    }

    private static IntPtr HotKeyWndProc(IntPtr hWnd, int msg, IntPtr wParam, IntPtr lParam)
    {
        const int WM_HOTKEY = 0x0312;

        if (msg == WM_HOTKEY && Instances.TryGetValue(hWnd, out var target))
        {
            target.Pressed?.Invoke();
            return IntPtr.Zero;
        }

        return Native.DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;

        if (_registered && _hwnd != IntPtr.Zero)
        {
            Native.UnregisterHotKey(_hwnd, _id);
            _registered = false;
        }

        if (_hwnd != IntPtr.Zero)
        {
            Instances.Remove(_hwnd);
            Native.DestroyWindow(_hwnd);
            _hwnd = IntPtr.Zero;
        }
    }
}