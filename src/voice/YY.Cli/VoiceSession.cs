using System.Diagnostics;
using YY.Core.Config;
using YY.Core.Diagnostics;
using YY.Core.Speech;
using YY.Interop;
using YY.Speech.Local;

namespace YY.Cli;

/// <summary>
/// 一句语音的选项。<c>once</c> 解析一次用一次；<c>host</c> 启动时解析一次、每句复用
/// （所以 host 的选项是进程级的，不能在两句之间改）。
/// </summary>
internal sealed class VoiceOptions
{
    public bool UseGate { get; private set; } = true;

    public bool Json { get; private set; } = true;

    /// <summary>是否加载本地流式模型（实时草稿）。没有模型时自动为 false。</summary>
    public bool Preview { get; private set; } = true;

    public int SilenceMs { get; private set; } = 1200;

    public int MaxMs { get; private set; } = 30000;

    public int NoSpeechMs { get; private set; } = 8000;

    public int MinSpeechMs { get; private set; } = 600;

    public string? AppId { get; private set; }

    /// <summary>--key 的值；null 表示走环境变量 / secrets.bin。</summary>
    public string? KeyOverride { get; private set; }

    public static VoiceOptions Parse(string[] args, YySettings settings)
    {
        var opt = new VoiceOptions
        {
            UseGate = !args.Contains("--no-gate") && settings.SpeechVoiceGate,
            Json = !args.Contains("--no-json"),
            Preview = !args.Contains("--no-preview"),
            AppId = CliArgs.Value(args, "--app"),
            KeyOverride = CliArgs.Value(args, "--key"),
        };

        opt.SilenceMs = Num(args, "--silence-ms", 1200, 200, 10000);
        opt.MaxMs = Num(args, "--max-ms", 30000, 2000, 120000);
        opt.NoSpeechMs = Num(args, "--no-speech-ms", 8000, 1000, 30000);

        // 600 ms 而不是 300：现场实测房间瞬时噪声能被判定成「语音 400 ms」，
        // 于是把一句噪声送去识别、还发进了对话（2026-12-08 23:59 自检撞到）。
        // 600 ms 仍容得下「几点了」这种短句，但挡掉大部分敲键盘 / 挪椅子的瞬态。
        opt.MinSpeechMs = Num(args, "--min-speech-ms", 600, 200, 10000);

        return opt;
    }

    private static int Num(string[] args, string name, int fallback, int min, int max)
    {
        var raw = CliArgs.Value(args, name);

        if (raw is null || !int.TryParse(raw, out var parsed))
        {
            return fallback;
        }

        return Math.Clamp(parsed, min, max);
    }
}

/// <summary>
/// 一句语音的完整流程：录音 → 结束判定 → 本地定稿 → 云端识别 → 回执。
///
/// <see cref="VoiceCommand"/> 的 once / host 两种形态都只做"进程与管道"的事，
/// 这里的代码对两种形态一无所知 —— 所以 host 常驻时每句的行为与 once 完全一致。
///
/// ── 为什么 <see cref="Preview"/> 由外面传进来 ───────────────
/// once 自己 new 一个（用完就释放）；host 在进程启动时 new 一个、**所有句子共用**
/// （模型只加载一次）。每句开头都要 <c>Reset()</c>：上一句的解码队列已经
/// CompleteAdding，直接 Push 会抛异常。
/// </summary>
internal sealed class VoiceSession
{
    private readonly VoiceOptions _opt;
    private readonly YySettings _settings;
    private readonly SherpaStreamingAsr? _preview;
    private readonly Func<bool> _stopRequested;
    private readonly Func<bool> _cancelRequested;

    public VoiceSession(
        VoiceOptions opt,
        YySettings settings,
        SherpaStreamingAsr? preview,
        Func<bool> stopRequested,
        Func<bool> cancelRequested)
    {
        _opt = opt;
        _settings = settings;
        _preview = preview;
        _stopRequested = stopRequested;
        _cancelRequested = cancelRequested;
    }

    /// <summary>跑完这一句。返回值就是打到 stdout 的那一行 JSON 的内容（调用方负责 Emit）。</summary>
    public Dictionary<string, object?> Run()
    {
        // host：模型常驻，这句开一轮新的解码（上一轮的队列已 CompleteAdding，不能再 Push）。
        // once：模型多半还没加载完，Reset 是空操作，由 Push 在加载完成后的第一块上补起一轮。
        _preview?.Reset();

        if (!VoiceCommand.TryGetKey(_opt.KeyOverride, out var key, out var keyDetail))
        {
            Log.Warn("语音输入：没有可用 Key（" + keyDetail + "）");
            return VoiceCommand.Fail("no-key", keyDetail);
        }

        var silenceMs = _opt.SilenceMs;
        var maxMs = _opt.MaxMs;
        var rule = new VoiceStopRule(silenceMs, maxMs, _opt.NoSpeechMs);

        // ── 采集 ──
        var sync = new object();
        var raw = new List<byte[]>();
        var gated = new List<byte[]>();
        var lastVoiceAt = 0L;
        var heardSpeech = false;
        var peakRms = 0.0;
        string? failed = null;

        using var capture = new AudioCapture { EnableEchoCancellation = _settings.SpeechEchoCancellation };

        capture.Failed += reason =>
        {
            lock (sync)
            {
                failed ??= reason;
            }
        };

        var gate = new VoiceGate(AudioCapture.ChunkMs);
        var clock = Stopwatch.StartNew();

        capture.Data += chunk =>
        {
            // ⚠️ 这两行必须在 gating **之前**：静音块、被门限挡掉的块也要驱动波浪动画。
            // 第一版放在 lock 之后，结果那些块早退（return）了 —— 一句 3 秒的静音录音，
            // 宿主一个电平事件都收不到（实测 evt 行数 = 0）。
            VoiceCommand.EmitEvent("level", "rms", Math.Round(chunk.Rms, 4));
            _preview?.Push(chunk.Pcm16);

            lock (sync)
            {
                raw.Add(chunk.Pcm16);

                if (chunk.Rms > peakRms)
                {
                    peakRms = chunk.Rms;
                }

                // 就算 --no-gate（不裁音频），也要过一遍门限来判断"开口了没有 / 什么时候静下来"，
                // 否则结束条件无从判断。裁不裁只影响送识别的字节。
                var accepted = gate.Accept(chunk.Pcm16, chunk.Rms);

                if (accepted)
                {
                    heardSpeech = true;
                    lastVoiceAt = clock.ElapsedMilliseconds;
                }

                if (!_opt.UseGate)
                {
                    gated.Add(chunk.Pcm16);
                    return;
                }

                if (!accepted)
                {
                    return;
                }

                if (gate.TakePreRollOnce(out var preRoll))
                {
                    gated.AddRange(preRoll);
                }

                gated.Add(chunk.Pcm16);
            }
        };

        Log.Info("语音输入：开始录音（上限 " + maxMs + "ms，静音结束 " + silenceMs + "ms）");
        capture.Start();

        // ── 等待结束条件 ──
        var reason = VoiceStopRule.StopReason.None;

        while (true)
        {
            Thread.Sleep(40);

            lock (sync)
            {
                if (failed is not null)
                {
                    break;
                }
            }

            if (_cancelRequested() || _stopRequested())
            {
                break;
            }

            reason = rule.Tick(clock.ElapsedMilliseconds, heardSpeech, lastVoiceAt);

            if (reason != VoiceStopRule.StopReason.None)
            {
                break;
            }
        }

        capture.Stop();
        clock.Stop();

        // ── 本地定稿（预览 → 可用的最终文本；云端失败时就是它兜底）──
        string? localText = null;

        if (_preview is not null)
        {
            try
            {
                localText = _preview.FinishAsync(TimeSpan.FromSeconds(2)).GetAwaiter().GetResult();
                Log.Info("语音输入：本地定稿 " + (localText?.Length ?? 0) + " 字");
            }
            catch (Exception ex)
            {
                Log.Warn("语音输入：本地定稿失败 —— " + ex.GetType().Name + "：" + ex.Message);
            }
        }

        var cancelRequested = _cancelRequested();

        if (cancelRequested)
        {
            Log.Info("语音输入：被调用方取消");
            return VoiceCommand.Fail("cancelled", "调用方发了 cancel");
        }

        string? captureError;

        lock (sync)
        {
            captureError = failed;
        }

        if (captureError is not null)
        {
            return VoiceCommand.Fail("capture-failed", captureError);
        }

        var speechMs = gate.SpeechMs;

        // ── 兜底：VAD 说"没听到"，但电平明显高于底噪 → 仍然送去识别 ──
        // 语音输入里"漏掉一句"比"多花一次配额"严重得多：远端麦克风、说话偏轻、
        // 或者房间底噪把门限抬高了，都会让门限判成静音（实测就栽在这）。
        // 只在**电平确实不低**时才兜底，纯静音不会被送去识别。
        var voiceLevelOk = peakRms >= Math.Max(gate.Threshold * 0.8, 0.02);

        Log.Info("语音输入：VAD 底噪=" + gate.NoiseFloor.ToString("F4")
                 + " 门限=" + gate.Threshold.ToString("F4")
                 + " 峰值=" + peakRms.ToString("F4")
                 + " 说话段=" + speechMs + "ms 丢弃=" + gate.DroppedMs + "ms");

        if (!heardSpeech || speechMs < _opt.MinSpeechMs)
        {
            if (!voiceLevelOk)
            {
                var failReason = heardSpeech ? "too-short" : "no-speech";
                Log.Info("语音输入：" + (heardSpeech ? "说话太短" : "没听到语音")
                         + "（" + clock.ElapsedMilliseconds + "ms，峰值 " + peakRms.ToString("F4") + " 未过门限）");
                return VoiceCommand.Fail(failReason, "峰值 " + peakRms.ToString("F3") + "，门限 " + gate.Threshold.ToString("F3"));
            }

            Log.Warn("语音输入：VAD 没判到语音，但峰值 " + peakRms.ToString("F4")
                     + " 高于门限 —— 整段送去识别（宁可多花一次配额，也不要漏掉这句）");
        }

        byte[] pcm;

        lock (sync)
        {
            pcm = Concat(voiceLevelOk && !heardSpeech ? raw : (gated.Count > 0 ? gated : raw));
        }

        var audioMs = pcm.Length * 1000 / (AudioCapture.SampleRate * 2);
        var manualStop = _stopRequested();
        var stopReason = manualStop ? "manual" : VoiceCommand.ReasonText(reason);

        Log.Info("语音输入：录音结束（" + stopReason + "，" + audioMs + "ms，语音 " + speechMs + "ms）");

        // ── 识别 ──
        var asrResult = Transcribe(key, pcm, audioMs, out var appId, out var asrMs, out var asrError);

        var source = "qianfan";

        // 云端没拿到文本时，本地流式定稿兜底 —— 识别链路失败不该让用户白说一句
        if (string.IsNullOrEmpty(asrResult))
        {
            if (!string.IsNullOrEmpty(localText))
            {
                Log.Warn("语音输入：云端没拿到文本（" + (asrError.Length > 0 ? asrError : "空串") + "），回退本地定稿");
                asrResult = localText;
                source = "local";
            }
            else
            {
                Log.Warn("语音输入：识别失败 —— " + asrError);

                return new Dictionary<string, object?>
                {
                    ["ok"] = false,
                    ["reason"] = "asr-failed",
                    ["detail"] = asrError,
                    ["audioMs"] = audioMs,
                    ["appId"] = appId,
                };
            }
        }

        Log.Info("语音输入：完成 chars=" + asrResult.Length + " asr=" + asrMs + "ms");
        Log.Info("语音输入：文本 " + asrResult);

        return new Dictionary<string, object?>
        {
            ["ok"] = true,
            ["text"] = asrResult,
            ["audioMs"] = audioMs,
            ["speechMs"] = speechMs,
            ["peakRms"] = Math.Round(peakRms, 4),
            ["threshold"] = Math.Round(gate.Threshold, 4),
            ["noiseFloor"] = Math.Round(gate.NoiseFloor, 4),
            ["asrMs"] = asrMs,
            ["reason"] = stopReason,
            ["source"] = source,
            ["appId"] = appId,
        };
    }

    /// <summary>识别（失败重试一次：服务端偶发超时/退化，重试的成本远低于让用户重说）。</summary>
    private string? Transcribe(string key, byte[] pcm, int audioMs, out string? appId, out long asrMs, out string error)
    {
        asrMs = 0;
        error = string.Empty;

        // 超时按音频长度自适应 8~12 s（与 YY.App 同一条口径）
        var timeout = TimeSpan.FromMilliseconds(Math.Clamp(8000 + audioMs / 10, 8000, 12000));
        using var asr = new QianfanAsr(key, timeout);

        appId = _opt.AppId;

        if (string.IsNullOrWhiteSpace(appId))
        {
            appId = _settings.SpeechAppId;
        }

        try
        {
            if (string.IsNullOrWhiteSpace(appId))
            {
                var apps = asr.ListAppsAsync().GetAwaiter().GetResult();
                appId = apps.FirstOrDefault().Id;
            }
        }
        catch (Exception ex)
        {
            error = "取 app_id 失败：" + ex.Message;
            return null;
        }

        if (string.IsNullOrWhiteSpace(appId))
        {
            error = "账号下没有可用应用（先用 --app 指定一个）";
            return null;
        }

        var clock = Stopwatch.StartNew();
        Exception? last = null;

        for (var attempt = 1; attempt <= 2; attempt++)
        {
            try
            {
                var text = asr.TranscribeAsync(appId, pcm).GetAwaiter().GetResult();
                asrMs = clock.ElapsedMilliseconds;
                return text.Trim();
            }
            catch (Exception ex)
            {
                last = ex;
                asrMs = clock.ElapsedMilliseconds;

                if (attempt == 1)
                {
                    Log.Warn("语音输入：识别第 1 次失败，重试 —— " + ex.Message);
                }
            }
        }

        error = "识别失败：" + (last?.Message ?? "未知");
        return null;
    }

    private static byte[] Concat(List<byte[]> blocks)
    {
        var total = blocks.Sum(b => b.Length);
        var pcm = new byte[total];
        var offset = 0;

        foreach (var block in blocks)
        {
            Buffer.BlockCopy(block, 0, pcm, offset, block.Length);
            offset += block.Length;
        }

        return pcm;
    }
}
