using System.Text;
using Microsoft.Win32;
using YY.Core.Config;
using YY.Interop;

namespace YY.Cli;

/// <summary>
/// 开机自启开关（写 HKCU\...\Run，值名 <c>YY</c>，命令带 <c>--autostart</c>）。
///
///   yy autostart status            看当前状态（注册表 + settings.json）
///   yy autostart on  [--exe 路径]  开启
///   yy autostart off               关闭
///
/// ── 为什么必须能指定 exe ─────────────────────────────
/// <c>AutoStart.SetEnabled</c> 默认用**当前进程**的路径，而这里是 <c>yy.exe</c> ——
/// 拿它当自启项就错了。所以默认从本程序位置向上找 <c>dist\YY.exe</c>，找不到就要求 <c>--exe</c>。
///
/// ── 为什么要同时改 settings.json ─────────────────────
/// YY.App 每次启动都会按 <c>YySettings.AutoStart</c> 对齐注册表（配置是真相）。
/// 只改注册表的话，下次启动就被 App 改回去了。
/// </summary>
internal static class AutoStartCommand
{
    private const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";

    public static int Run(string[] args)
    {
        Console.OutputEncoding = Encoding.UTF8;

        var sub = args.Length > 0 ? args[0] : "status";
        string? exe = null;

        for (var i = 0; i < args.Length; i++)
        {
            if (args[i] == "--exe" && i + 1 < args.Length)
            {
                exe = args[++i];
            }
        }

        var settings = YySettingsStore.Load();

        switch (sub)
        {
            case "status":
                return Status(settings);
            case "on":
                return Turn(settings, true, exe);
            case "off":
                return Turn(settings, false, exe);
            default:
                Console.Error.WriteLine("用法：yy autostart status | yy autostart on [--exe <YY.exe>] | yy autostart off");
                return 2;
        }
    }

    private static int Status(YySettings settings)
    {
        var reg = ReadRegistry();

        Console.WriteLine("settings.json AutoStart：" + settings.AutoStart);
        Console.WriteLine("注册表 HKCU\\" + RunKey + "\\" + AutoStart.ValueName + "：" + (reg ?? "（未登记）"));

        return 0;
    }

    private static int Turn(YySettings settings, bool on, string? exe)
    {
        if (on)
        {
            exe ??= FindYyExe();

            if (exe is null || !File.Exists(exe))
            {
                Console.Error.WriteLine("找不到 YY.exe：请用 --exe <完整路径> 指定（例如 E:\\YY\\dist\\YY.exe）。");
                return 2;
            }
        }

        if (!AutoStart.SetEnabled(on, exe))
        {
            Console.Error.WriteLine("写注册表失败。");
            return 1;
        }

        settings.AutoStart = on;

        if (!YySettingsStore.Save(settings))
        {
            Console.Error.WriteLine("注册表已改，但 settings.json 保存失败（下次启动会被 App 改回去）。");
            return 1;
        }

        Console.WriteLine(on
            ? "已开启开机自启：" + exe + " --autostart"
            : "已关闭开机自启。");

        return 0;
    }

    private static string? ReadRegistry()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(RunKey, writable: false);
            return key?.GetValue(AutoStart.ValueName) as string;
        }
        catch
        {
            return null;
        }
    }

    /// <summary>从本程序所在目录向上找 <c>dist\YY.exe</c>（最多 8 层，够到仓库根）。</summary>
    private static string? FindYyExe()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);

        for (var i = 0; i < 8 && dir is not null; i++, dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, "dist", "YY.exe");

            if (File.Exists(candidate))
            {
                return candidate;
            }
        }

        return null;
    }
}
