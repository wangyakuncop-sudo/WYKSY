using System.Diagnostics;
using System.Text;
using YY.Core.Config;
using YY.Core.Speech;
using YY.Speech.Local;

namespace YY.Cli;

/// <summary>
/// 本地流式识别自检：把一段 WAV 喂给 sherpa-onnx（与 YY.App 用的是同一个实现）。
///
///   yy asr local &lt;wav&gt; [--model-dir &lt;目录&gt;] [--no-hotwords]
///
/// 用途：不用开整个 App 就能确认"模型在不在、native 能不能加载、识别效果如何"。
/// </summary>
internal static class LocalAsrCommand
{
    public static int Run(string[] args)
    {
        Console.OutputEncoding = Encoding.UTF8;

        string? wav = null;
        string? modelDir = null;
        var noHotwords = false;

        for (var i = 0; i < args.Length; i++)
        {
            if (args[i] == "--model-dir" && i + 1 < args.Length)
            {
                modelDir = args[++i];
                continue;
            }

            if (args[i] == "--no-hotwords")
            {
                noHotwords = true;
                continue;
            }

            if (args[i].StartsWith('-'))
            {
                continue;
            }

            wav ??= args[i];
        }

        if (string.IsNullOrWhiteSpace(wav))
        {
            Console.Error.WriteLine("用法：yy asr local <wav> [--model-dir <目录>]");
            return 2;
        }

        var dir = ModelLocator.Find(modelDir);

        if (dir is null)
        {
            Console.Error.WriteLine("本地模型未就位：" + YyPaths.ModelsDir);
            Console.Error.WriteLine("可用 --model-dir <目录> 或环境变量 YY_ASR_MODEL_DIR 指定。");
            return 1;
        }

        var pcm = WavPcm.Load(wav).ToRealtimeFormat();

        Console.WriteLine("模型目录：" + dir);
        Console.WriteLine($"音频：{pcm.SampleRate} Hz / {pcm.DurationMs} ms / {pcm.Pcm16.Length} 字节");

        using var asr = new SherpaStreamingAsr(noHotwords ? null : HotwordList.Build());

        var warm = Stopwatch.StartNew();
        var ready = asr.WarmUpAsync().GetAwaiter().GetResult();
        warm.Stop();

        Console.WriteLine($"预热：{(ready ? "成功" : "失败")}（{warm.ElapsedMilliseconds} ms）");

        if (!ready || !asr.IsAvailable)
        {
            Console.Error.WriteLine("本地识别器不可用（模型损坏，或 onnxruntime / sherpa-onnx native 缺失）。");
            return 1;
        }

        var run = new Stopwatch();
        long firstPreview = -1;
        asr.Partial += text =>
        {
            if (firstPreview < 0)
            {
                firstPreview = run.ElapsedMilliseconds;
                Console.Error.WriteLine("  [预览 +" + firstPreview + "ms] " + text);
            }
            else
            {
                Console.Error.WriteLine("  [预览] " + text);
            }
        };
        run.Restart();
        asr.Reset();

        // 100 ms 一块，与真实采集的节奏一致
        const int chunk = 3200;

        for (var off = 0; off < pcm.Pcm16.Length; off += chunk)
        {
            var len = Math.Min(chunk, pcm.Pcm16.Length - off);
            asr.Push(pcm.Pcm16.AsSpan(off, len));
            Thread.Sleep(20);
        }

        var sw = Stopwatch.StartNew();
        var text = asr.FinishAsync(TimeSpan.FromSeconds(3)).GetAwaiter().GetResult();
        sw.Stop();

        Console.WriteLine($"首字（{firstPreview} ms）/ 定稿（{sw.ElapsedMilliseconds} ms）：{(text.Length == 0 ? "(空)" : text)}");

        return text.Length > 0 ? 0 : 1;
    }
}
