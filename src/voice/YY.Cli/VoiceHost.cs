using System.Diagnostics;
using YY.Core.Config;
using YY.Core.Diagnostics;
using YY.Core.Speech;
using YY.Speech.Local;

namespace YY.Cli;

/// <summary>
/// <c>yy voice host</c> —— 常驻语音宿主：本地流式模型**只加载一次**，之后每收到一条
/// <c>start</c> 就录一句（<see cref="VoiceSession"/>）。
///
/// ── 为什么需要它 ─────────────────────────────────────
/// 实时字幕的硬指标是「按下后 1 秒内出字」。而 <c>voice once</c> 每次都要重新起进程、
/// 重新加载模型 —— 这台机实测模型加载 2.7–2.9 s，用户一句话只按 2.5–3.4 s，
/// 结果本地定稿 0–3 字、浮窗上什么都没有（puck.log 2026-12-09 19:44 / 19:56）。
/// 模型常驻之后，第一块音频就能进解码器。
///
/// ── 协议（一行一条，UTF-8）──────────────────────────
/// stdin ：<c>start</c> 开始录一句 · <c>stop</c> 立刻收尾 · <c>cancel</c> 放弃这句 · <c>quit</c> 退出
/// stdout：启动后先出一行 <c>{"evt":"ready","ms":2890}</c>（模型加载完成，-1 = 加载失败）；
///         之后每句依次出 level / preview 事件，最后出**一行结果 JSON**（与 once 完全相同）
/// stderr：日志
///
/// ── 生命周期 ────────────────────────────────────────
/// stdin 关闭（调用方没了 / 被杀）→ 自行退出，不会留下孤儿进程常驻内存。
/// 不做"空闲多久自动退出"：一旦退出，下一句就又回到 3 秒冷启动，用户看到的就是
/// "有时候有字幕、有时候没有"。常驻的代价是几十 MB 内存，由调用方（Puck）的寿命兜底。
/// </summary>
internal static class VoiceHost
{
    public static int Run(string[] args)
    {
        var settings = YySettingsStore.Load();
        var opt = VoiceOptions.Parse(args, settings);

        // ── 本地流式预览：进程级、所有句子共用 ─────────────
        var modelDir = ModelLocator.Find();
        var preview = opt.Preview && modelDir is not null ? new SherpaStreamingAsr(HotwordList.Build()) : null;

        using var previewGuard = (IDisposable?)preview;

        if (preview is not null)
        {
            preview.Partial += text => VoiceCommand.EmitEvent("preview", "text", text);
            _ = Task.Run(() => WarmUpAsync(preview));
            Log.Info("语音宿主：本地流式预览加载中（" + modelDir + "）");
        }
        else
        {
            Log.Info("语音宿主：本地流式预览不可用（" + (modelDir is null ? "缺模型" : "--no-preview") + "）");
            VoiceCommand.EmitEvent("ready", new Dictionary<string, object?> { ["ms"] = -1 });
        }

        // ── 命令：stdin 一行一条 ──
        var start = 0;
        var stop = 0;
        var cancel = 0;
        var quit = 0;

        var reader = new Thread(() =>
        {
            try
            {
                while (Console.In.ReadLine() is { } line)
                {
                    switch (line.Trim().ToLowerInvariant())
                    {
                        case "start":
                            Interlocked.Exchange(ref start, 1);
                            break;
                        case "stop":
                            Interlocked.Exchange(ref stop, 1);
                            break;
                        case "cancel":
                            Interlocked.Exchange(ref cancel, 1);
                            break;
                        case "quit" or "exit":
                            Interlocked.Exchange(ref quit, 1);
                            return;
                    }
                }
            }
            catch
            {
                // 管道断了：按退出处理
            }

            // EOF = 调用方关闭了管道（退出 / 被杀）：跟着退出
            Interlocked.Exchange(ref quit, 1);
        })
        {
            IsBackground = true,
            Name = "yy-voice-host-stdin",
        };

        reader.Start();

        Log.Info("语音宿主：已启动（stdin：start / stop / cancel / quit）");

        var sessions = 0;

        while (Volatile.Read(ref quit) == 0)
        {
            if (Volatile.Read(ref start) == 0)
            {
                Thread.Sleep(20);
                continue;
            }

            // 新的一句：清掉上一句可能残留的 stop / cancel
            Interlocked.Exchange(ref start, 0);
            Interlocked.Exchange(ref stop, 0);
            Interlocked.Exchange(ref cancel, 0);

            sessions++;

            Dictionary<string, object?> payload;

            try
            {
                var session = new VoiceSession(
                    opt, settings, preview,
                    () => Volatile.Read(ref stop) == 1,
                    () => Volatile.Read(ref cancel) == 1);

                payload = session.Run();
            }
            catch (Exception ex)
            {
                payload = VoiceCommand.Fail("exception", ex.GetType().Name + "：" + ex.Message);
            }

            VoiceCommand.Emit(payload, opt.Json);
        }

        Log.Info("语音宿主：退出（共 " + sessions + " 句）");
        return 0;
    }

    /// <summary>模型加载完就通知调用方（<c>{"evt":"ready","ms":…}</c>），它据此知道草稿从什么时候开始可靠。</summary>
    private static async Task WarmUpAsync(SherpaStreamingAsr preview)
    {
        var clock = Stopwatch.StartNew();
        var ok = await preview.WarmUpAsync().ConfigureAwait(false);
        var ms = clock.ElapsedMilliseconds;

        Log.Info("语音宿主：本地流式预览" + (ok ? "就绪" : "加载失败") + "（模型加载 " + ms + " ms）");
        VoiceCommand.EmitEvent("ready", new Dictionary<string, object?> { ["ms"] = ok ? ms : -1 });
    }
}
