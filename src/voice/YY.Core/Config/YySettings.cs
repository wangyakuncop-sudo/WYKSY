using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace YY.Core.Config;

/// <summary>
/// YY 的全部设置（只有语音相关）。
///
/// 存 <c>%LOCALAPPDATA%\YY\settings.json</c>（明文；密钥在 <see cref="YySecretStore"/>）。
/// 字段语义与 WI 的 <c>AppSettings.Speech*</c> 一一对应，**去掉了 WI 专属的三项**：
/// <c>SpeechScope</c>（YY 没有"自己的输入框"）、<c>SpeechRestoreIme</c> / <c>SpeechUseTsf</c>
/// （TSF 文本服务已停用，见 WI 的事故记录）、<c>SpeechAutoSend</c>（那是"发进 WI 聊天框"）。
/// </summary>
public sealed class YySettings
{
    /// <summary>
    /// 默认「按住说话」热键：**长按 ↑**（2026-12-12 用户指定，原为右方向键）。
    ///
    /// ⚠️ 同机共存提醒：方向键要装低级键盘钩子并**吞键**（短按会补发）。
    /// 带修饰键的方向键（Shift+↑ / Ctrl+↑ …）钩子一律放行、不算说话 ——
    /// 本机 Puck 的语音热键就是 <c>Shift+↑</c>，两边各走各的，互不触发。
    /// </summary>
    public const string DefaultSpeechHotKey = "Up";

    /// <summary>本地流式识别的默认值：preview（预览 + 云端失败兜底）。</summary>
    public const string DefaultSpeechLocalAsr = "preview";

    /// <summary>开机自启（写 HKCU\...\Run，值名 <c>YY</c>）。</summary>
    public bool AutoStart { get; set; }

    /// <summary>语音输入总开关。关掉后热键不注册。</summary>
    public bool SpeechEnabled { get; set; } = true;

    /// <summary>按住说话的热键（形如 <c>Ctrl+Alt+Y</c>；也接受长按单键，见 <see cref="IsValidSpeechHotKey"/>）。</summary>
    public string SpeechHotKey { get; set; } = DefaultSpeechHotKey;

    /// <summary>是否显示识别浮层（按住说话时在光标旁弹出）。默认开。</summary>
    public bool SpeechOverlay { get; set; } = true;

    /// <summary>
    /// 是否自动把已确认的语音短语同步进 MoIME 个人词库（默认开）。
    /// 关掉后仍然可以从托盘「立即同步语音词库」手动执行；不影响撤销。
    /// </summary>
    public bool SpeechAutoDictSync { get; set; } = true;

    /// <summary>采集是否启用系统回声消除 + 噪声抑制。驱动不支持时自动回落普通采集。</summary>
    public bool SpeechEchoCancellation { get; set; } = true;

    /// <summary>语音活动门（VAD）：静音/底噪段不送识别。</summary>
    public bool SpeechVoiceGate { get; set; } = true;

    /// <summary>千帆语音识别的应用 ID。留空 = 自动取 <c>/v2/apps</c> 里的第一个应用。</summary>
    public string SpeechAppId { get; set; } = string.Empty;

    /// <summary>
    /// 本地流式识别档位：<c>off</c> = 关掉；<c>preview</c>（默认）= 预览 + 云端失败兜底；
    /// <c>fallback</c> = 不预览，只当云端失败兜底。
    /// </summary>
    public string SpeechLocalAsr { get; set; } = DefaultSpeechLocalAsr;

    /// <summary>本地流式识别是否开启预览（只影响显示，不影响落地）。</summary>
    [JsonIgnore]
    public bool SpeechLocalPreview => SpeechLocalAsr == "preview";

    /// <summary>前台是全屏窗口（游戏/独占全屏）时跳过注入，只提示结果。</summary>
    public bool SpeechSkipFullscreen { get; set; } = true;

    /// <summary>归一化：手改 json 写坏的值收敛回默认。</summary>
    public YySettings Normalize()
    {
        SpeechHotKey = NormalizeSpeechHotKey(SpeechHotKey);
        SpeechLocalAsr = NormalizeSpeechLocalAsr(SpeechLocalAsr);
        SpeechAppId = (SpeechAppId ?? string.Empty).Trim();

        return this;
    }

    /// <summary>归一化热键：空串或认不出的组合回默认值。</summary>
    public static string NormalizeSpeechHotKey(string? combo)
    {
        var c = (combo ?? string.Empty).Trim();
        return IsValidSpeechHotKey(c) ? c : DefaultSpeechHotKey;
    }

    /// <summary>归一化本地流式档位：只认 off / preview / fallback。</summary>
    public static string NormalizeSpeechLocalAsr(string? mode)
    {
        var m = (mode ?? string.Empty).Trim();

        if (m.Equals("off", StringComparison.OrdinalIgnoreCase))
        {
            return "off";
        }

        if (m.Equals("fallback", StringComparison.OrdinalIgnoreCase))
        {
            return "fallback";
        }

        return DefaultSpeechLocalAsr;
    }

    /// <summary>
    /// 热键是否可注册（判据与 WI 一致）：
    /// · 单段 = 「长按说话」：方向键，或 Alt / Ctrl / Shift 系列裸修饰键；
    /// · 多段 = 至少含 Ctrl 或 Alt，且最后一段是单个字母 / 数字 / Space。
    ///
    /// 收窄判据是为了挡住"手改 json 写成 <c>Q</c>" —— 那会被 RegisterHotKey 当裸键全局注册，
    /// 之后全系统敲 Q 都触发录音。
    /// </summary>
    public static bool IsValidSpeechHotKey(string? combo)
    {
        var parts = (combo ?? string.Empty)
            .Split('+', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);

        if (parts.Length == 1)
        {
            if (parts[0].Equals("Up", StringComparison.OrdinalIgnoreCase)
                || parts[0].Equals("ArrowUp", StringComparison.OrdinalIgnoreCase)
                || parts[0].Equals("Right", StringComparison.OrdinalIgnoreCase)
                || parts[0].Equals("ArrowRight", StringComparison.OrdinalIgnoreCase)
                || parts[0].Equals("Left", StringComparison.OrdinalIgnoreCase)
                || parts[0].Equals("ArrowLeft", StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }

            return parts[0].Equals("Shift", StringComparison.OrdinalIgnoreCase)
                   || parts[0].Equals("RightShift", StringComparison.OrdinalIgnoreCase)
                   || parts[0].Equals("LeftShift", StringComparison.OrdinalIgnoreCase)
                   || parts[0].Equals("Alt", StringComparison.OrdinalIgnoreCase)
                   || parts[0].Equals("LeftAlt", StringComparison.OrdinalIgnoreCase)
                   || parts[0].Equals("RightAlt", StringComparison.OrdinalIgnoreCase)
                   || parts[0].Equals("Ctrl", StringComparison.OrdinalIgnoreCase)
                   || parts[0].Equals("Control", StringComparison.OrdinalIgnoreCase);
        }

        if (parts.Length < 2)
        {
            return false;
        }

        var hasCtrlOrAlt = false;

        for (var i = 0; i < parts.Length - 1; i++)
        {
            if (parts[i].Equals("Ctrl", StringComparison.OrdinalIgnoreCase)
                || parts[i].Equals("Alt", StringComparison.OrdinalIgnoreCase))
            {
                hasCtrlOrAlt = true;
            }
        }

        return hasCtrlOrAlt && IsSpeechKeyName(parts[^1]);
    }

    /// <summary>最后一段是不是键名：单个 ASCII 字母 / 数字，或 Space。</summary>
    private static bool IsSpeechKeyName(string part)
    {
        if (part.Length == 1)
        {
            return char.IsAsciiLetter(part[0]) || char.IsAsciiDigit(part[0]);
        }

        return part.Equals("Space", StringComparison.OrdinalIgnoreCase);
    }
}

/// <summary>设置的读写（明文 json）。</summary>
public static class YySettingsStore
{
    private static readonly JsonSerializerOptions Opts = new()
    {
        WriteIndented = true,
        // 中文不要被转成 \uXXXX，手改 json 才看得懂
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
    };

    /// <summary>读设置；文件不存在或坏了都回默认值（并归一化）。</summary>
    public static YySettings Load()
    {
        try
        {
            if (!File.Exists(YyPaths.SettingsPath))
            {
                return new YySettings().Normalize();
            }

            var json = File.ReadAllText(YyPaths.SettingsPath);
            var s = JsonSerializer.Deserialize<YySettings>(json, Opts) ?? new YySettings();

            return s.Normalize();
        }
        catch
        {
            return new YySettings().Normalize();
        }
    }

    /// <summary>写设置（原子替换）。</summary>
    public static bool Save(YySettings settings)
    {
        try
        {
            Directory.CreateDirectory(YyPaths.RootDir);

            var tmp = YyPaths.SettingsPath + ".tmp";
            File.WriteAllText(tmp, JsonSerializer.Serialize(settings, Opts));
            File.Move(tmp, YyPaths.SettingsPath, overwrite: true);

            return true;
        }
        catch
        {
            return false;
        }
    }
}
