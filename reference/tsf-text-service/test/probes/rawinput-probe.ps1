# Standalone Raw Input sink probe (ASCII only).
# Registers a keyboard INPUTSINK, pumps messages for N seconds, prints every WM_INPUT.
param([int]$Seconds = 12)

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class RawProbe
{
    private const int WM_INPUT = 0x00FF;
    private const uint RID_INPUT = 0x10000003;
    private const uint RIDEV_INPUTSINK = 0x00000100;
    private static readonly List<string> Lines = new List<string>();
    private static IntPtr _hwnd;

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUTDEVICE { public ushort usUsagePage; public ushort usUsage; public uint dwFlags; public IntPtr hwndTarget; }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUTHEADER { public uint dwType; public uint dwSize; public IntPtr hDevice; public IntPtr wParam; }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWKEYBOARD { public ushort MakeCode; public ushort Flags; public ushort Reserved; public ushort VKey; public uint Message; public uint ExtraInformation; }

    [StructLayout(LayoutKind.Sequential)]
    private struct RAWINPUT { public RAWINPUTHEADER header; public RAWKEYBOARD keyboard; }

    [StructLayout(LayoutKind.Sequential)]
    private struct MSG { public IntPtr hwnd; public uint message; public IntPtr wParam; public IntPtr lParam; public uint time; public int x; public int y; }

    private delegate IntPtr WndProc(IntPtr h, uint m, IntPtr w, IntPtr l);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct WNDCLASSW
    {
        public uint style; public IntPtr lpfnWndProc; public int cbClsExtra; public int cbWndExtra;
        public IntPtr hInstance; public IntPtr hIcon; public IntPtr hCursor; public IntPtr hbrBackground;
        public IntPtr lpszMenuName; public IntPtr lpszClassName;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr GetModuleHandleW(IntPtr name);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern ushort RegisterClassW(ref WNDCLASSW wc);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr CreateWindowExW(uint ex, IntPtr cls, IntPtr name, uint style, int x, int y, int w, int h, IntPtr parent, IntPtr menu, IntPtr inst, IntPtr param);
    [DllImport("user32.dll")] private static extern IntPtr DefWindowProcW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll", SetLastError = true)] private static extern bool RegisterRawInputDevices(RAWINPUTDEVICE[] d, uint n, uint size);
    [DllImport("user32.dll", SetLastError = true)] private static extern uint GetRawInputData(IntPtr h, uint cmd, IntPtr data, ref uint size, uint headerSize);
    [DllImport("user32.dll")] private static extern int GetMessageW(out MSG msg, IntPtr h, uint min, uint max);
    [DllImport("user32.dll")] private static extern bool PeekMessageW(out MSG msg, IntPtr h, uint min, uint max, uint remove);
    [DllImport("user32.dll")] private static extern IntPtr DispatchMessageW(ref MSG msg);
    [DllImport("user32.dll")] private static extern bool TranslateMessage(ref MSG msg);
    [DllImport("user32.dll")] private static extern bool DestroyWindow(IntPtr h);

    [StructLayout(LayoutKind.Sequential)]
    public struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr dwExtraInfo; }

    [StructLayout(LayoutKind.Explicit, Size = 40)]
    public struct SENDINPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }

    [DllImport("user32.dll", SetLastError = true)] private static extern uint SendInput(uint n, SENDINPUT[] i, int size);

    [DllImport("user32.dll")] private static extern void mouse_event(uint flags, int dx, int dy, uint data, IntPtr extra);

    public static void InjectLater(int delayMs, ushort vk)
    {
        var t = new Thread(() =>
        {
            Thread.Sleep(delayMs);
            var i = new SENDINPUT[1];
            i[0].type = 1;
            i[0].ki.wVk = vk;
            i[0].ki.dwFlags = 0;
            SendInput(1, i, 40);
            Thread.Sleep(150);
            i[0].ki.dwFlags = 0x2;
            SendInput(1, i, 40);
            Thread.Sleep(200);
            mouse_event(0x0001, 5, 0, 0, IntPtr.Zero);   // MOUSEEVENTF_MOVE
        });
        t.IsBackground = true;
        t.Start();
    }

    private static IntPtr Proc(IntPtr h, uint m, IntPtr w, IntPtr l)
    {
        if (m == WM_INPUT)
        {
            uint size = 0;
            uint header = (uint)Marshal.SizeOf(typeof(RAWINPUTHEADER));
            var probe = GetRawInputData(l, RID_INPUT, IntPtr.Zero, ref size, header);
            if (probe == 0 && size > 0)
            {
                var buf = Marshal.AllocHGlobal((int)size);
                try
                {
                    if (GetRawInputData(l, RID_INPUT, buf, ref size, header) == size)
                    {
                        var raw = (RAWINPUT)Marshal.PtrToStructure(buf, typeof(RAWINPUT));
                        if (raw.header.dwType == 0)
                        {
                            lock (Lines) { Lines.Add("mouse"); }
                        }
                        else if (raw.header.dwType == 1)
                        {
                            lock (Lines) { Lines.Add("keyboard vk=0x" + raw.keyboard.VKey.ToString("X2") + " flags=0x" + raw.keyboard.Flags.ToString("X2")); }
                        }
                    }
                }
                finally { Marshal.FreeHGlobal(buf); }
            }
            return IntPtr.Zero;
        }
        return DefWindowProcW(h, m, w, l);
    }

    private static WndProc _proc = Proc;

    public static string Run(int seconds)
    {
        var inst = GetModuleHandleW(IntPtr.Zero);
        var wc = new WNDCLASSW();
        wc.lpfnWndProc = Marshal.GetFunctionPointerForDelegate(_proc);
        wc.hInstance = inst;
        wc.lpszClassName = Marshal.StringToHGlobalUni("WI.RawProbe.Class");
        var atom = RegisterClassW(ref wc);
        var clsPtr = Marshal.StringToHGlobalUni("WI.RawProbe.Class");

        _hwnd = CreateWindowExW(0, clsPtr, IntPtr.Zero, 0x80000000u, -20000, -20000, 1, 1, IntPtr.Zero, IntPtr.Zero, inst, IntPtr.Zero);

        var kbd = new RAWINPUTDEVICE();
        kbd.usUsagePage = 0x01;
        kbd.usUsage = 0x06;
        kbd.dwFlags = RIDEV_INPUTSINK;
        kbd.hwndTarget = _hwnd;

        var mouse = new RAWINPUTDEVICE();
        mouse.usUsagePage = 0x01;
        mouse.usUsage = 0x02;
        mouse.dwFlags = RIDEV_INPUTSINK;
        mouse.hwndTarget = _hwnd;

        var ok = RegisterRawInputDevices(new[] { kbd, mouse }, 2, (uint)Marshal.SizeOf(typeof(RAWINPUTDEVICE)));

        var sb = new StringBuilder();
        sb.AppendLine("atom=" + atom + " hwnd=" + _hwnd + " register=" + ok + " err=" + Marshal.GetLastWin32Error());

        InjectLater(2000, 0x41);   // 字母 A：验证注入键是否进 sink
        InjectLater(3200, 0xA5);   // 右 Alt
        InjectLater(4400, 0x10);   // Shift

        var until = DateTime.UtcNow.AddSeconds(seconds);
        // 用 PeekMessage 轮询：GetMessage 在没有消息时会永久阻塞，探针会挂死
        while (DateTime.UtcNow < until)
        {
            MSG msg;
            while (PeekMessageW(out msg, IntPtr.Zero, 0, 0, 1))
            {
                TranslateMessage(ref msg);
                DispatchMessageW(ref msg);
            }
            Thread.Sleep(10);
        }

        lock (Lines)
        {
            sb.AppendLine("events=" + Lines.Count);
            foreach (var l in Lines) sb.AppendLine(l);
        }

        if (_hwnd != IntPtr.Zero) DestroyWindow(_hwnd);
        return sb.ToString();
    }
}
'@

[RawProbe]::Run($Seconds)
