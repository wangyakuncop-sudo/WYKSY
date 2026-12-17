using System.Diagnostics;
using System.Text;
using YY.Core.Speech;
using YY.Interop;

namespace YY.Cli;

/// <summary>
/// 麦克风采集验证：录 N 秒，打印电平曲线，并可选存成 WAV。
///
/// 存在的理由：WASAPI 这条路「能初始化」不等于「能出声」——
/// 采样率回落、蓝牙耳麦、静音包标志位，任何一个出问题都是「录到了但全是 0」。
/// 只跑代码看不出来，必须真的录一次，用 RMS 曲线说话。
/// </summary>
internal static class MicCommand
{
    public static int Run(string[] args)
    {
        Console.OutputEncoding = Encoding.UTF8;

        var seconds = 3;

        foreach (var arg in CliArgs.Positionals(args))
        {
            if (int.TryParse(arg, out var parsed) && parsed > 0)
            {
                seconds = Math.Min(parsed, 60);
            }
        }

        var outPath = CliArgs.Value(args, "--out");

        Console.WriteLine("默认麦克风：" + (AudioCapture.DefaultDeviceName() is { Length: > 0 } name ? name : "（未找到）"));

        var chunks = new List<byte[]>();
        var levels = new List<double>();
        var gate = new object();

        // --gate：用真实麦克风数据跑 VoiceGate，看它在当前环境下的底噪/门限/丢弃量
        var useGate = args.Contains("--gate");
        var voiceGate = useGate ? new VoiceGate(AudioCapture.ChunkMs) : null;
        var gatedChunks = new List<byte[]>();

        // --aec：开系统回声消除 + 噪声抑制，用来验证驱动是否真的支持（EchoCancellationActive 会如实报告）
        var aec = args.Contains("--aec");
        using var capture = new AudioCapture { EnableEchoCancellation = aec };

        capture.Failed += reason =>
        {
            Console.WriteLine("✗ " + reason);
        };

        capture.Data += chunk =>
        {
            lock (gate)
            {
                chunks.Add(chunk.Pcm16);
                levels.Add(chunk.Rms);

                if (voiceGate is not null && voiceGate.Accept(chunk.Pcm16, chunk.Rms))
                {
                    if (voiceGate.TakePreRollOnce(out var pre))
                    {
                        gatedChunks.AddRange(pre);
                    }

                    gatedChunks.Add(chunk.Pcm16);
                }
            }
        };

        var sw = Stopwatch.StartNew();

        capture.Start();

        Console.WriteLine("录音 " + seconds + " 秒……（请说话）");

        if (aec)
        {
            Console.WriteLine("回声消除：" + (capture.EchoCancellationActive ? "已启用（系统 AEC + NS）" : "未生效（驱动不支持）"));
        }

        while (sw.Elapsed.TotalSeconds < seconds)
        {
            Thread.Sleep(100);
        }

        capture.Stop();

        List<double> snapshot;
        List<byte[]> audio;

        lock (gate)
        {
            snapshot = levels.ToList();
            audio = chunks.ToList();
        }

        var bytes = audio.Sum(c => c.Length);

        if (voiceGate is not null)
        {
            Console.WriteLine("VAD：底噪=" + voiceGate.NoiseFloor.ToString("F4")
                              + " 门限=" + voiceGate.Threshold.ToString("F4")
                              + " 说话段=" + voiceGate.SpeechMs + "ms 丢弃=" + voiceGate.DroppedMs + "ms"
                              + " 保留块=" + gatedChunks.Count + "/" + audio.Count);
        }

        var peak = snapshot.Count > 0 ? snapshot.Max() : 0;
        var avg = snapshot.Count > 0 ? snapshot.Average() : 0;
        var voiced = snapshot.Count(l => l > 0.01);

        Console.WriteLine();
        Console.WriteLine("块数：" + snapshot.Count + "（每块 100 ms）");
        Console.WriteLine("字节：" + bytes + " → 时长约 " + (bytes / 2 * 1000 / AudioCapture.SampleRate) + " ms");
        Console.WriteLine("峰值 RMS：" + peak.ToString("F4") + "，均值：" + avg.ToString("F4"));
        Console.WriteLine("有声块：" + voiced + " / " + snapshot.Count);

        // 用字符画一条 40 格的柱状电平，肉眼判断有没有声音/有没有削顶
        Console.WriteLine("电平曲线：");

        foreach (var level in snapshot)
        {
            var bars = (int)Math.Round(Math.Min(1.0, level * 4) * 40);
            Console.WriteLine("  " + new string('#', bars).PadRight(40, '.') + " " + level.ToString("F3"));
        }

        if (outPath is { Length: > 0 })
        {
            WriteWav(outPath, audio);
            Console.WriteLine("已写入：" + outPath);
        }

        return bytes > 0 ? 0 : 1;
    }

    private static void WriteWav(string path, List<byte[]> chunks)
    {
        var pcm = new byte[chunks.Sum(c => c.Length)];
        var offset = 0;

        foreach (var chunk in chunks)
        {
            Buffer.BlockCopy(chunk, 0, pcm, offset, chunk.Length);
            offset += chunk.Length;
        }

        using var file = new FileStream(path, FileMode.Create, FileAccess.Write);
        using var writer = new BinaryWriter(file);

        writer.Write(Encoding.ASCII.GetBytes("RIFF"));
        writer.Write(36 + pcm.Length);
        writer.Write(Encoding.ASCII.GetBytes("WAVEfmt "));
        writer.Write(16);
        writer.Write((ushort)1);
        writer.Write((ushort)1);
        writer.Write(AudioCapture.SampleRate);
        writer.Write(AudioCapture.SampleRate * 2);
        writer.Write((ushort)2);
        writer.Write((ushort)16);
        writer.Write(Encoding.ASCII.GetBytes("data"));
        writer.Write(pcm.Length);
        writer.Write(pcm);
    }
}
