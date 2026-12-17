using System.Globalization;
using System.Speech.Recognition;

namespace YY.Interop;

/// <summary>
/// 本地语音识别（Windows SAPI5），**不需要任何 Key、不联网、不用开通服务**。
///
/// ── 它在方案里的位置 ────────────────────────
/// 云端识别是主力（准确率高），但它的前提是「账号开通了语音服务」。
/// 现实是：这条链路可能因为账号/网络/额度任何一项断掉，而语音输入是
/// 「用户张着嘴等」的场景 —— 必须有一条**不需要任何外部条件**的兜底。
///
/// ── 能力与限制（都实测过）──────────────────
/// · 识别引擎随 Windows 语言包安装：本机同时有 SAPI5 zh-CN 与 OneCore zh-CN DNN 引擎；
/// · 准确率明显低于云端大模型，标点也差，只适合短句兜底；
/// · 输入用**整段 WAV**（批量识别），不是流式，所以延迟等于录音时长 + 一轮识别。
/// </summary>
public static class LocalSpeech
{
    /// <summary>本机是否装有该语言的识别引擎。</summary>
    public static bool IsAvailable(string culture = "zh-CN")
    {
        try
        {
            using var engine = new SpeechRecognitionEngine(new CultureInfo(culture));
            return true;
        }
        catch (Exception)
        {
            return false;
        }
    }

    /// <summary>列出本机可用的识别引擎（用于设置页/诊断显示）。</summary>
    public static IReadOnlyList<string> InstalledRecognizers()
    {
        try
        {
            return SpeechRecognitionEngine.InstalledRecognizers()
                .Select(i => i.Culture.Name + " · " + i.Description)
                .ToList();
        }
        catch (Exception)
        {
            return System.Array.Empty<string>();
        }
    }

    /// <summary>
    /// 识别一段 WAV（16 bit PCM）。返回文本；没听清返回空串。
    /// **阻塞**调用，调用方负责放在后台线程。
    /// </summary>
    public static string Recognize(byte[] wav, string culture = "zh-CN", int timeoutMs = 20000)
    {
        if (wav is null || wav.Length <= 44)
        {
            return string.Empty;
        }

        using var stream = new MemoryStream(wav, writable: false);

        using var engine = new SpeechRecognitionEngine(new CultureInfo(culture));

        engine.LoadGrammar(new DictationGrammar());
        engine.SetInputToWaveStream(stream);

        var result = engine.Recognize(TimeSpan.FromMilliseconds(timeoutMs));

        return result?.Text?.Trim() ?? string.Empty;
    }
}
