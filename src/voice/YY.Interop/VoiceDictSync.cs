using System.Diagnostics;
using System.Text;
using System.Text.Json;
using Microsoft.Win32;
using YY.Core.Config;
using YY.Core.Diagnostics;

namespace YY.Interop;

/// <summary>
/// 语音词库同步（mo_dict_sync.exe）的宿主侧封装。
///
/// YY 不自己实现 MOLX 词库/分词/合并 —— 这些逻辑在输入法工程里只有一份，
/// 由原生工具 <c>mo_dict_sync.exe</c> 提供；YY 只负责定位它、调用它、
/// 把结果展示给用户。这样既不要求终端用户有 Python，也不用把 C++ 的
/// 词库格式在 C# 里再抄一遍（两套实现迟早会漂移）。
///
/// 定位顺序：
///   1. 环境变量 <c>MO_DICT_SYNC</c>（调试/自定义安装）；
///   2. 注册表 CLSID\InprocServer32 指向的 mo_ime_vN.dll 同目录；
///   3. 从程序目录逐级往上找 <c>build\mo_dict_sync.exe</c>（开发态）。
/// </summary>
public static class VoiceDictSync
{
    private static readonly string Clsid =
        "{B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}";

    public sealed record SyncResult(
        bool Ok, bool Changed, int Phrases, int Added, int Updated, int Skipped, bool DryRun,
        string? Error, string? Raw);

    public sealed record StatusResult(
        bool Ok, string LastSync, string LastResult, bool Undo, string? Error, string? Raw);

    /// <summary>找到 mo_dict_sync.exe；找不到返回 null。</summary>
    public static string? FindHelper()
    {
        try
        {
            var env = Environment.GetEnvironmentVariable("MO_DICT_SYNC");
            if (!string.IsNullOrWhiteSpace(env) && File.Exists(env)) return env;
        }
        catch
        {
        }

        foreach (var hive in new[] { Registry.LocalMachine, Registry.CurrentUser })
        {
            try
            {
                using var key = hive.OpenSubKey(
                    @"SOFTWARE\Classes\CLSID\" + Clsid + @"\InprocServer32", writable: false);
                var dll = key?.GetValue(null) as string ?? key?.GetValue(string.Empty) as string;
                if (!string.IsNullOrWhiteSpace(dll))
                {
                    dll = dll.Trim().Trim('"');
                    var dir = Path.GetDirectoryName(dll);
                    if (!string.IsNullOrEmpty(dir))
                    {
                        var helper = Path.Combine(dir, "mo_dict_sync.exe");
                        if (File.Exists(helper)) return helper;
                    }
                }
            }
            catch
            {
                // 读注册表失败继续用开发态搜索
            }
        }

        try
        {
            var dir = new DirectoryInfo(AppContext.BaseDirectory);
            for (var i = 0; i < 10 && dir is not null; i++)
            {
                var candidates = new[]
                {
                    Path.Combine(dir.FullName, "mo_dict_sync.exe"),
                    Path.Combine(dir.FullName, "build", "mo_dict_sync.exe"),
                };
                foreach (var c in candidates)
                {
                    if (File.Exists(c)) return c;
                }
                dir = dir.Parent;
            }

            var cwd = Path.Combine(Directory.GetCurrentDirectory(), "build", "mo_dict_sync.exe");
            if (File.Exists(cwd)) return cwd;
        }
        catch
        {
        }

        return null;
    }

    /// <summary>待确认新词列表（与 mo_dict_sync 默认路径一致）。</summary>
    public static string PendingPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "MoIME",
        "voice_sync.state.pending");

    /// <summary>待确认新词条数（空行/注释不计）。文件不存在或读取失败返回 0。</summary>
    public static int PendingCount()
    {
        try
        {
            if (!File.Exists(PendingPath)) return 0;
            var n = 0;
            foreach (var line in File.ReadLines(PendingPath))
            {
                if (line.Length == 0 || line[0] == '#') continue;
                n++;
            }
            return n;
        }
        catch
        {
            return 0;
        }
    }

    /// <summary>最近一次同步是否落后于短语（新短语比状态文件新）。</summary>
    public static bool NeedsSync()
    {
        try
        {
            var dir = Path.Combine(YyPaths.RootDir, "phrases");
            if (!Directory.Exists(dir)) return false;
            DateTime newest = DateTime.MinValue;
            foreach (var f in Directory.EnumerateFiles(dir, "*.txt"))
            {
                var t = File.GetLastWriteTimeUtc(f);
                if (t > newest) newest = t;
            }
            if (newest == DateTime.MinValue) return false;

            var state = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "MoIME",
                "voice_sync.state");
            if (!File.Exists(state)) return true;
            return newest > File.GetLastWriteTimeUtc(state);
        }
        catch
        {
            return false;
        }
    }

    public static Task<SyncResult> SyncAsync(bool dryRun = false, CancellationToken ct = default)
        => Task.Run(() => Sync(dryRun, ct), ct);

    private static SyncResult Sync(bool dryRun, CancellationToken ct)
    {
        var helper = FindHelper();
        if (helper is null)
        {
            return new SyncResult(false, false, 0, 0, 0, 0, dryRun,
                                  "找不到 mo_dict_sync.exe（请确认输入法已安装，或设置 MO_DICT_SYNC）", null);
        }

        var args = "--json" + (dryRun ? " --dry-run" : string.Empty);
        var (code, stdout, stderr) = Run(helper, args, ct);
        var raw = string.IsNullOrWhiteSpace(stdout) ? stderr : stdout;
        var j = TryParse(stdout.Trim());
        if (j is null)
        {
            return new SyncResult(false, false, 0, 0, 0, 0, dryRun,
                                  "同步工具输出无法解析（exit=" + code + "）：" + Tail(raw), raw);
        }

        using (j)
        {
            var root = j.RootElement;
            var ok = Bool(root, "ok") && code == 0;
            return new SyncResult(
                ok,
                Bool(root, "changed"),
                Int(root, "phrases"),
                Int(root, "added"),
                Int(root, "updated"),
                Int(root, "skipped"),
                Bool(root, "dry_run"),
                ok ? null : Str(root, "error") ?? ("exit=" + code + " " + Tail(stderr)),
                raw);
        }
    }

    public static Task<StatusResult> StatusAsync(CancellationToken ct = default)
        => Task.Run(() => Status(ct), ct);

    private static StatusResult Status(CancellationToken ct)
    {
        var helper = FindHelper();
        if (helper is null)
        {
            return new StatusResult(false, "", "", false, "找不到 mo_dict_sync.exe", null);
        }

        var (code, stdout, stderr) = Run(helper, "--status --json", ct);
        var j = TryParse(stdout.Trim());
        if (j is null)
        {
            return new StatusResult(false, "", "", false,
                                    "状态输出无法解析（exit=" + code + "）：" + Tail(stderr), stdout);
        }

        using (j)
        {
            var root = j.RootElement;
            return new StatusResult(
                Bool(root, "ok") && code == 0,
                Str(root, "last_sync") ?? "",
                Str(root, "last_result") ?? "",
                Bool(root, "undo"),
                null,
                stdout);
        }
    }

    public static Task<SyncResult> UndoAsync(CancellationToken ct = default)
        => Task.Run(() => Undo(ct), ct);

    private static SyncResult Undo(CancellationToken ct)
    {
        var helper = FindHelper();
        if (helper is null)
        {
            return new SyncResult(false, false, 0, 0, 0, 0, false, "找不到 mo_dict_sync.exe", null);
        }

        var (code, stdout, stderr) = Run(helper, "--undo --json", ct);
        var j = TryParse(stdout.Trim());
        if (j is null)
        {
            return new SyncResult(false, false, 0, 0, 0, 0, false,
                                  "撤销输出无法解析（exit=" + code + "）：" + Tail(stderr), stdout);
        }

        using (j)
        {
            var root = j.RootElement;
            var ok = Bool(root, "ok") && code == 0;
            return new SyncResult(ok, true, 0, 0, 0, 0, false,
                                  ok ? null : Str(root, "error") ?? "撤销失败", stdout);
        }
    }

    /// <summary>起进程、带 120s 上限；返回 exit/stdout/stderr。不抛。</summary>
    private static (int Code, string Out, string Err) Run(string helper, string args,
                                                         CancellationToken ct)
    {
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = helper,
                Arguments = args,
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
                StandardErrorEncoding = Encoding.UTF8,
            };
            using var p = Process.Start(psi);
            if (p is null) return (-1, "", "进程启动失败");
            var outTask = p.StandardOutput.ReadToEndAsync(ct);
            var errTask = p.StandardError.ReadToEndAsync(ct);
            using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            cts.CancelAfter(TimeSpan.FromSeconds(120));
            try
            {
                p.WaitForExitAsync(cts.Token).GetAwaiter().GetResult();
            }
            catch (OperationCanceledException)
            {
                try { p.Kill(entireProcessTree: true); } catch { }
                return (-2, "", "同步工具超过 120 秒未结束");
            }
            return (p.ExitCode, outTask.GetAwaiter().GetResult(), errTask.GetAwaiter().GetResult());
        }
        catch (Exception ex)
        {
            Log.Warn("语音词库同步工具调用失败：" + ex.GetType().Name + "：" + ex.Message);
            return (-1, "", ex.Message);
        }
    }

    private static JsonDocument? TryParse(string s)
    {
        try
        {
            return JsonDocument.Parse(s);
        }
        catch
        {
            return null;
        }
    }

    private static string? Str(JsonElement root, string name)
        => root.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String
               ? v.GetString()
               : null;

    private static int Int(JsonElement root, string name)
        => root.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.Number
               ? v.GetInt32()
               : 0;

    private static bool Bool(JsonElement root, string name)
        => root.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.True;

    private static string Tail(string s)
        => string.IsNullOrEmpty(s) ? "" : s.Length <= 240 ? s : s[^240..];
}