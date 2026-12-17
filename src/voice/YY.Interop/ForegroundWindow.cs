using System.Runtime.InteropServices;

namespace YY.Interop;

/// <summary>前台窗口小工具：语音「目标窗口」要在按下那一刻锁定，晚一步就插错地方。</summary>
public static class ForegroundWindow
{
    [DllImport("user32.dll")]
    private static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassNameW(IntPtr hwnd, char[] buffer, int size);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);

    [DllImport("user32.dll")]
    private static extern bool IsWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);

    [DllImport("user32.dll")]
    private static extern IntPtr MonitorFromWindow(IntPtr hWnd, uint flags);

    [DllImport("user32.dll")]
    private static extern bool GetMonitorInfoW(IntPtr monitor, ref MONITORINFO info);

    private const uint MonitorDefaultToNearest = 2;

    [StructLayout(LayoutKind.Sequential)]
    private struct RECT
    {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MONITORINFO
    {
        public uint cbSize;
        public RECT rcMonitor;
        public RECT rcWork;
        public uint dwFlags;
    }

    public static IntPtr Handle => GetForegroundWindow();

    /// <summary>窗口类名（拿不到返回空串）。Chromium 系的顶层是 Chrome_WidgetWin_1，渲染子窗是 Chrome_RenderWidgetHostHWND。</summary>
    public static string ClassNameOf(IntPtr hwnd)
    {
        if (hwnd == IntPtr.Zero)
        {
            return string.Empty;
        }

        var buffer = new char[256];
        var n = GetClassNameW(hwnd, buffer, buffer.Length);
        return n > 0 ? new string(buffer, 0, n) : string.Empty;
    }

    /// <summary>
    /// Chromium 系（Edge/Chrome/Electron 壳）拒绝第三方 TIP 的编辑会话：
    /// 实测要么 <c>RequestEditSession -> E_UNEXPECTED</c>，要么 TIP 压根没被加载（管道超时）。
    /// 更糟的是切输入法会让 Chromium 关闭文本输入会话、丢掉焦点，导致随后打字也落不进去 ——
    /// 所以这类窗口**不切输入法**，直接走降级链（合成打字）。
    /// </summary>
    public static bool IsChromiumLike(IntPtr hwnd)
    {
        var cls = ClassNameOf(hwnd);
        return cls.Equals("Chrome_WidgetWin_1", StringComparison.OrdinalIgnoreCase)
               || cls.Equals("Chrome_RenderWidgetHostHWND", StringComparison.OrdinalIgnoreCase)
               || cls.StartsWith("Chrome_WidgetWin", StringComparison.OrdinalIgnoreCase);
    }

    public static int ProcessIdOf(IntPtr hwnd)
    {
        if (hwnd == IntPtr.Zero)
        {
            return 0;
        }

        GetWindowThreadProcessId(hwnd, out var pid);
        return (int)pid;
    }

    public static bool IsAlive(IntPtr hwnd) => hwnd != IntPtr.Zero && IsWindow(hwnd);

    /// <summary>
    /// 把目标窗口重新置前。语音流程里浮层一闪、或用户在识别期间点了别处，
    /// 都可能让目标窗口失去前台地位；而 <c>SendInput</c> 只发给**前台**窗口。
    /// </summary>
    public static bool Activate(IntPtr hwnd)
    {
        if (hwnd == IntPtr.Zero || !IsWindow(hwnd))
        {
            return false;
        }

        if (GetForegroundWindow() == hwnd)
        {
            return true;
        }

        // 先尝试最"礼貌"的方式；被系统拒绝时（前台锁定），再尝试强行置前
        if (!SetForegroundWindow(hwnd))
        {
            ShowWindow(hwnd, 9);   // SW_RESTORE
            SetForegroundWindow(hwnd);
        }

        return GetForegroundWindow() == hwnd;
    }

    [DllImport("user32.dll")]
    private static extern bool SetForegroundWindow(IntPtr hwnd);

    [DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr hwnd, int command);

    /// <summary>当前前台窗口所属进程 ID（0 = 没有前台窗口）。</summary>
    public static int CurrentProcessId() => ProcessIdOf(Handle);

    /// <summary>
    /// 这个窗口是否**盖满它所在的那块显示器**（= 全屏/独占全屏）。
    ///
    /// ── 为什么语音要在意这个 ──────────────────────────
    /// 独占全屏的 3D 应用（典型是游戏）会把桌面输入流吸走：其它进程的 Raw Input 收不到事件，
    /// 合成输入也进不去（实测：前台是《英雄联盟》全屏时，独立探针注册成功却收到 0 个事件）。
    /// 这种状态下再去切输入法只会让游戏掉帧/闪屏，而且 TSF 上下文根本拿不到 —— 必然失败。
    /// 所以默认跳过（见 <c>AppSettings.SpeechSkipFullscreen</c>），只留浮层提示。
    /// </summary>
    public static bool IsFullscreen(IntPtr hwnd)
    {
        if (hwnd == IntPtr.Zero || !IsWindow(hwnd))
        {
            return false;
        }

        var monitor = MonitorFromWindow(hwnd, MonitorDefaultToNearest);
        if (monitor == IntPtr.Zero)
        {
            return false;
        }

        var info = new MONITORINFO { cbSize = (uint)Marshal.SizeOf<MONITORINFO>() };
        if (!GetMonitorInfoW(monitor, ref info) || !GetWindowRect(hwnd, out var window))
        {
            return false;
        }

        return window.Left <= info.rcMonitor.Left
               && window.Top <= info.rcMonitor.Top
               && window.Right >= info.rcMonitor.Right
               && window.Bottom >= info.rcMonitor.Bottom;
    }
}
