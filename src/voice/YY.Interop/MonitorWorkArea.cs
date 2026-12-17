using System.Runtime.InteropServices;

namespace YY.Interop;

/// <summary>
/// 显示器工作区查询（物理像素）。
///
/// ── 为什么不用 WPF 的 SystemParameters ──────────────────
/// `SystemParameters.WorkArea` 与 `PrimaryScreenWidth/Height` 的**单位不一致**：
/// 前者返回 DIP、后者在部分 DPI 配置下返回物理像素。混用会把窗口算到屏幕外
///（本项目实测：结果窗被算到 Left=-1641，完全跑出可视区）。
///
/// 直接用 Win32 拿物理像素，再由调用方按已知的 DPI 换算成 DIP —— 
/// 每一步的单位都是明确的，不用猜。
/// </summary>
public static class MonitorWorkArea
{
    /// <summary>
    /// 主显示器的工作区（物理像素，已扣任务栏）。
    /// </summary>
    public static (int Left, int Top, int Width, int Height) Primary()
    {
        var pt = new Native.POINT(0, 0);
        var mon = Native.MonitorFromPoint(pt, Native.MONITOR_DEFAULTTONEAREST);

        var info = new Native.MONITORINFO { cbSize = Marshal.SizeOf<Native.MONITORINFO>() };

        if (mon != IntPtr.Zero && Native.GetMonitorInfoW(mon, ref info))
        {
            var r = info.rcWork;
            return (r.Left, r.Top, r.Width, r.Height);
        }

        // 兜底：整屏尺寸
        return (0, 0, Native.SystemMetricsX, Native.SystemMetricsY);
    }

    /// <summary>
    /// 某个屏幕坐标点所在的显示器工作区（物理像素）。
    /// </summary>
    public static (int Left, int Top, int Width, int Height) At(int screenX, int screenY)
    {
        var pt = new Native.POINT(screenX, screenY);
        var mon = Native.MonitorFromPoint(pt, Native.MONITOR_DEFAULTTONEAREST);

        var info = new Native.MONITORINFO { cbSize = Marshal.SizeOf<Native.MONITORINFO>() };

        if (mon != IntPtr.Zero && Native.GetMonitorInfoW(mon, ref info))
        {
            var r = info.rcWork;
            return (r.Left, r.Top, r.Width, r.Height);
        }

        return Primary();
    }
}