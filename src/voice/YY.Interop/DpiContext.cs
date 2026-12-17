using System.Runtime.InteropServices;

namespace YY.Interop;

/// <summary>
/// DPI 上下文。
///
/// 进程在 app.manifest 里声明了 PerMonitorV2，所以每个窗口各自按所在显示器取 DPI。
/// 悬浮球是分层窗口，位图必须按物理像素生成，所以这里给出「DIP → 物理像素」的换算。
/// </summary>
public static class DpiContext
{
    [DllImport("user32.dll")]
    private static extern uint GetDpiForWindow(IntPtr hWnd);

    [DllImport("shcore.dll")]
    private static extern int GetDpiForMonitor(IntPtr hmonitor, int dpiType, out uint dpiX, out uint dpiY);

    private const int MDT_EFFECTIVE_DPI = 0;

    /// <summary>窗口所在显示器的缩放比（1.0 = 96 DPI，1.5 = 144 DPI）。</summary>
    public static float ForWindow(IntPtr hwnd)
    {
        if (hwnd == IntPtr.Zero)
        {
            return 1f;
        }

        try
        {
            var dpi = GetDpiForWindow(hwnd);
            return dpi == 0 ? 1f : dpi / 96f;
        }
        catch (EntryPointNotFoundException)
        {
            return SystemDpi();
        }
    }

    /// <summary>主显示器缩放比。窗口尚未创建时用。</summary>
    public static float SystemDpi()
    {
        try
        {
            var pt = new Native.POINT(0, 0);
            var mon = Native.MonitorFromPoint(pt, Native.MONITOR_DEFAULTTONEAREST);
            if (mon != IntPtr.Zero && GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, out var dx, out _) == 0)
            {
                return dx / 96f;
            }
        }
        catch
        {
            // 老系统没有 shcore，退回 1.0
        }

        return 1f;
    }

    /// <summary>点所在显示器的缩放比。</summary>
    public static float ForPoint(int screenX, int screenY)
    {
        try
        {
            var pt = new Native.POINT(screenX, screenY);
            var mon = Native.MonitorFromPoint(pt, Native.MONITOR_DEFAULTTONEAREST);
            if (mon != IntPtr.Zero && GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, out var dx, out _) == 0)
            {
                return dx / 96f;
            }
        }
        catch
        {
            // ignore
        }

        return 1f;
    }

    public static int ToPixels(float dip, float scale) => (int)Math.Round(dip * scale);
}