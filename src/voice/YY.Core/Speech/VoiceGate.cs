namespace YY.Core.Speech;

/// <summary>
/// 语音活动门（VAD）：按能量把"静音/底噪"挡在识别器外面。
///
/// ── 为什么需要（2026-12-04 实测）────────────────────
/// 本机麦克风静音时 RMS 就有 0.021，识别器会把这段噪音当成"有人在说话"，
/// 从噪音里硬猜出字（用户看到「化妆品是三条要多保卫」就是这么来的）。
/// 扬声器泄漏实测只有 0.021→0.033，所以**底噪才是主因**，不是回声。
///
/// ── 做法：自适应门限 + 前后缓冲 ────────────────────
/// · 按下后先测 <see cref="CalibrateMs"/> 毫秒底噪，门限 = 底噪 × <see cref="Sensitivity"/>，
///   再夹在 [Min, Max] 之间 —— 不写死数值，换麦克风/换环境自动适配；
/// · 门限以上的块保留；但为了不把**开头的气声/弱起音**切掉，前面再补 <see cref="PreRollMs"/> 的已丢弃块；
/// · 说完后的静音不立即停，等 <see cref="HangoverMs"/> 没声音才算结束（避免句中停顿被截断）。
///
/// 纯函数、无状态依赖，全部可单测。只做"丢块"，不做任何音频处理。
/// </summary>
public sealed class VoiceGate
{
    /// <summary>按下后测底噪的时长。</summary>
    public const int CalibrateMs = 300;

    /// <summary>门限 = 底噪 × 这个倍数。3 倍在"安静房间"与"开视频"之间都能用。</summary>
    public const double Sensitivity = 3.0;

    /// <summary>门限下限：再安静也别低于这个值，否则底噪测成 0 会把一切都当语音。</summary>
    public const double MinThreshold = 0.004;

    /// <summary>门限上限：再吵也别高于它，否则正常说话也被挡掉。</summary>
    public const double MaxThreshold = 0.12;

    /// <summary>
    /// 开口前补回的时长（防止首字被切）。
    /// 必须 ≥ <see cref="CalibrateMs"/>：校准期的块也靠它保留，小于它会把"一按下就开口"的首字裁掉。
    /// </summary>
    public const int PreRollMs = 300;

    /// <summary>说完后等多久没声音才算结束（句中停顿不被截断）。</summary>
    public const int HangoverMs = 400;

    private readonly int _blockMs;
    private readonly Queue<byte[]> _preRoll = new();
    private readonly List<double> _calibration = new();

    private double _noiseFloor;
    private double _threshold;
    private int _calibratedMs;
    private bool _speechStarted;
    private int _hangoverMs;

    /// <summary>已丢弃的静音毫秒数（指标日志用）。</summary>
    public int DroppedMs { get; private set; }

    /// <summary>已保留的语音毫秒数（指标日志用）。</summary>
    public int SpeechMs { get; private set; }

    /// <summary>是否检测到过语音。</summary>
    public bool SpeechDetected => _speechStarted;

    /// <summary>当前门限（校准完成后有效）。</summary>
    public double Threshold => _threshold;

    /// <summary>校准测到的底噪。</summary>
    public double NoiseFloor => _noiseFloor;

    public VoiceGate(int blockMs = 100)
    {
        _blockMs = Math.Max(10, blockMs);
    }

    /// <summary>
    /// 喂一块音频。<paramref name="rms"/> 是这块的能量。
    /// 返回 true 表示**这块要保留**（送识别器）；false 表示丢弃。
    /// </summary>
    public bool Accept(byte[] pcm, double rms)
    {
        // ── 阶段 1：校准（按下后前 300 ms 当作底噪）──
        if (_calibratedMs < CalibrateMs)
        {
            _calibration.Add(rms);
            _calibratedMs += _blockMs;

            if (_calibratedMs >= CalibrateMs)
            {
                _noiseFloor = Math.Sqrt(_calibration.Average(v => v * v));
                _threshold = Math.Clamp(_noiseFloor * Sensitivity, MinThreshold, MaxThreshold);
            }

            // 校准期不能丢：用户可能一按下就开口。先攒着，校准完按门限回补。
            _preRoll.Enqueue(pcm);
            TrimPreRoll();
            DroppedMs += _blockMs;
            return false;
        }

        // ── 阶段 2：正常判门限 ──
        if (rms >= _threshold)
        {
            if (!_speechStarted)
            {
                _speechStarted = true;
            }

            _hangoverMs = 0;
            SpeechMs += _blockMs;
            return true;
        }

        // ── 阶段 3：低于门限 ──
        if (_speechStarted && _hangoverMs < HangoverMs)
        {
            // 句中停顿：保留（不截断），但不计入语音时长
            _hangoverMs += _blockMs;
            return true;
        }

        // 说话前的静音：丢弃，但留一份给 pre-roll
        _preRoll.Enqueue(pcm);
        TrimPreRoll();
        DroppedMs += _blockMs;
        return false;
    }

    /// <summary>
    /// 第一次判定为语音时，调用方取走 pre-roll 补回去（它包含校准期攒下的块）。
    /// 取过一次就清空，避免重复补。
    /// </summary>
    public bool TakePreRollOnce(out IReadOnlyList<byte[]> blocks)
    {
        if (!_speechStarted || _preRoll.Count == 0)
        {
            blocks = Array.Empty<byte[]>();
            return false;
        }

        blocks = _preRoll.ToList();
        _preRoll.Clear();
        return true;
    }

    private void TrimPreRoll()
    {
        var max = Math.Max(1, PreRollMs / _blockMs);

        while (_preRoll.Count > max)
        {
            _preRoll.Dequeue();
        }
    }

}
