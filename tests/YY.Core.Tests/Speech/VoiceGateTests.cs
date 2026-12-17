using YY.Core.Speech;

namespace YY.Core.Tests.Speech;

/// <summary>
/// VoiceGate 的行为钉死：校准、门限、pre-roll、hangover、指标。
/// 这些值直接决定"会不会漏首字"和"会不会把噪音当语音"，必须有测试。
/// </summary>
[TestGroup("语音活动门")]
public sealed class VoiceGateTests
{
    private static byte[] Block() => new byte[3200];

    [Test]
    public void CalibrationBlocksAreDroppedButKeptAsPreRoll()
    {
        var g = new VoiceGate(blockMs: 100);

        // 前 300 ms 校准：全部丢弃，但攒在 pre-roll 里
        for (var i = 0; i < 3; i++)
        {
            Assert.False(g.Accept(Block(), 0.02), "校准期不送识别");
        }

        Assert.True(g.Threshold > 0, "第 3 块结束即完成校准，门限应已算出");
    }

    [Test]
    public void ThresholdIsNoiseFloorTimesSensitivityClamped()
    {
        var g = new VoiceGate(blockMs: 100);

        for (var i = 0; i < 3; i++) g.Accept(Block(), 0.02);   // 底噪 0.02

        Assert.True(Math.Abs(g.NoiseFloor - 0.02) < 1e-9, "底噪 = RMS 的均方根");
        Assert.True(Math.Abs(g.Threshold - 0.06) < 1e-9, "门限 = 底噪 × 3");

        var loud = new VoiceGate(blockMs: 100);
        for (var i = 0; i < 3; i++) loud.Accept(Block(), 0.5);  // 很吵
        Assert.Equal(VoiceGate.MaxThreshold, loud.Threshold, "再吵也不能超过上限");

        var silent = new VoiceGate(blockMs: 100);
        for (var i = 0; i < 3; i++) silent.Accept(Block(), 0.0);
        Assert.Equal(VoiceGate.MinThreshold, silent.Threshold, "再静也不能低于下限，否则一切都被当语音");
    }

    [Test]
    public void SpeechAboveThresholdIsKeptAndPreRollIsHandedBackOnce()
    {
        var g = new VoiceGate(blockMs: 100);

        for (var i = 0; i < 3; i++) g.Accept(Block(), 0.02);    // 校准

        Assert.True(g.Accept(Block(), 0.10), "高于门限 → 保留");
        Assert.True(g.SpeechDetected, "应标记检测到语音");

        var got = g.TakePreRollOnce(out var pre);
        Assert.True(got, "第一次应拿到 pre-roll");
        Assert.Equal(3, pre.Count, "校准期攒下的 3 块应补回（防止漏首字）");

        Assert.False(g.TakePreRollOnce(out _), "只能补一次，不能重复补");
    }

    [Test]
    public void SilenceBeforeSpeechIsDropped()
    {
        var g = new VoiceGate(blockMs: 100);

        for (var i = 0; i < 3; i++) g.Accept(Block(), 0.02);

        for (var i = 0; i < 10; i++) Assert.False(g.Accept(Block(), 0.02), "说话前的静音丢弃");

        Assert.Equal(300 + 1000, g.DroppedMs, "校准 300 + 说话前静音 1000，两者都是被丢弃的");
    }

    [Test]
    public void HangoverKeepsPausesInsideASentence()
    {
        var g = new VoiceGate(blockMs: 100);

        for (var i = 0; i < 3; i++) g.Accept(Block(), 0.02);
        g.Accept(Block(), 0.10);   // 开口

        // 句中停顿 300 ms（低于门限）：应保留，不截断
        for (var i = 0; i < 3; i++) Assert.True(g.Accept(Block(), 0.02), "hangover 内的停顿保留");

        // 超过 400 ms 的静音：开始丢
        Assert.True(g.Accept(Block(), 0.02), "第 4 块仍在 hangover 内");
        Assert.False(g.Accept(Block(), 0.02), "超过 hangover 后丢弃");
    }

    [Test]
    public void MetricsSeparateSpeechFromDropped()
    {
        var g = new VoiceGate(blockMs: 100);

        for (var i = 0; i < 3; i++) g.Accept(Block(), 0.02);
        for (var i = 0; i < 5; i++) g.Accept(Block(), 0.10);   // 500 ms 说话
        for (var i = 0; i < 4; i++) g.Accept(Block(), 0.02);   // hangover
        for (var i = 0; i < 3; i++) g.Accept(Block(), 0.02);   // 静音

        Assert.Equal(500, g.SpeechMs, "只统计真正高于门限的块");
        Assert.Equal(300 + 300, g.DroppedMs, "校准 300 + 尾部静音 300");
    }
}
