using System.Diagnostics;
using System.Text;
using System.Text.Json;
using YY.Core.Config;
using YY.Core.Diagnostics;
using YY.Core.Speech;
using YY.Interop;
using YY.Speech.Local;

namespace YY.Cli;

/// <summary>
/// <c>yy voice</c> —— **被别的程序调用**的语音输入。
///
/// 两种形态，共用同一套「录音 → 结束 → 识别」（<see cref="VoiceSession"/>）：
/// · <c>yy voice once</c>  一个进程只录一句：起进程 → 录 → 出一行 JSON → 退出。
///   简单、无状态，但每次都要重新加载本地流式模型（这台机实测 2.7–2.9 s）；
/// · <c>yy voice host</c>  常驻宿主：模型只加载一次，之后每收到一条 <c>start</c> 录一句。
///   「边说边出字」只能靠它 —— 实时字幕的硬指标是按下后 1 秒内出字，once 做不到
///   （2026-12-09 实测：用户按住 2.5–3.4 s，本地定稿只有 0–3 字，因为模型还没加载完；
///   日志现场 puck.log 19:44 / 19:56 / 01:16）。
///
/// ── 为什么只加在 CLI、不动 YY.App ───────────────────
/// YY.App 的「长按热键 → 注入到当前焦点窗口」是给**任何界面**用的既有能力，
/// 动它就会改变所有应用的语音输入行为。这里的命令是**另一条独立路径**：
/// 自己起采集、自己识别、把文本交给调用方，注入链条一行都不碰。
///
/// ── 契约（调用方只需要记这五条）────────────────────
/// · 标准输出只有两种行：事件 <c>{"evt":"level"|"preview"|"ready",…}</c> 与结果
///   <c>{"ok":true,"text":"…","audioMs":…,"asrMs":…,"reason":"silence"}</c>；
///   失败也是结果行：<c>{"ok":false,"reason":"no-speech|too-short|no-key|no-asr|asr-failed|cancelled|capture-failed","detail":"…"}</c>；
/// · 日志一律 stderr（Program.Main 已把 Log 接到 stderr），stdout 永远只有上面两种行；
/// · 标准输入**被重定向时**才监听：once 收 <c>stop</c>（立刻收尾）/ <c>cancel</c>（放弃）；
///   host 另外收 <c>start</c>（开始录一句）/ <c>quit</c>（退出）；
/// · host 在 stdin 关闭（调用方没了）时自行退出，不会变成孤儿进程；
/// · once 的退出码：0 = 有文本；1 = 没拿到文本（调用方按 ok 字段判断，别只看退出码）。
///
/// ── 结束条件 ────────────────────────────────────────
/// 说过话后静音 1.2 s（可调）/ 达到最长录音 / 一直没人说话 8 s —— 由
/// <see cref="YY.Core.Speech.VoiceStopRule"/> 判定（纯逻辑，有单测）。
/// </summary>
internal static class VoiceCommand
{
    /// <summary>输出编码：不转义非 ASCII（中文原样出）。</summary>
    private static readonly JsonSerializerOptions JsonOut = new()
    {
        Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
    };

    public static int Run(string[] args)
    {
        Console.OutputEncoding = Encoding.UTF8;

        // ⚠️ --help 要在最前面拦：CliArgs.Positionals 会把 "--" 开头的都当成选项跳过，
        //    先取期位置参数再判 help 的话，yy voice --help 会**直接开始录音**（实测踩过）。
        if (args.Contains("-h") || args.Contains("--help") || args.Contains("help"))
        {
            Usage();
            return 0;
        }

        var sub = CliArgs.Positionals(args).FirstOrDefault();

        if (sub is not (null or "once" or "host"))
        {
            Usage();
            return 2;
        }

        try
        {
            return sub == "host" ? VoiceHost.Run(args) : RunOnce(args);
        }
        catch (Exception ex)
        {
            Emit(new Dictionary<string, object?>
            {
                ["ok"] = false,
                ["reason"] = "exception",
                ["detail"] = ex.GetType().Name + "：" + ex.Message,
            }, json: !args.Contains("--no-json"));

            return 1;
        }
    }

    private static void Usage()
    {
        Console.Error.WriteLine("用法：");
        Console.Error.WriteLine("  yy voice once [选项]");
        Console.Error.WriteLine("      按一下开始录音，说完（静音 1.2s）自动结束并识别，");
        Console.Error.WriteLine("      标准输出打印**一行 JSON**：{\"ok\":true,\"text\":\"…\"}");
        Console.Error.WriteLine("      stdin 被重定向时可发 stop（立刻收尾）/ cancel（放弃）；");
        Console.Error.WriteLine("  yy voice host [选项]");
        Console.Error.WriteLine("      常驻宿主（选项与 once 相同）：本地流式模型只加载一次，");
        Console.Error.WriteLine("      stdin 每收到一行 start 就录一句；stdout 先出 {\"evt\":\"ready\"}，");
        Console.Error.WriteLine("      之后每句依次出 level / preview 事件和一行结果 JSON；");
        Console.Error.WriteLine("      stdin 关闭或收到 quit 即退出。");
        Console.Error.WriteLine("  --max-ms N        最长录音（默认 30000）");
        Console.Error.WriteLine("  --silence-ms N    说完多久算结束（默认 1200，最小 200）");
        Console.Error.WriteLine("  --no-speech-ms N  一直没人说话的超时（默认 8000）");
        Console.Error.WriteLine("  --min-speech-ms N 语音太短就判 too-short（默认 600）");
        Console.Error.WriteLine("  --no-preview      不加载本地流式模型（没有实时草稿，只有电平）");
        Console.Error.WriteLine("  --app <app_id>    指定千帆应用（默认 settings.json 的 SpeechAppId → /v2/apps 第一个）");
        Console.Error.WriteLine("  --key K           千帆 Key（默认环境变量 YY_ASR_KEY → secrets.bin）");
        Console.Error.WriteLine("  --no-json         人类模式：只打文本，不打 JSON");
    }

    // ── once：一个进程一句 ──

    private static int RunOnce(string[] args)
    {
        var settings = YySettingsStore.Load();
        var opt = VoiceOptions.Parse(args, settings);

        // ── 本地流式预览（可选）──────────────────────────────
        // 有模型（%LOCALAPPDATA%\YY\models\asr-zh）就开：边说边出字，顺便把电平
        // 发给宿主画声音波浪。没有模型 / --no-preview 时，行为与以前完全一致。
        var modelDir = ModelLocator.Find();
        var preview = opt.Preview && modelDir is not null
            ? new SherpaStreamingAsr(HotwordList.Build())
            : null;

        using var previewGuard = (IDisposable?)preview;

        if (preview is not null)
        {
            preview.Partial += text => EmitEvent("preview", "text", text);
            _ = Task.Run(() => WatchWarmUp(preview));
            Log.Info("语音输入：本地流式预览加载中（" + modelDir + "）");
        }
        else
        {
            Log.Info("语音输入：本地流式预览不可用（" + (modelDir is null ? "缺模型" : "--no-preview") + "）");
        }

        // ── 停 / 取消：只有 stdin 被重定向（调用方接管）时才监听 ──
        var stop = 0;
        var cancel = 0;

        if (Console.IsInputRedirected)
        {
            var reader = new Thread(() =>
            {
                try
                {
                    while (Console.In.ReadLine() is { } line)
                    {
                        var cmd = line.Trim().ToLowerInvariant();

                        if (cmd == "stop")
                        {
                            Interlocked.Exchange(ref stop, 1);
                        }
                        else if (cmd is "cancel" or "quit")
                        {
                            Interlocked.Exchange(ref cancel, 1);
                        }
                    }
                }
                catch
                {
                    // 调用方关管道：当作"没话说了"，不是错误
                }
            })
            {
                IsBackground = true,
                Name = "yy-voice-stdin",
            };

            reader.Start();
        }

        var session = new VoiceSession(
            opt, settings, preview,
            () => Volatile.Read(ref stop) == 1,
            () => Volatile.Read(ref cancel) == 1);

        var payload = session.Run();

        Emit(payload, opt.Json);

        return payload.TryGetValue("ok", out var ok) && ok is true ? 0 : 1;
    }

    /// <summary>模型加载要 2–3 秒：加载完记一笔耗时，才知道这一句的草稿是从第几秒开始的。</summary>
    private static async Task WatchWarmUp(SherpaStreamingAsr preview)
    {
        var clock = Stopwatch.StartNew();
        var ok = await preview.WarmUpAsync().ConfigureAwait(false);

        Log.Info("语音输入：本地流式预览" + (ok ? "就绪" : "加载失败") + "（模型加载 " + clock.ElapsedMilliseconds + " ms）");
    }

    // ── 小工具（once / host 共用）──

    internal static Dictionary<string, object?> Fail(string reason, string detail) => new()
    {
        ["ok"] = false,
        ["reason"] = reason,
        ["detail"] = detail,
    };

    internal static string ReasonText(YY.Core.Speech.VoiceStopRule.StopReason reason) => reason switch
    {
        YY.Core.Speech.VoiceStopRule.StopReason.Silence => "silence",
        YY.Core.Speech.VoiceStopRule.StopReason.Timeout => "timeout",
        YY.Core.Speech.VoiceStopRule.StopReason.NoSpeech => "no-speech",
        _ => "unknown",
    };

    /// <summary>事件行（preview / level / ready）：宿主按 evt 分流，不要和最终结果混在一起。</summary>
    internal static void EmitEvent(string evt, string key, object value)
    {
        EmitEvent(evt, new Dictionary<string, object?> { [key] = value });
    }

    internal static void EmitEvent(string evt, Dictionary<string, object?> fields)
    {
        var payload = new Dictionary<string, object?> { ["evt"] = evt };

        foreach (var (k, v) in fields)
        {
            payload[k] = v;
        }

        Console.WriteLine(JsonSerializer.Serialize(payload, JsonOut));

        Console.Out.Flush();
    }

    /// <summary>结果行：整段录音的最终回执。host 每句出一行，once 只出这一行。</summary>
    internal static void Emit(Dictionary<string, object?> payload, bool json)
    {
        if (json)
        {
            // 不转义中文：默认编码器会把整句变成 \uXXXX，日志里没法看，
            // 调用方也多一道解码。契约是 UTF-8 文本，就用 UTF-8 出。
            Console.WriteLine(JsonSerializer.Serialize(payload, JsonOut));
            Console.Out.Flush();
            return;
        }

        if (payload.TryGetValue("ok", out var ok) && ok is true)
        {
            Console.WriteLine(payload["text"]);
        }
        else
        {
            Console.Error.WriteLine("失败：" + payload["reason"] + "（" + payload.GetValueOrDefault("detail") + "）");
        }
    }

    /// <summary>Key 来源：--key → 环境变量 YY_ASR_KEY → secrets.bin（DPAPI 委托必须在这里补上，
    /// 否则 CLI 读出来的密钥是空的 —— AsrCommand/KeyCommand 同样做法）。</summary>
    internal static bool TryGetKey(string? keyOverride, out string key, out string detail)
    {
        key = keyOverride ?? Environment.GetEnvironmentVariable("YY_ASR_KEY") ?? string.Empty;

        if (key.Length > 0)
        {
            detail = "命令行 / 环境变量";
            return true;
        }

        try
        {
            YySecretStore.Protect = plain => CryptProtect.Protect(Encoding.UTF8.GetString(plain));
            YySecretStore.Unprotect = cipher => Encoding.UTF8.GetBytes(CryptProtect.Unprotect(cipher) ?? string.Empty);

            var store = YySecretStore.Load();
            key = store.FirstKey() ?? string.Empty;

            detail = key.Length > 0 ? YyPaths.SecretsPath : "secrets.bin 里没有 Key";
            return key.Length > 0;
        }
        catch (Exception ex)
        {
            detail = "secrets.bin 读取失败：" + ex.GetType().Name;
            return false;
        }
    }
}
