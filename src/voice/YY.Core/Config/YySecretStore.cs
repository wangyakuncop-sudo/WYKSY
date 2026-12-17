using System.Text.Json;

namespace YY.Core.Config;

/// <summary>
/// YY 的密钥（只有语音识别用的千帆 Key）。
///
/// 存 <c>%LOCALAPPDATA%\YY\secrets.bin</c>：JSON 经 DPAPI 加密后落盘，**明文永不进 settings.json**。
/// 加密实现由宿主注入（<see cref="Protect"/> / <see cref="Unprotect"/>）——
/// Core 不引用 Win32，这是唯一的反向依赖注入点。
/// </summary>
public sealed class YySecretStore
{
    private static readonly JsonSerializerOptions Opts = new() { WriteIndented = false };

    /// <summary>加密实现（宿主装配时挂上，通常是 DPAPI）。</summary>
    public static Func<byte[], byte[]>? Protect { get; set; }

    /// <summary>解密实现。</summary>
    public static Func<byte[], byte[]>? Unprotect { get; set; }

    /// <summary>语音识别用的千帆 Key（可存多条，识别时取第一条有效的）。</summary>
    public List<string> AsrKeys { get; set; } = new();

    /// <summary>第一条有效 Key；没有则 null。</summary>
    public string? FirstKey()
    {
        foreach (var k in AsrKeys)
        {
            var t = (k ?? string.Empty).Trim();

            if (t.Length > 0)
            {
                return t;
            }
        }

        return null;
    }

    /// <summary>读密钥；文件不存在 / 解密失败 / 未注入实现都回空。</summary>
    public static YySecretStore Load()
    {
        try
        {
            if (Unprotect is null || !File.Exists(YyPaths.SecretsPath))
            {
                return new YySecretStore();
            }

            var plain = Unprotect(File.ReadAllBytes(YyPaths.SecretsPath));
            var store = JsonSerializer.Deserialize<YySecretStore>(plain, Opts);

            return store ?? new YySecretStore();
        }
        catch
        {
            return new YySecretStore();
        }
    }

    /// <summary>写密钥（原子替换）。未注入加密实现时拒绝写入。</summary>
    public bool Save()
    {
        if (Protect is null)
        {
            return false;
        }

        try
        {
            Directory.CreateDirectory(YyPaths.RootDir);

            var plain = JsonSerializer.SerializeToUtf8Bytes(this, Opts);
            var tmp = YyPaths.SecretsPath + ".tmp";

            File.WriteAllBytes(tmp, Protect(plain));
            File.Move(tmp, YyPaths.SecretsPath, overwrite: true);

            return true;
        }
        catch
        {
            return false;
        }
    }
}
