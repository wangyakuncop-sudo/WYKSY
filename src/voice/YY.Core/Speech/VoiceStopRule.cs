namespace YY.Core.Speech;

/// <summary>
/// 录音何时停 —— 纯时间逻辑，不碰麦克风、不碰 UI。
///
/// ── 为什么单独抽出来 ──────────────────────────────
/// 「说完自动结束」是语音输入里最容易出问题的一环：
/// · 静音判定太短  → 句中的停顿（"今天，天气怎么样"）被切成两句；
/// · 太长          → 用户说完还傻等两秒；
/// · 没有兜底      → 麦克风开了没人说话，进程一直挂着。
/// 这些只是布尔与毫秒的比较，放进内核就能被单测钉住（VoiceStopRuleTests），
/// CLI 里只剩"把时间喂进来"。
///
/// 三种停法互不干扰：先满足谁就按谁停。
/// </summary>
public sealed class VoiceStopRule
{
    /// <summary>为什么停。</summary>
    public enum StopReason
    {
        /// <summary>还没到该停的时候。</summary>
        None,

        /// <summary>说过话之后，静音够久了。</summary>
        Silence,

        /// <summary>说太久了（达到上限）。</summary>
        Timeout,

        /// <summary>一直没人说话。</summary>
        NoSpeech,
    }

    private readonly int _silenceMs;
    private readonly int _maxMs;
    private readonly int _noSpeechMs;

    public VoiceStopRule(int silenceMs = 1200, int maxMs = 30000, int noSpeechMs = 8000)
    {
        _silenceMs = Math.Max(200, silenceMs);
        _maxMs = Math.Max(_silenceMs, maxMs);
        _noSpeechMs = Math.Max(500, noSpeechMs);
    }

    public int SilenceMs => _silenceMs;

    public int MaxMs => _maxMs;

    public int NoSpeechMs => _noSpeechMs;

    /// <summary>
    /// 每个时间片问一次：现在该不该停。
    /// </summary>
    /// <param name="elapsedMs">从开始录音到现在的毫秒。</param>
    /// <param name="heardSpeech">是否已经听到过语音（开口过）。</param>
    /// <param name="lastVoiceAtMs">最后一次听到语音的时刻（还没开口时传 0 / 负数）。</param>
    public StopReason Tick(long elapsedMs, bool heardSpeech, long lastVoiceAtMs)
    {
        if (elapsedMs < 0)
        {
            return StopReason.None;
        }

        // 上限优先：说得再热闹也要收尾，否则一次按键能录满一整天。
        if (elapsedMs >= _maxMs)
        {
            return StopReason.Timeout;
        }

        if (!heardSpeech)
        {
            return elapsedMs >= _noSpeechMs ? StopReason.NoSpeech : StopReason.None;
        }

        return elapsedMs - lastVoiceAtMs >= _silenceMs ? StopReason.Silence : StopReason.None;
    }
}
