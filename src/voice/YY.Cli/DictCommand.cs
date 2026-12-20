using YY.Core.Speech;
using YY.Interop;

namespace YY.Cli;

/// <summary>
/// 语音词库同步的命令行入口（与 YY.App 托盘用的是同一个 VoiceDictSync 封装）。
/// 调试/脚本化时不必启动托盘应用即可同步、查状态、撤销、重建热词表。
/// </summary>
internal static class DictCommand
{
    public static int Run(string[] args)
    {
        var sub = args.Length > 0 ? args[0] : "status";
        var rest = args.Skip(1).ToArray();
        var json = rest.Contains("--json", StringComparer.OrdinalIgnoreCase);

        switch (sub)
        {
            case "sync":
                return Sync(rest.Contains("--dry-run", StringComparer.OrdinalIgnoreCase), json);
            case "status":
                return Status(json);
            case "undo":
                return Undo(json);
            case "hotwords":
                return Hotwords(json);
            case "pending":
                Console.WriteLine(VoiceDictSync.PendingPath);
                Console.WriteLine("待确认新词：" + VoiceDictSync.PendingCount());
                return 0;
            case "where":
                Console.WriteLine(VoiceDictSync.FindHelper() ?? "(未找到 mo_dict_sync.exe)");
                return 0;
            default:
                Console.Error.WriteLine("未知 dict 子命令：" + sub + "（sync / status / undo / hotwords / pending / where）");
                return 2;
        }
    }

    private static int Sync(bool dryRun, bool json)
    {
        var r = VoiceDictSync.SyncAsync(dryRun).GetAwaiter().GetResult();
        if (json && r.Raw is not null)
        {
            Console.WriteLine(r.Raw.Trim());
            return r.Ok ? 0 : 1;
        }
        if (!r.Ok)
        {
            Console.Error.WriteLine("同步失败：" + (r.Error ?? "未知错误"));
            return 1;
        }
        Console.WriteLine("短语 " + r.Phrases + "，新增 " + r.Added + "，加权 " + r.Updated
                          + "，跳过 " + r.Skipped + (r.DryRun ? "（dry-run）" : ""));
        return 0;
    }

    private static int Status(bool json)
    {
        var s = VoiceDictSync.StatusAsync().GetAwaiter().GetResult();
        if (json && s.Raw is not null)
        {
            Console.WriteLine(s.Raw.Trim());
            return s.Ok ? 0 : 1;
        }
        if (!s.Ok)
        {
            Console.Error.WriteLine("读状态失败：" + (s.Error ?? "未知错误"));
            return 1;
        }
        Console.WriteLine("上次同步：" + (s.LastSync.Length == 0 ? "(无)" : s.LastSync));
        Console.WriteLine("上次结果：" + (s.LastResult.Length == 0 ? "(无)" : s.LastResult));
        Console.WriteLine("可撤销：" + (s.Undo ? "是" : "否"));
        return 0;
    }

    private static int Undo(bool json)
    {
        var r = VoiceDictSync.UndoAsync().GetAwaiter().GetResult();
        if (json && r.Raw is not null)
        {
            Console.WriteLine(r.Raw.Trim());
            return r.Ok ? 0 : 1;
        }
        if (!r.Ok)
        {
            Console.Error.WriteLine("撤销失败：" + (r.Error ?? "未知错误"));
            return 1;
        }
        Console.WriteLine("已撤销上一次语音词库同步。");
        return 0;
    }

    private static int Hotwords(bool json)
    {
        var path = HotwordList.Build();
        if (json)
        {
            Console.WriteLine(path is null
                ? "{\"ok\":false,\"error\":\"没有可用热词\"}"
                : "{\"ok\":true,\"path\":\"" + path.Replace("\\", "\\\\") + "\"}");
            return path is null ? 1 : 0;
        }
        Console.WriteLine(path is null ? "没有可用热词（已删除旧热词表）" : "热词表：" + path);
        return 0;
    }
}