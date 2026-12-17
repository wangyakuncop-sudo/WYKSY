using Microsoft.Win32;
using YY.Core.Diagnostics;

namespace YY.Interop;

/// <summary>
/// 开机自启：写 <c>HKCU\Software\Microsoft\Windows\CurrentVersion\Run</c>。
///
/// ── 为什么是 HKCU 而不是计划任务/服务 ─────────────────
/// 这是「当前用户的桌面客户端」，用 HKCU 的 Run 键最轻：不需要管理员权限，
/// 用户能在「任务管理器 → 启动」里看到并禁用，卸载/关闭开关也能干净删掉。
/// 用计划任务反而会被安全软件盯上，而且卸载后容易残留。
///
/// ── 值为什么带引号 ──────────────────────────────────
/// 路径里可能有空格（本机就在 `C:\Program Files\...` 之类的位置）。
/// 不带引号时 Windows 会按空格切分命令行，启动会失败（且不报错）。
/// </summary>
public static class AutoStart
{
    private const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";

    /// <summary>注册表里的值名（也是任务管理器里显示的名字）。按隔离要求用 YY 专用名，与同机其它应用不冲突。</summary>
    public const string ValueName = "YY";

    /// <summary>当前是否已登记自启。</summary>
    public static bool IsEnabled()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(RunKey, writable: false);
            return key?.GetValue(ValueName) is string s && s.Length > 0;
        }
        catch (Exception ex)
        {
            Log.Warn("读取自启项失败：" + ex.GetType().Name);
            return false;
        }
    }

    /// <summary>开/关自启。exePath 为空时用当前进程的路径（单文件发布也对）。</summary>
    public static bool SetEnabled(bool enabled, string? exePath = null)
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(RunKey, writable: true)
                            ?? Registry.CurrentUser.CreateSubKey(RunKey);

            if (key is null)
            {
                Log.Warn("自启项：打不开 Run 键");
                return false;
            }

            if (!enabled)
            {
                key.DeleteValue(ValueName, throwOnMissingValue: false);
                Log.Info("已关闭开机自启");
                return true;
            }

            var exe = exePath;

            if (string.IsNullOrWhiteSpace(exe))
            {
                // 单文件发布时 ProcessPath 就是 exe 本体；dotnet run 时是 dotnet.exe，这里只做兜底
                exe = Environment.ProcessPath;

                if (string.IsNullOrWhiteSpace(exe))
                {
                    // 单文件发布下 Assembly.Location 恒为空串（IL3000 警告），
                    // 改用启动命令行的第 0 项 —— 它就是用户双击的那个 exe。
                    var argv = Environment.GetCommandLineArgs();

                    if (argv.Length > 0)
                    {
                        exe = argv[0];
                    }
                }
            }

            if (string.IsNullOrWhiteSpace(exe))
            {
                Log.Warn("自启项：拿不到 exe 路径");
                return false;
            }

            // 带 --autostart：开机静默起后台球，不弹主界面（双击/任务栏点击才弹主界面）
            key.SetValue(ValueName, "\"" + exe + "\" --autostart");
            Log.Info("已开启开机自启：" + exe + " --autostart");
            return true;
        }
        catch (Exception ex)
        {
            Log.Warn("写自启项失败：" + ex.GetType().Name + "：" + ex.Message);
            return false;
        }
    }
}
