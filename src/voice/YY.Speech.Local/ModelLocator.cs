using System.IO;
using YY.Core.Config;

namespace YY.Speech.Local;

/// <summary>
/// 找本地流式模型目录。
///
/// 约定位置：`%LOCALAPPDATA%\YY\models\asr-zh\`（与配置/密钥同一棵树，备份时一起带走）。
/// 也接受环境变量 `YY_ASR_MODEL_DIR` 覆盖（自动化测试/换模型用）。
/// 目录不存在或缺文件 → 返回 null，调用方据此判定"本地识别不可用"，行为完全退回现状。
/// </summary>
public static class ModelLocator
{
    /// <summary>模型文件名（sherpa-onnx streaming zipformer zh 14M，int8）。</summary>
    public static readonly string[] RequiredFiles =
    {
        "encoder-epoch-99-avg-1.int8.onnx",
        "decoder-epoch-99-avg-1.onnx",
        "joiner-epoch-99-avg-1.int8.onnx",
        "tokens.txt",
    };

    /// <summary>默认目录。</summary>
    public static string DefaultDir => YyPaths.ModelsDir;

    /// <summary>找到可用模型目录；没有则 null（只检查文件存在与大小，不做完整性校验）。</summary>
    public static string? Find(string? overrideDir = null)
    {
        var dir = string.IsNullOrWhiteSpace(overrideDir)
            ? Environment.GetEnvironmentVariable("YY_ASR_MODEL_DIR")
            : overrideDir;

        if (string.IsNullOrWhiteSpace(dir))
        {
            dir = DefaultDir;
        }

        foreach (var file in RequiredFiles)
        {
            var path = Path.Combine(dir!, file);

            if (!File.Exists(path) || new FileInfo(path).Length < 1024)
            {
                return null;
            }
        }

        return dir;
    }
}
