using System.Buffers.Binary;
using System.Text;
using YY.Core.Speech;

namespace YY.Core.Tests;

/// <summary>
/// WAV → 16 bit 单声道 PCM 的归一化（WavPcm）。
///
/// 所有 WAV 字节都在测试里手工拼（44 字节头 + 数据），不读任何外部文件：
/// 换一台机器、换一个工作目录，结果必须完全一样。
/// </summary>
[TestGroup("WAV 归一化")]
public class WavPcmTests
{
    [Test]
    public void SixteenBitMonoLoadsAsIs()
    {
        var src = Ramp(1600);
        var pcm = WavPcm.Load(BuildWav(Pcm16(src), 1, 16000, 16));

        Assert.Equal(1600, pcm.Samples);
        Assert.Equal(16000, pcm.SampleRate);
        Assert.Equal(100, pcm.DurationMs, "1600 个 16 kHz 采样 = 100 ms");

        var read = new short[pcm.Samples];

        for (var i = 0; i < read.Length; i++)
        {
            read[i] = ReadSample16(pcm, i);
        }

        Assert.SequenceEqual(src, read, "16 bit 单声道应逐采样原样通过");
    }

    [Test]
    public void DurationMsRoundsDown()
    {
        var pcm = WavPcm.Load(BuildWav(Pcm16(Ramp(1000)), 1, 16000, 16));

        Assert.Equal(62, pcm.DurationMs, "1000/16000 s = 62.5 ms，取整不四舍五入");
    }

    [Test]
    public void FortyEightKhzIsResampledToOneThirdOfSamples()
    {
        var src = Ramp(4800);
        var pcm = WavPcm.Load(BuildWav(Pcm16(src), 1, 48000, 16));

        Assert.Equal(4800, pcm.Samples);
        Assert.Equal(48000, pcm.SampleRate);
        Assert.Equal(100, pcm.DurationMs);

        var realtime = pcm.ToRealtimeFormat();

        Assert.Equal(16000, realtime.SampleRate, "实时识别接口要 16 kHz");
        Assert.Equal(1600, realtime.Samples);
        Assert.True(Math.Abs(realtime.Samples - src.Length / 3.0) <= 1,
            "降采样后采样数应为原来的 1/3，实际 " + realtime.Samples);
    }

    [Test]
    public void ResampleKeepsDuration()
    {
        var pcm = WavPcm.Load(BuildWav(Pcm16(Ramp(4800)), 1, 48000, 16));

        Assert.Equal(pcm.DurationMs, pcm.ToRealtimeFormat().DurationMs, "改采样率不能改时长");
    }

    [Test]
    public void ResampleToCustomRateKeepsDuration()
    {
        var pcm = WavPcm.Load(BuildWav(Pcm16(Ramp(8000)), 1, 16000, 16));

        var half = pcm.ToRate(8000);

        Assert.Equal(8000, half.SampleRate);
        Assert.Equal(4000, half.Samples);
        Assert.Equal(500, half.DurationMs);
    }

    [Test]
    public void SameRateReturnsEquivalentPcm()
    {
        var pcm = WavPcm.Load(BuildWav(Pcm16(Ramp(1600)), 1, 16000, 16));

        var same = pcm.ToRate(16000);

        Assert.Equal(16000, same.SampleRate);
        Assert.Equal(pcm.Samples, same.Samples);
        Assert.Equal(pcm.DurationMs, same.DurationMs);
    }

    [Test]
    public void StereoIsDownmixedToHalfTheSamples()
    {
        var frames = 1600;
        var interleaved = new byte[frames * 4];

        for (var f = 0; f < frames; f++)
        {
            var v = (short)(f % 200 - 100);
            BinaryPrimitives.WriteInt16LittleEndian(interleaved.AsSpan(f * 4, 2), v);
            BinaryPrimitives.WriteInt16LittleEndian(interleaved.AsSpan(f * 4 + 2, 2), v);
        }

        var pcm = WavPcm.Load(BuildWav(interleaved, 2, 16000, 16));

        Assert.Equal(frames, pcm.Samples, "双声道 3200 个采样下混成 1600 个单声道采样");
        Assert.Equal(100, pcm.DurationMs);
    }

    [Test]
    public void StereoDownmixAveragesBothChannels()
    {
        var interleaved = new byte[2 * 4];
        BinaryPrimitives.WriteInt16LittleEndian(interleaved.AsSpan(0, 2), 1000);
        BinaryPrimitives.WriteInt16LittleEndian(interleaved.AsSpan(2, 2), 2000);
        BinaryPrimitives.WriteInt16LittleEndian(interleaved.AsSpan(4, 2), -1000);
        BinaryPrimitives.WriteInt16LittleEndian(interleaved.AsSpan(6, 2), -2000);

        var pcm = WavPcm.Load(BuildWav(interleaved, 2, 16000, 16));

        Assert.Equal(2, pcm.Samples);
        Assert.Equal((short)1500, ReadSample16(pcm, 0), "两声道的均值");
        Assert.Equal((short)-1500, ReadSample16(pcm, 1));
    }

    [Test]
    public void EightBitMonoIsCenteredAt128()
    {
        var data = new byte[] { 0x80, 0x00, 0xFF };

        var pcm = WavPcm.Load(BuildWav(data, 1, 16000, 8));

        Assert.Equal(3, pcm.Samples);
        Assert.Equal((short)0, ReadSample16(pcm, 0), "8 bit 是无符号、128 为中点");
        Assert.Equal(short.MinValue, ReadSample16(pcm, 1));
        Assert.Equal((short)32512, ReadSample16(pcm, 2), "127 * 256");
    }

    [Test]
    public void Float32IsScaledToSixteenBit()
    {
        var data = PcmFloat(0.5f, -0.5f, 1.0f);

        var pcm = WavPcm.Load(BuildWav(data, 1, 16000, 32, format: 3));

        Assert.Equal(3, pcm.Samples);
        Assert.Equal((short)16383, ReadSample16(pcm, 0));
        Assert.Equal((short)-16383, ReadSample16(pcm, 1));
        Assert.Equal(short.MaxValue, ReadSample16(pcm, 2), "满量程不能被截成 32768 溢出");
    }

    [Test]
    public void ResampleRejectsNonPositiveRate()
    {
        var pcm = WavPcm.Load(BuildWav(Pcm16(Ramp(16)), 1, 16000, 16));

        var zero = Catch<ArgumentOutOfRangeException>(() => pcm.ToRate(0));

        Assert.True(zero is not null, "目标采样率为 0 必须抛 ArgumentOutOfRangeException，而不是除零");
    }

    [Test]
    public void TruncatedBufferThrows()
    {
        Assert.True(Catch<InvalidDataException>(() => WavPcm.Load(new byte[10])) is not null);
    }

    [Test]
    public void MissingRiffMagicThrows()
    {
        Assert.True(Catch<InvalidDataException>(() => WavPcm.Load(new byte[44])) is not null,
            "44 字节全 0 只是长度够，头不是 RIFF/WAVE");
    }

    [Test]
    public void MissingDataChunkThrows()
    {
        var header = BuildWav(Array.Empty<byte>(), 1, 16000, 16);
        var withoutData = header.AsSpan(0, 36).ToArray();

        Assert.True(Catch<InvalidDataException>(() => WavPcm.Load(withoutData)) is not null,
            "只有 fmt 没有 data 块必须报错");
    }

    [Test]
    public void UnsupportedBitDepthThrows()
    {
        var bytes = BuildWav(Pcm16(100, 200), 1, 16000, 12);

        Assert.True(Catch<InvalidDataException>(() => WavPcm.Load(bytes)) is not null);
    }

    [Test]
    public void LoadFromFileMatchesLoadFromBytes()
    {
        var bytes = BuildWav(Pcm16(Ramp(800)), 1, 16000, 16);
        var path = Path.Combine(Path.GetTempPath(), "yy-wav-" + Guid.NewGuid().ToString("N") + ".wav");

        try
        {
            File.WriteAllBytes(path, bytes);

            var pcm = WavPcm.Load(path);

            Assert.Equal(800, pcm.Samples);
            Assert.Equal(16000, pcm.SampleRate);
            Assert.Equal(50, pcm.DurationMs);
        }
        finally
        {
            File.Delete(path);
        }

        Assert.False(File.Exists(path), "临时文件必须清掉，测试不能留垃圾");
    }

    [Test]
    public void EmptyPcmHasZeroDuration()
    {
        Assert.Equal(0, new WavPcm(Array.Empty<byte>(), 16000).DurationMs);
        Assert.Equal(0, new WavPcm(Array.Empty<byte>(), 0).DurationMs, "采样率为 0 时不能除零");
        Assert.Equal(0, new WavPcm(Array.Empty<byte>(), 0).Samples);
    }

    // ── 合成 WAV 的工具（全部在内存里拼字节） ─────────────────────────

    /// <summary>标准 44 字节 WAV 头（RIFF/WAVE/fmt 16/data） + 数据。</summary>
    private static byte[] BuildWav(byte[] data, int channels, int rate, int bits, int format = 1)
    {
        var blockAlign = channels * (bits / 8);
        var bytes = new byte[44 + data.Length];

        Encoding.ASCII.GetBytes("RIFF").CopyTo(bytes, 0);
        BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(4, 4), 36 + data.Length);
        Encoding.ASCII.GetBytes("WAVE").CopyTo(bytes, 8);
        Encoding.ASCII.GetBytes("fmt ").CopyTo(bytes, 12);
        BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(16, 4), 16);
        BinaryPrimitives.WriteInt16LittleEndian(bytes.AsSpan(20, 2), (short)format);
        BinaryPrimitives.WriteInt16LittleEndian(bytes.AsSpan(22, 2), (short)channels);
        BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(24, 4), rate);
        BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(28, 4), rate * blockAlign);
        BinaryPrimitives.WriteInt16LittleEndian(bytes.AsSpan(32, 2), (short)blockAlign);
        BinaryPrimitives.WriteInt16LittleEndian(bytes.AsSpan(34, 2), (short)bits);
        Encoding.ASCII.GetBytes("data").CopyTo(bytes, 36);
        BinaryPrimitives.WriteInt32LittleEndian(bytes.AsSpan(40, 4), data.Length);

        data.CopyTo(bytes, 44);

        return bytes;
    }

    private static byte[] Pcm16(params short[] samples)
    {
        var bytes = new byte[samples.Length * 2];

        for (var i = 0; i < samples.Length; i++)
        {
            BinaryPrimitives.WriteInt16LittleEndian(bytes.AsSpan(i * 2, 2), samples[i]);
        }

        return bytes;
    }

    private static byte[] PcmFloat(params float[] samples)
    {
        var bytes = new byte[samples.Length * 4];

        for (var i = 0; i < samples.Length; i++)
        {
            BinaryPrimitives.WriteSingleLittleEndian(bytes.AsSpan(i * 4, 4), samples[i]);
        }

        return bytes;
    }

    private static short[] Ramp(int count)
    {
        var samples = new short[count];

        for (var i = 0; i < count; i++)
        {
            samples[i] = (short)(i % 200 - 100);
        }

        return samples;
    }

    private static short ReadSample16(WavPcm pcm, int index) =>
        BinaryPrimitives.ReadInt16LittleEndian(pcm.Pcm16.AsSpan(index * 2, 2));

    private static TException? Catch<TException>(Action action)
        where TException : Exception
    {
        try
        {
            action();
        }
        catch (TException ex)
        {
            return ex;
        }

        return null;
    }
}
