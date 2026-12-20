namespace YY.Core.Config;

/// <summary>
/// YY 的数据根目录：<c>%LOCALAPPDATA%\YY\</c>。
///
/// 与 WI（<c>%LOCALAPPDATA%\WI\</c>）**完全隔离**：设置、密钥、日志、模型各走各的，
/// 两个应用同机共存时谁也覆盖不了谁。
/// </summary>
public static class YyPaths
{
    /// <summary>数据根目录（不存在时由写入方创建）。</summary>
    public static string RootDir => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "YY");

    /// <summary>明文设置。</summary>
    public static string SettingsPath => Path.Combine(RootDir, "settings.json");

    /// <summary>DPAPI 加密的密钥。</summary>
    public static string SecretsPath => Path.Combine(RootDir, "secrets.bin");

    /// <summary>日志文件。</summary>
    public static string LogPath => Path.Combine(RootDir, "logs", "yy.log");

    /// <summary>本地流式 ASR 模型目录（sherpa-onnx streaming zipformer zh-14M int8）。</summary>
    public static string ModelsDir => Path.Combine(RootDir, "models", "asr-zh");

    /// <summary>本地流式识别的热词表（从 MoIME 个人词库生成；不存在表示不启用）。</summary>
    public static string HotwordsPath => Path.Combine(RootDir, "hotwords.txt");
}
