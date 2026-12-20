using System.Text;
using YY.Core.Config;
using YY.Core.Diagnostics;

namespace YY.Cli;

internal static class Program
{
    private static int Main(string[] args)
    {
        Console.OutputEncoding = Encoding.UTF8;

        // 日志一律走 stderr：stdout 留给命令自己的结果输出。
        Log.Sink += (level, msg) =>
        {
            var tag = level switch
            {
                LogLevel.Warn => "WARN",
                LogLevel.Error => "ERR ",
                LogLevel.Debug => "DBG ",
                _ => "INFO",
            };

            Console.Error.WriteLine("[" + tag + "] " + msg);
        };

        if (args.Length == 0 || args[0] is "-h" or "--help" or "help")
        {
            PrintHelp();
            return 0;
        }

        var cmd = args[0];
        var rest = args.Skip(1).ToArray();

        try
        {
            return cmd switch
            {
                "--version" or "version" => Version(),
                "mic" => MicCommand.Run(rest),
                "asr" => rest.Length > 0 && rest[0] == "local"
                    ? LocalAsrCommand.Run(rest.Skip(1).ToArray())
                    : AsrCommand.Run(rest),
                "speech" => SpeechCommand.Run(rest),

                // 被别的程序调用的一次性语音输入（按一下开始、说完自动结束、一行 JSON 出文本）
                "voice" => VoiceCommand.Run(rest),
                "dict" => DictCommand.Run(rest),
                "key" => KeyCommand.Run(rest),
                "autostart" => AutoStartCommand.Run(rest),
                _ => Unknown(cmd),
            };
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine("异常：" + ex);
            return 1;
        }
    }

    private static void PrintHelp()
    {
        Console.WriteLine("""
            yy —— YY 语音链路自检工具（无界面）

              yy --version                        版本信息

            采集 / VAD：
              yy mic [秒数] [--gate] [--aec] [--out <wav>]
                                                  录 N 秒（默认 3，上限 60），打印 RMS 电平曲线；
                                                  --gate 用真实数据跑 VoiceGate；--aec 开系统回声消除；--out 存 WAV

            识别（千帆 vop_asr 整段识别，与 YY.App 主通道同一条）：
              yy asr qa <wav> [--app <app_id>] [--key K]
                                                  整段识别一段 WAV，打印耗时与文本
              yy asr diag [--key K] [--app <app_id>] [--wav <wav>]
                                                  体检：Key 是否有效 / 账号下有没有应用 / 语音接口能否调通
              yy asr local <wav> [--model-dir <目录>] [--no-hotwords]
                                                  本地 sherpa 流式识别（与 YY.App 同一个实现），打印预览、首字与定稿

            密钥（YY 没有设置界面，Key 只能从这里写进 secrets.bin）：
              yy key status                        只看有没有（掩码，不打印原文）
              yy key set <Key>                     写入（覆盖）
              yy key set --stdin                   从标准输入读，避免 Key 进命令行历史
              yy key clear                         清空

            开机自启（写 HKCU\...\Run，值名 YY，命令带 --autostart）：
              yy autostart status                   看注册表与 settings.json 的当前状态
              yy autostart on [--exe <YY.exe>]      开启（默认自动找 dist\YY.exe）
              yy autostart off                      关闭

            语音词库（由 MoIME 的 mo_dict_sync.exe 完成；不依赖 Python）：
              yy dict sync [--dry-run] [--json]     立即同步已确认短语到个人词库
              yy dict status [--json]               上次同步时间/结果/能否撤销
              yy dict undo [--json]                 撤销上一次语音学习
              yy dict hotwords                      重建本地识别热词表并打印路径
              yy dict pending                       打印待确认新词列表路径与条数
              yy dict where                         打印 mo_dict_sync.exe 的定位结果

            语音输入（给别的程序调用的一次性接口）：
              yy voice once [--max-ms N] [--silence-ms N] [--app id] [--key K] [--no-json]
                                                  按一下开始录音，说完（静音 1.2s）自动结束并识别；
                                                  stdout 只出一行 JSON：{"ok":true,"text":"…"}
                                                  stdin 可发 stop（立刻收尾）/ cancel（放弃）

            注入：
              yy speech inject "<文本>" [--mode type] [--pid N] [--verify]
                                                  降级链写进当前前台窗口；--verify 激活 + 读回验证 + 还原原文
              yy speech doctor [--all]             体检当前前台窗口能否接收注入；--all 扫描全系统可见窗口（只读）

            环境变量：
              YY_ASR_KEY          千帆 API Key（不设则读 YySecretStore 的 secrets.bin）
              YY_ASR_MODEL_DIR    本地流式模型目录（默认 %LOCALAPPDATA%\YY\models\asr-zh）

            Key 绝不打印原文：只用掩码（前 6 位 + 指纹）标识。
            """);
    }

    private static int Version()
    {
        Console.WriteLine("YY.Cli " + typeof(Program).Assembly.GetName().Version);
        Console.WriteLine("runtime: " + Environment.Version);
        Console.WriteLine("data dir: " + YyPaths.RootDir);
        return 0;
    }

    private static int Unknown(string cmd)
    {
        Console.Error.WriteLine("未知命令：" + cmd + "（--help 看用法）");
        return 2;
    }
}

/// <summary>
/// 命令行参数小工具：取「带值选项」的值、取位置参数。
///
/// 位置参数必须跳过选项的值（--key K 里的 K 不是位置参数），
/// 否则 yy asr qa --key K a.wav 会把 Key 当成文件路径。
/// </summary>
internal static class CliArgs
{
    /// <summary>会吃掉后面一个参数的选项。</summary>
    private static readonly HashSet<string> ValueOptions = new(StringComparer.OrdinalIgnoreCase)
    {
        // 与 --help 里列出的「带值选项」保持一致：漏一个，它的值就会被 Positionals 当成位置参数。
        "--key", "--app", "--wav", "--out", "--mode", "--pid", "--model-dir", "--exe", "--max-ms", "--silence-ms", "--no-speech-ms", "--min-speech-ms",
    };

    /// <summary>取选项的值（没有该选项或后面没有值时返回 null）。</summary>
    public static string? Value(string[] args, string name)
    {
        var index = Array.IndexOf(args, name);
        return index >= 0 && index + 1 < args.Length ? args[index + 1] : null;
    }

    /// <summary>
    /// 位置参数，跳过前 <paramref name="skip"/> 个（子命令名）。
    /// "--" 之后的内容一律当位置参数（文本以 "--" 开头时用）。
    /// </summary>
    public static string[] Positionals(string[] args, int skip = 0)
    {
        var result = new List<string>();
        var literal = false;

        for (var i = 0; i < args.Length; i++)
        {
            var arg = args[i];

            if (!literal && arg == "--")
            {
                literal = true;
                continue;
            }

            if (!literal && ValueOptions.Contains(arg))
            {
                i++;   // 跳过它的值
                continue;
            }

            if (!literal && arg.StartsWith("--", StringComparison.Ordinal))
            {
                continue;
            }

            if (skip > 0)
            {
                skip--;
                continue;
            }

            result.Add(arg);
        }

        return result.ToArray();
    }
}
