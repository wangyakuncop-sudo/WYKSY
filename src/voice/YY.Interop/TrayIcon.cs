using System.Runtime.InteropServices;
using YY.Core.Diagnostics;

namespace YY.Interop;

/// <summary>
/// 托盘图标。用 <c>Shell_NotifyIcon</c>，不依赖 WinForms 的 NotifyIcon。
///
/// ── 为什么不引 Hardcodet.NotifyIcon.Wpf ────────────────
/// 那是个第三方包，而托盘图标本身的 API 只有几个常量和两次调用。
/// 自己写 150 行可以避免一个依赖，也不会因为包停止维护而卡住。
///
/// ── 为什么用 message-only 窗口 ─────────────────────────
/// 托盘回调需要在窗口过程里收 <c>WM_TRAYICON</c>。用 message-only 窗口
/// （HWND_MESSAGE）不占屏幕、不进 Alt+Tab，纯粹为收消息而生。
/// </summary>
public sealed class TrayIcon : IDisposable
{
    private const string ClassName = "YY.Tray.Class";
    private const int WM_TRAYICON = 0x0400 + 1;   // WM_USER + 1

    private const uint NIM_ADD = 0x0;
    private const uint NIM_MODIFY = 0x1;
    private const uint NIM_DELETE = 0x2;

    private const uint NIF_MESSAGE = 0x01;
    private const uint NIF_ICON = 0x02;
    private const uint NIF_TIP = 0x04;

    /// <summary>气泡：szInfo / szInfoTitle 只有带上这个 flag 才生效。</summary>
    private const uint NIF_INFO = 0x10;

    private const uint NIIF_INFO = 0x01;
    private const uint NIIF_WARNING = 0x02;

    private static bool _classRegistered;
    private static Native.WndProcDelegate? _wndProcKeepAlive;
    private static IntPtr _classNamePtr;
    private static readonly Dictionary<IntPtr, TrayIcon> Instances = new();

    private IntPtr _hwnd;
    private bool _added;
    private bool _disposed;

    /// <summary>左键单击托盘图标。</summary>
    public event Action? Clicked;

    /// <summary>请求显示设置。</summary>
    public event Action? SettingsRequested;

    /// <summary>请求退出程序。</summary>
    public event Action? ExitRequested;

    /// <summary>切换悬浮球显隐。</summary>
    public event Action? ToggleBallRequested;

    /// <summary>
    /// 右键点托盘：请求由宿主弹自己的菜单（深色 WPF 菜单）。
    /// 没人订阅时仍回退到 Win32 原生菜单 —— 托盘功能不能因为"样式没接上"就没了。
    /// </summary>
    public event Action? MenuRequested;

    public bool Show(string tooltip = "YY · 语音转文字")
    {
        EnsureClass();
        EnsureWindow();

        var data = NewData();
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;   // 气泡用 NIF_INFO，见 ShowBalloon
        data.uCallbackMessage = WM_TRAYICON;
        data.hIcon = LoadAppIcon();
        data.szTip = tooltip;

        _added = Shell_NotifyIcon(NIM_ADD, ref data);
        if (!_added)
        {
            Log.Error("托盘图标添加失败（可能是资源管理器未就绪）");
            return false;
        }

        // 成功也留一条：托盘"看不见"时，先分清是没加上还是加上了但图标是空的
        Log.Info("托盘图标已添加（" + tooltip + "）");

        Instances[_hwnd] = this;
        return true;
    }

    /// <summary>
    /// 弹一条系统通知（托盘气球）。
    ///
    /// ── 为什么不是自绘浮层 ────────────────────────────
    /// 托盘气球走的是系统通知中心：用户切走了应用也能看到，而且不需要再开一个窗口。
    /// NIF_INFO 那条路只要 szInfo / szInfoTitle / dwInfoFlags 三个字段，
    /// 结构体里早就留好了（NIM_ADD 时代没用到而已），补个方法就够。
    ///
    /// 注意：Win10/11 上「通知和操作」若关掉了对应开关，气泡会被系统静默丢弃 ——
    /// Shell_NotifyIcon 仍然返回 true，别据此判断"用户看到了"。
    /// </summary>
    public bool ShowBalloon(string title, string text, bool warning = false)
    {
        if (!_added)
        {
            return false;
        }

        var data = NewData();
        data.uFlags = NIF_INFO;
        data.szInfoTitle = Truncate(title, 60);
        data.szInfo = Truncate(text, 250);
        data.dwInfoFlags = warning ? NIIF_WARNING : NIIF_INFO;
        data.uTimeoutOrVersion = 8000;   // 毫秒；Win10+ 由系统决定实际停留时间

        return Shell_NotifyIcon(NIM_MODIFY, ref data);
    }

    private static string Truncate(string s, int max)
    {
        var text = (s ?? string.Empty).Trim();
        return text.Length <= max ? text : text[..max] + "…";
    }

    public void UpdateTooltip(string tooltip)
    {
        if (!_added)
        {
            return;
        }

        var data = NewData();
        data.uFlags = NIF_TIP;
        data.szTip = tooltip;
        Shell_NotifyIcon(NIM_MODIFY, ref data);
    }

    public void Hide()
    {
        if (!_added || _hwnd == IntPtr.Zero)
        {
            return;
        }

        var data = NewData();
        Shell_NotifyIcon(NIM_DELETE, ref data);
        _added = false;
        Instances.Remove(_hwnd);
    }

    private NOTIFYICONDATA NewData() => new()
    {
        cbSize = Marshal.SizeOf<NOTIFYICONDATA>(),
        hWnd = _hwnd,
        uID = 1,
    };

    /// <summary>
    /// 托盘图标 = **本 exe 的应用图标**（由宿主 YY.App 的 <c>&lt;ApplicationIcon&gt;</c> 嵌进 exe；
    /// 宿主没给图标时退回系统通用图标）。
    ///
    /// ── 为什么不再用 IDI_APPLICATION ──────────────────
    /// 那是 Windows 的通用程序图标，托盘里一排在系统图标/其他软件里根本认不出是谁。
    ///
    /// ── 为什么按 SM_CXSMICON 显式要尺寸 ────────────────
    /// 托盘用的是"小图标"尺寸（本机 100% 缩放 = 16px，150% = 24px）。
    /// LoadIcon 默认给 32px 再让系统缩，1px 的细边会糊掉；
    /// 显式 LoadImage 到 cx/cy 才会直接命中 ico 里对应那一帧（ico 里 16/20/24/32 都单独画了帧）。
    ///
    /// 不用 LR_SHARED：共享句柄不能 DestroyIcon，而我们要在 Hide/Dispose 时释放。
    /// </summary>
    private static IntPtr LoadAppIcon()
    {
        var module = Native.GetModuleHandleW(null);
        var cx = GetSystemMetrics(SM_CXSMICON);

        if (cx <= 0)
        {
            cx = 16;
        }

        // .NET 把 <ApplicationIcon> 嵌成资源 id 32512；个别工具链会落到 1，
        // 两个都试一次，实在没有才退回系统通用图标（不能因此让托盘消失）。
        foreach (var id in new[] { 32512, 1 })
        {
            var icon = LoadImage(module, new IntPtr(id), IMAGE_ICON, cx, cx, 0);

            if (icon != IntPtr.Zero)
            {
                _ownedIcon = icon;
                return icon;
            }
        }

        Log.Warn("托盘图标：取不到 exe 里的应用图标，退回系统通用图标");
        return LoadIcon(IntPtr.Zero, new IntPtr(32512));
    }

    /// <summary>需要自己 Destroy 的图标句柄（LR_SHARED 的不能销毁，这个必须）。</summary>
    private static IntPtr _ownedIcon;

    private const int IMAGE_ICON = 1;
    private const int SM_CXSMICON = 49;

    private void EnsureWindow()
    {
        if (_hwnd != IntPtr.Zero)
        {
            return;
        }

        // HWND_MESSAGE = -3
        _hwnd = Native.CreateWindowExW(0, _classNamePtr, IntPtr.Zero, 0,
            0, 0, 0, 0, new IntPtr(-3), IntPtr.Zero, Native.GetModuleHandleW(null), IntPtr.Zero);

        if (_hwnd == IntPtr.Zero)
        {
            throw new InvalidOperationException(
                "创建托盘消息窗口失败，错误码 " + Marshal.GetLastWin32Error());
        }
    }

    private static void EnsureClass()
    {
        if (_classRegistered)
        {
            return;
        }

        _wndProcKeepAlive = new Native.WndProcDelegate(TrayWndProc);
        _classNamePtr = Marshal.StringToHGlobalUni(ClassName);

        var wc = new Native.WNDCLASS
        {
            style = 0,
            lpfnWndProc = Marshal.GetFunctionPointerForDelegate(_wndProcKeepAlive),
            hInstance = Native.GetModuleHandleW(null),
            lpszClassName = _classNamePtr,
        };

        var atom = Native.RegisterClassW(ref wc);
        if (atom == 0)
        {
            var err = Marshal.GetLastWin32Error();
            if (err != 1410)
            {
                throw new InvalidOperationException("RegisterClassW 失败，错误码 " + err);
            }
        }

        _classRegistered = true;
    }

    private static IntPtr TrayWndProc(IntPtr hWnd, int msg, IntPtr wParam, IntPtr lParam)
    {
        const int WM_LBUTTONUP = 0x0202;
        const int WM_RBUTTONUP = 0x0205;
        const int WM_CONTEXTMENU = 0x007B;

        if (msg == WM_TRAYICON && Instances.TryGetValue(hWnd, out var target))
        {
            var evt = lParam.ToInt32() & 0xFFFF;

            if (evt == WM_LBUTTONUP)
            {
                target.Clicked?.Invoke();
            }
            else if (evt == WM_RBUTTONUP || evt == WM_CONTEXTMENU)
            {
                if (target.MenuRequested is { } handler)
                {
                    handler();
                }
                else
                {
                    target.ShowMenu(hWnd);
                }
            }

            return IntPtr.Zero;
        }

        return Native.DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    /// <summary>
    /// 右键菜单。用 Win32 的 TrackPopupMenu —— WPF 的 ContextMenu 在
    /// message-only 窗口上没有宿主，弹不出来。
    /// </summary>
    private void ShowMenu(IntPtr hWnd)
    {
        var menu = CreatePopupMenu();

        AppendMenu(menu, MF_STRING, CmdToggleBall, "显示/隐藏悬浮球");
        AppendMenu(menu, MF_SEPARATOR, 0, null);
        AppendMenu(menu, MF_STRING, CmdSettings, "设置…");
        AppendMenu(menu, MF_SEPARATOR, 0, null);
        AppendMenu(menu, MF_STRING, CmdExit, "退出");

        GetCursorPos(out var pt);

        // SetForegroundWindow 是必须的：否则菜单弹出后点别处不会消失
        SetForegroundWindow(hWnd);

        var cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
            pt.X, pt.Y, 0, hWnd, IntPtr.Zero);

        DestroyMenu(menu);

        switch (cmd)
        {
            case CmdToggleBall:
                ToggleBallRequested?.Invoke();
                break;
            case CmdSettings:
                SettingsRequested?.Invoke();
                break;
            case CmdExit:
                ExitRequested?.Invoke();
                break;
        }
    }

    private const int CmdToggleBall = 1001;
    private const int CmdSettings = 1002;
    private const int CmdExit = 1003;

    private const uint MF_STRING = 0x0;
    private const uint MF_SEPARATOR = 0x800;
    private const uint TPM_RETURNCMD = 0x100;
    private const uint TPM_RIGHTBUTTON = 0x2;

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        Hide();

        if (_ownedIcon != IntPtr.Zero)
        {
            DestroyIcon(_ownedIcon);
            _ownedIcon = IntPtr.Zero;
        }

        if (_hwnd != IntPtr.Zero)
        {
            Instances.Remove(_hwnd);
            Native.DestroyWindow(_hwnd);
            _hwnd = IntPtr.Zero;
        }
    }

    // ── Win32 ──

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct NOTIFYICONDATA
    {
        public int cbSize;
        public IntPtr hWnd;
        public uint uID;
        public uint uFlags;
        public uint uCallbackMessage;
        public IntPtr hIcon;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
        public string szTip;

        public uint dwState;
        public uint dwStateMask;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
        public string szInfo;

        public uint uTimeoutOrVersion;

        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)]
        public string szInfoTitle;

        public uint dwInfoFlags;
        public Guid guidItem;
        public IntPtr hBalloonIcon;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct POINT
    {
        public int X;
        public int Y;
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern bool Shell_NotifyIcon(uint message, ref NOTIFYICONDATA data);

    [DllImport("user32.dll")]
    private static extern IntPtr LoadIcon(IntPtr hInstance, IntPtr iconName);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr LoadImage(IntPtr hInstance, IntPtr name, int type, int cx, int cy, uint load);

    [DllImport("user32.dll")]
    private static extern int GetSystemMetrics(int index);

    [DllImport("user32.dll")]
    private static extern bool DestroyIcon(IntPtr icon);

    [DllImport("user32.dll")]
    private static extern IntPtr CreatePopupMenu();

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool AppendMenu(IntPtr hMenu, uint flags, int id, string? text);

    [DllImport("user32.dll")]
    private static extern bool DestroyMenu(IntPtr hMenu);

    [DllImport("user32.dll")]
    private static extern int TrackPopupMenu(IntPtr hMenu, uint flags, int x, int y,
        int reserved, IntPtr hWnd, IntPtr rect);

    [DllImport("user32.dll")]
    private static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern bool GetCursorPos(out POINT pt);
}