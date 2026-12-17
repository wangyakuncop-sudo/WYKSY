using System.Runtime.InteropServices;
using System.Text;

namespace YY.Cli;

/// <summary>枚举可见顶层窗口（体检扫描用）。</summary>
internal static class Win32Windows
{
    private delegate bool EnumProc(IntPtr hwnd, IntPtr param);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumProc callback, IntPtr param);

    [DllImport("user32.dll")]
    private static extern bool IsWindowVisible(IntPtr hwnd);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowTextW(IntPtr hwnd, char[] text, int count);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassNameW(IntPtr hwnd, char[] text, int count);

    /// <summary>该进程的可见主窗口（取第一个有标题的顶层窗口）。</summary>
    public static IntPtr MainWindowOf(int pid)
    {
        var found = IntPtr.Zero;

        EnumWindows((hwnd, _) =>
        {
            GetWindowThreadProcessId(hwnd, out var owner);
            if (owner != (uint)pid || !IsWindowVisible(hwnd))
            {
                return true;
            }

            var title = new char[256];
            if (GetWindowTextW(hwnd, title, title.Length) > 0)
            {
                found = hwnd;
                return false;
            }

            return true;
        }, IntPtr.Zero);

        return found;
    }

    public static List<(IntPtr Hwnd, int Pid, string Class, string Title)> VisibleTopLevel()
    {
        var result = new List<(IntPtr, int, string, string)>();

        EnumWindows((hwnd, _) =>
        {
            if (!IsWindowVisible(hwnd))
            {
                return true;
            }

            GetWindowThreadProcessId(hwnd, out var pid);

            var title = new char[512];
            var n = GetWindowTextW(hwnd, title, title.Length);

            var cls = new char[256];
            var m = GetClassNameW(hwnd, cls, cls.Length);

            result.Add((hwnd, (int)pid,
                new string(cls, 0, Math.Max(0, m)),
                new string(title, 0, Math.Max(0, n))));

            return true;
        }, IntPtr.Zero);

        return result;
    }
}
