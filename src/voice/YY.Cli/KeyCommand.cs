using System.Text;
using YY.Core.Config;
using YY.Core.Diagnostics;
using YY.Interop;

namespace YY.Cli;

/// <summary>
/// 密钥管理。YY 是极简形态（没有设置界面），千帆 Key 只能从这里写进
/// <c>%LOCALAPPDATA%\YY\secrets.bin</c>（DPAPI 加密）。
///
///   yy key status          只看有没有（掩码，绝不打印原文）
///   yy key set <Key>       写入（覆盖）
///   yy key set --stdin     从标准输入读，避免 Key 进命令行历史
///   yy key clear           清空
/// </summary>
internal static class KeyCommand
{
    public static int Run(string[] args)
    {
        Console.OutputEncoding = Encoding.UTF8;

        YySecretStore.Protect = plain => CryptProtect.Protect(Encoding.UTF8.GetString(plain));
        YySecretStore.Unprotect = cipher => Encoding.UTF8.GetBytes(CryptProtect.Unprotect(cipher) ?? string.Empty);

        var sub = args.Length > 0 ? args[0] : "status";
        var rest = args.Skip(1).ToArray();

        return sub switch
        {
            "status" => Status(),
            "set" => Set(rest),
            "clear" => Clear(),
            _ => Usage(),
        };
    }

    private static int Status()
    {
        var store = YySecretStore.Load();
        var key = store.FirstKey();

        Console.WriteLine("密钥文件：" + YyPaths.SecretsPath);
        Console.WriteLine(key is null
            ? "状态：未配置"
            : "状态：已配置（" + Log.MaskKey(key) + "，" + store.AsrKeys.Count + " 条）");

        return 0;
    }

    private static int Set(string[] args)
    {
        string? key = null;
        var fromStdin = false;

        foreach (var a in args)
        {
            if (a == "--stdin")
            {
                fromStdin = true;
                continue;
            }

            if (a.StartsWith('-'))
            {
                continue;
            }

            key ??= a;
        }

        if (fromStdin)
        {
            key = Console.In.ReadLine();
        }

        if (string.IsNullOrWhiteSpace(key))
        {
            Console.Error.WriteLine("用法：yy key set <Key> | yy key set --stdin");
            return 2;
        }

        var store = new YySecretStore { AsrKeys = new List<string> { key.Trim() } };

        if (!store.Save())
        {
            Console.Error.WriteLine("写入失败（DPAPI 不可用？）");
            return 1;
        }

        Console.WriteLine("已写入 " + YyPaths.SecretsPath + "（" + Log.MaskKey(key) + "）");
        return 0;
    }

    private static int Clear()
    {
        if (!new YySecretStore().Save())
        {
            Console.Error.WriteLine("清空失败");
            return 1;
        }

        Console.WriteLine("已清空 " + YyPaths.SecretsPath);
        return 0;
    }

    private static int Usage()
    {
        Console.Error.WriteLine("用法：yy key status | yy key set <Key> | yy key set --stdin | yy key clear");
        return 2;
    }
}
