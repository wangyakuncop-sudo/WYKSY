using System.Runtime.InteropServices;
using YY.Core.Diagnostics;

namespace YY.Interop;

/// <summary>
/// 键盘原始输入（Raw Input）事件源：全系统、事件驱动、不装钩子。
///
/// ── 为什么不用现在的 25 ms 轮询 ──────────────────────
/// 轮询 40 次/秒常驻唤醒，笔记本上压不住 CPU 空闲；而且「松手」只能靠下一拍发现，
/// 有 0–25 ms 抖动。Raw Input 用 <c>RIDEV_INPUTSINK</c> 注册，后台也能收，
/// 天然给按下与抬起两个事件，且**不是键盘钩子**（不会被安全软件当记录器）。
///
/// ── 为什么不用全局钩子 ─────────────────────────────
/// 我们只需要「知道按了什么」，不需要「吞掉按键」，钩子是多余的权限。
///
/// ── 坑 ─────────────────────────────────────────
/// · 别加 <c>RIDEV_NOLEGACY</c>：那会让本进程收不到传统键盘消息（登录框、热键全废）。
/// · 右 Alt 在 Raw Input 里常常报成 <c>VK_MENU(0x12)+E0</c>，必须自己归一化成 0xA5，
///   否则「按住右 Alt」永远匹配不上。
/// </summary>
public sealed class RawKeyboard : IDisposable
{
    private const int WM_INPUT = 0x00FF;

    private const uint RID_INPUT = 0x10000003;
    private const uint RIDEV_INPUTSINK = 0x00000100;
    private const uint RIDEV_REMOVE = 0x00000001;

    private const ushort HidUsagePageGeneric = 0x01;
    private const ushort HidUsageGenericKeyboard = 0x06;

    private const uint RimTypeKeyboard = 1;
    private const ushort RiKeyBreak = 0x01;
    private const ushort RiKeyE0 = 0x02;

    private const string ClassName = "YY.RawKeyboard.Class";

    private static bool _classRegistered;
    private static Native.WndProcDelegate? _wndProcKeepAlive;
    private static IntPtr _classNamePtr;
    private static readonly Dictionary<IntPtr, RawKeyboard> Instances = new();

    private IntPtr _hwnd;
    private bool _registered;
    private bool _disposed;

    /// <summary>收到过多少个 WM_INPUT（排障用：区分"没收到"与"收到但丢弃"）。</summary>
    private static int _rawInputCount;

    /// <summary>某个虚拟键被按下（已归一化，右 Alt = 0xA5）。在窗口过程线程上触发。</summary>
    public event Action<int>? KeyDown;

    /// <summary>某个虚拟键抬起。</summary>
    public event Action<int>? KeyUp;

    /// <summary>注册 Raw Input。失败时应调用方自行降级（退回轮询）。</summary>
    public bool Register()
    {
        if (_disposed)
        {
            return false;
        }

        EnsureClass();
        EnsureWindow();

        if (_hwnd == IntPtr.Zero)
        {
            return false;
        }

        var device = new RAWINPUTDEVICE
        {
            usUsagePage = HidUsagePageGeneric,
            usUsage = HidUsageGenericKeyboard,
            dwFlags = RIDEV_INPUTSINK,
            hwndTarget = _hwnd,
        };

        var devices = new[] { device };

        if (!RegisterRawInputDevices(devices, 1, (uint)Marshal.SizeOf<RAWINPUTDEVICE>()))
        {
            return false;
        }

        Instances[_hwnd] = this;
        _registered = true;

        Log.Info("RawKeyboard：keyboard sink 已注册 hwnd=" + _hwnd);
        return true;
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        KeyDown = null;
        KeyUp = null;

        if (_registered)
        {
            var device = new RAWINPUTDEVICE
            {
                usUsagePage = HidUsagePageGeneric,
                usUsage = HidUsageGenericKeyboard,
                dwFlags = RIDEV_REMOVE,
                hwndTarget = IntPtr.Zero,
            };
            var devices = new[] { device };
            RegisterRawInputDevices(devices, 1, (uint)Marshal.SizeOf<RAWINPUTDEVICE>());
            _registered = false;
        }

        if (_hwnd != IntPtr.Zero)
        {
            Instances.Remove(_hwnd);
            Native.DestroyWindow(_hwnd);
            _hwnd = IntPtr.Zero;
        }
    }

    private void EnsureWindow()
    {
        if (_hwnd != IntPtr.Zero)
        {
            return;
        }

        // 普通隐藏窗口（不是 message-only）：WM_INPUT 在 message-only 窗口上不可靠，
        // 这条路 GlobalHotKey 已经踩过一次（见它的类注释）。
        _hwnd = Native.CreateWindowExW(
            0, _classNamePtr, IntPtr.Zero, Native.WS_POPUP,
            -10000, -10000, 1, 1,
            IntPtr.Zero, IntPtr.Zero, Native.GetModuleHandleW(null), IntPtr.Zero);
    }

    private static void EnsureClass()
    {
        if (_classRegistered)
        {
            return;
        }

        _wndProcKeepAlive = new Native.WndProcDelegate(RawKeyboardWndProc);
        _classNamePtr = Marshal.StringToHGlobalUni(ClassName);

        var wc = new Native.WNDCLASS
        {
            style = 0,
            lpfnWndProc = Marshal.GetFunctionPointerForDelegate(_wndProcKeepAlive),
            hInstance = Native.GetModuleHandleW(null),
            lpszClassName = _classNamePtr,
        };

        var atom = Native.RegisterClassW(ref wc);
        if (atom == 0 && Marshal.GetLastWin32Error() != 1410)
        {
            throw new InvalidOperationException("RegisterClassW 失败，错误码 " + Marshal.GetLastWin32Error());
        }

        _classRegistered = true;
    }

    private static IntPtr RawKeyboardWndProc(IntPtr hWnd, int msg, IntPtr wParam, IntPtr lParam)
    {
        if (msg == WM_INPUT && Instances.TryGetValue(hWnd, out var target))
        {
            target.OnRawInput(lParam);
        }

        return Native.DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    private void OnRawInput(IntPtr hRawInput)
    {
        uint size = 0;
        var headerSize = (uint)Marshal.SizeOf<RAWINPUTHEADER>();
        var first = Interlocked.Increment(ref _rawInputCount);

        var probe = GetRawInputData(hRawInput, RID_INPUT, IntPtr.Zero, ref size, headerSize);
        if (first == 1)
        {
            Log.Info("RawKeyboard：收到首个 WM_INPUT probe=" + probe + " size=" + size);
        }

        if (probe != 0 || size == 0)
        {
            return;
        }

        var buffer = Marshal.AllocHGlobal((int)size);

        try
        {
            if (GetRawInputData(hRawInput, RID_INPUT, buffer, ref size, headerSize) != size)
            {
                return;
            }

            var raw = Marshal.PtrToStructure<RAWINPUT>(buffer);

            if (raw.header.dwType != RimTypeKeyboard)
            {
                return;
            }

            var vk = Normalize(raw.keyboard);
            if (vk == 0)
            {
                return;
            }

            if ((raw.keyboard.Flags & RiKeyBreak) != 0)
            {
                KeyUp?.Invoke(vk);
            }
            else
            {
                KeyDown?.Invoke(vk);
            }
        }
        finally
        {
            Marshal.FreeHGlobal(buffer);
        }
    }

    /// <summary>把 Raw Input 的 VKey 归一化成「能区分左右」的虚拟键码。</summary>
    private static int Normalize(RAWKEYBOARD kbd)
    {
        var vk = kbd.VKey;
        var e0 = (kbd.Flags & RiKeyE0) != 0;

        const int VK_SHIFT = 0x10;
        const int VK_CONTROL = 0x11;
        const int VK_MENU = 0x12;

        if (vk == VK_MENU)
        {
            return e0 ? 0xA5 : 0xA4;          // VK_RMENU / VK_LMENU
        }

        if (vk == VK_CONTROL)
        {
            return e0 ? 0xA3 : 0xA2;          // VK_RCONTROL / VK_LCONTROL
        }

        if (vk == VK_SHIFT)
        {
            return kbd.MakeCode == 0x36 ? 0xA1 : 0xA0;
        }

        // 0xFF = 伪键（媒体键等），忽略；E1（Pause 等）也不关心
        return vk == 0xFF ? 0 : vk;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUTDEVICE
    {
        public ushort usUsagePage;
        public ushort usUsage;
        public uint dwFlags;
        public IntPtr hwndTarget;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUTHEADER
    {
        public uint dwType;
        public uint dwSize;
        public IntPtr hDevice;
        public IntPtr wParam;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWKEYBOARD
    {
        public ushort MakeCode;
        public ushort Flags;
        public ushort Reserved;
        public ushort VKey;
        public uint Message;
        public uint ExtraInformation;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUT
    {
        public RAWINPUTHEADER header;
        public RAWKEYBOARD keyboard;
    }

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool RegisterRawInputDevices(RAWINPUTDEVICE[] devices, uint numDevices, uint size);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint GetRawInputData(IntPtr hRawInput, uint command, IntPtr pData, ref uint pcbSize, uint cbSizeHeader);
}
