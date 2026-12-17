using System.Buffers.Binary;
using System.IO;

namespace YY.Core.Speech;

/// <summary>
/// 一个已归一化的 PCM 片段：**16 bit 单声道小端**。
///
/// 为什么归一化到 16 bit 单声道：几乎所有云端语音识别都吃这个格式，
/// 而 Windows 麦克风给出的可能是 32 bit float / 双声道 / 48 kHz。
/// 归一化只做一次，后面谁都不用再关心这些差异。
/// </summary>
public sealed class WavPcm
{
    public WavPcm(byte[] pcm16, int sampleRate)
    {
        Pcm16 = pcm16;
        SampleRate = sampleRate;
    }

    /// <summary>16 bit 单声道小端 PCM。</summary>
    public byte[] Pcm16 { get; }

    public int SampleRate { get; }

    public int Samples => Pcm16.Length / 2;

    public int DurationMs => SampleRate <= 0 ? 0 : (int)(Samples * 1000L / SampleRate);

    /// <summary>从文件读 WAV（只支持未压缩 PCM）。</summary>
    public static WavPcm Load(string path) => Load(File.ReadAllBytes(path));

    /// <summary>
    /// 解析 WAV 字节。支持 8/16/24/32 bit 与 32 bit float、单双声道，
    /// 统一转成 16 bit 单声道。**不做重采样**（见 <see cref="ToRate"/>）。
    /// </summary>
    public static WavPcm Load(byte[] bytes)
    {
        if (bytes.Length < 44 || !IsRiff(bytes))
        {
            throw new InvalidDataException("不是合法的 WAV 文件（缺少 RIFF/WAVE 头）");
        }

        var channels = 1;
        var rate = 16000;
        var bits = 16;
        var isFloat = false;
        var dataOffset = -1;
        var dataLength = 0;

        var pos = 12;

        while (pos + 8 <= bytes.Length)
        {
            var id = System.Text.Encoding.ASCII.GetString(bytes, pos, 4);
            var size = (int)BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(pos + 4, 4));
            var body = pos + 8;

            if (id == "fmt ")
            {
                var format = BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(body, 2));
                channels = BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(body + 2, 2));
                rate = (int)BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(body + 4, 4));
                bits = BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(body + 14, 2));

                // 1 = PCM，3 = IEEE float，0xFFFE = 扩展格式（看子格式）
                isFloat = format == 3;

                if (format == 0xFFFE && size >= 26)
                {
                    var sub = BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(body + 24, 2));
                    isFloat = sub == 3;
                }
            }
            else if (id == "data")
            {
                dataOffset = body;
                dataLength = Math.Min(size, bytes.Length - body);
                break;
            }

            pos = body + size + (size & 1);
        }

        if (dataOffset < 0 || dataLength <= 0)
        {
            throw new InvalidDataException("WAV 里没有 data 块");
        }

        var pcm = ToMono16(bytes.AsSpan(dataOffset, dataLength), channels, bits, isFloat);
        return new WavPcm(pcm, rate);
    }

    /// <summary>重采样到目标采样率（线性插值，够 ASR 用；不做高质量 SRC）。</summary>
    public WavPcm ToRate(int targetRate)
    {
        if (targetRate <= 0)
        {
            throw new ArgumentOutOfRangeException(nameof(targetRate));
        }

        if (targetRate == SampleRate)
        {
            return this;
        }

        var srcCount = Samples;
        var dstCount = (int)((long)srcCount * targetRate / SampleRate);
        var dst = new byte[dstCount * 2];
        var ratio = (double)SampleRate / targetRate;

        for (var i = 0; i < dstCount; i++)
        {
            var source = i * ratio;
            var i0 = (int)source;

            if (i0 >= srcCount - 1)
            {
                i0 = Math.Max(0, srcCount - 1);
            }

            var i1 = Math.Min(i0 + 1, srcCount - 1);
            var frac = source - i0;

            var s0 = BinaryPrimitives.ReadInt16LittleEndian(Pcm16.AsSpan(i0 * 2, 2));
            var s1 = BinaryPrimitives.ReadInt16LittleEndian(Pcm16.AsSpan(i1 * 2, 2));
            var v = (short)Math.Clamp(s0 + ((s1 - s0) * frac), short.MinValue, short.MaxValue);

            BinaryPrimitives.WriteInt16LittleEndian(dst.AsSpan(i * 2, 2), v);
        }

        return new WavPcm(dst, targetRate);
    }

    /// <summary>按 16 kHz 归一化（实时识别接口的推荐格式）。</summary>
    public WavPcm ToRealtimeFormat() => ToRate(AsrProtocol.DefaultSampleRate);

    /// <summary>打包成标准 44 字节头的 WAV 字节（16 bit 单声道 PCM）。</summary>
    public byte[] ToWav()
    {
        var result = new byte[44 + Pcm16.Length];
        var span = result.AsSpan();

        System.Text.Encoding.ASCII.GetBytes("RIFF").CopyTo(span);
        BinaryPrimitives.WriteInt32LittleEndian(span[4..], 36 + Pcm16.Length);
        System.Text.Encoding.ASCII.GetBytes("WAVE").CopyTo(span[8..]);
        System.Text.Encoding.ASCII.GetBytes("fmt ").CopyTo(span[12..]);
        BinaryPrimitives.WriteInt32LittleEndian(span[16..], 16);
        BinaryPrimitives.WriteInt16LittleEndian(span[20..], 1);                    // PCM
        BinaryPrimitives.WriteInt16LittleEndian(span[22..], 1);                    // 单声道
        BinaryPrimitives.WriteInt32LittleEndian(span[24..], SampleRate);
        BinaryPrimitives.WriteInt32LittleEndian(span[28..], SampleRate * 2);       // 字节率
        BinaryPrimitives.WriteInt16LittleEndian(span[32..], 2);                    // 块对齐
        BinaryPrimitives.WriteInt16LittleEndian(span[34..], 16);                   // 位深
        System.Text.Encoding.ASCII.GetBytes("data").CopyTo(span[36..]);
        BinaryPrimitives.WriteInt32LittleEndian(span[40..], Pcm16.Length);
        Pcm16.CopyTo(span[44..]);

        return result;
    }

    private static bool IsRiff(byte[] b) =>
        b[0] == 'R' && b[1] == 'I' && b[2] == 'F' && b[3] == 'F'
        && b[8] == 'W' && b[9] == 'A' && b[10] == 'V' && b[11] == 'E';

    private static byte[] ToMono16(ReadOnlySpan<byte> data, int channels, int bits, bool isFloat)
    {
        if (channels < 1)
        {
            channels = 1;
        }

        var frames = data.Length / (channels * (bits / 8));
        var mono = new byte[frames * 2];

        for (var f = 0; f < frames; f++)
        {
            double sum = 0;

            for (var c = 0; c < channels; c++)
            {
                var offset = (f * channels + c) * (bits / 8);
                sum += ReadSample(data, offset, bits, isFloat);
            }

            var v = (short)Math.Clamp(sum / channels, short.MinValue, short.MaxValue);
            BinaryPrimitives.WriteInt16LittleEndian(mono.AsSpan(f * 2, 2), v);
        }

        return mono;
    }

    private static double ReadSample(ReadOnlySpan<byte> data, int offset, int bits, bool isFloat)
    {
        switch (bits)
        {
            case 8:
                return (data[offset] - 128) * 256.0;

            case 16:
                return BinaryPrimitives.ReadInt16LittleEndian(data.Slice(offset, 2));

            case 24:
            {
                var v = data[offset] | (data[offset + 1] << 8) | (data[offset + 2] << 16);

                if ((v & 0x800000) != 0)
                {
                    v -= 0x1000000;
                }

                return v / 256.0;
            }

            case 32 when isFloat:
                return BinaryPrimitives.ReadSingleLittleEndian(data.Slice(offset, 4)) * short.MaxValue;

            case 32:
                return BinaryPrimitives.ReadInt32LittleEndian(data.Slice(offset, 4)) / 65536.0;

            default:
                throw new InvalidDataException("不支持的位深：" + bits);
        }
    }
}
