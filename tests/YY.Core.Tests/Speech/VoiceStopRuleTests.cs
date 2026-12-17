using YY.Core.Speech;

namespace YY.Core.Tests.Speech;

/// <summary>
/// 「说完自动结束」的时间规则。
///
/// 三条会直接把功能毁掉的边界：
/// ① 没人说话却一直挂着（NoSpeech 必须触发）；
/// ② 句中的停顿被当成说完（Silence 窗口不能被说话打断前的抖动触发）；
/// ③ 一直说不停（Timeout 必须兜住）。
/// </summary>
[TestGroup("录音结束规则")]
public sealed class VoiceStopRuleTests
{
    [Test]
    public void NobodyTalksEventuallyGivesUp()
    {
        var rule = new VoiceStopRule(silenceMs: 1200, maxMs: 30000, noSpeechMs: 8000);

        Assert.Equal(VoiceStopRule.StopReason.None, rule.Tick(3000, heardSpeech: false, lastVoiceAtMs: 0));
        Assert.Equal(VoiceStopRule.StopReason.NoSpeech, rule.Tick(8000, heardSpeech: false, lastVoiceAtMs: 0));
        Assert.Equal(VoiceStopRule.StopReason.NoSpeech, rule.Tick(20000, heardSpeech: false, lastVoiceAtMs: 0));
    }

    [Test]
    public void SilenceAfterSpeechStopsRecording()
    {
        var rule = new VoiceStopRule(silenceMs: 1200, maxMs: 30000, noSpeechMs: 8000);

        // 2000 ms 说了一句，之后不说话
        Assert.Equal(VoiceStopRule.StopReason.None, rule.Tick(2600, heardSpeech: true, lastVoiceAtMs: 2000));
        Assert.Equal(VoiceStopRule.StopReason.Silence, rule.Tick(3200, heardSpeech: true, lastVoiceAtMs: 2000));
    }

    [Test]
    public void TalkingKeepsItAlive()
    {
        var rule = new VoiceStopRule(silenceMs: 1200, maxMs: 30000, noSpeechMs: 8000);

        // 每 500 ms 说一句：比静音窗口短，不该停
        Assert.Equal(VoiceStopRule.StopReason.None, rule.Tick(5000, heardSpeech: true, lastVoiceAtMs: 4900));
        Assert.Equal(VoiceStopRule.StopReason.None, rule.Tick(6000, heardSpeech: true, lastVoiceAtMs: 5900));
    }

    [Test]
    public void TimeoutCapsEvenWhenStillTalking()
    {
        var rule = new VoiceStopRule(silenceMs: 1200, maxMs: 5000, noSpeechMs: 8000);

        Assert.Equal(VoiceStopRule.StopReason.None, rule.Tick(4000, heardSpeech: true, lastVoiceAtMs: 3990));
        Assert.Equal(VoiceStopRule.StopReason.Timeout, rule.Tick(5000, heardSpeech: true, lastVoiceAtMs: 4990));
    }

    [Test]
    public void InvalidSettingsAreClamped()
    {
        // 静音窗口不能为 0：否则每块都判"说完了"，一个字都进不了识别
        var rule = new VoiceStopRule(silenceMs: 0, maxMs: 10, noSpeechMs: 0);

        Assert.True(rule.SilenceMs >= 200, "静音窗口有下限");
        Assert.True(rule.MaxMs >= rule.SilenceMs, "上限不能小于静音窗口");
        Assert.True(rule.NoSpeechMs >= 500, "无人说话的超时有下限");
    }
}
