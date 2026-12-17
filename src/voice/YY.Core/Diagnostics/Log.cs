using System.Security.Cryptography;
using System.Text;

namespace YY.Core.Diagnostics;

public enum LogLevel
{
    Debug,
    Info,
    Warn,
    Error,
}

/// <summary>
/// 进程级日志出口。Core 层不直接写文件（不引入 IO 依赖、不污染单测），
/// 由宿主装配时挂一个实现（通常是 <see cref="LogFile"/>）。
///
/// ⚠️ 约定：**任何时候都不许把 API Key 原文写进日志**。
/// 需要标识 Key 时用 <see cref="MaskKey"/>（前 6 位 + 指纹）。
/// </summary>
public static class Log
{
    public static event Action<LogLevel, string>? Sink;

    public static void Debug(string msg) => Emit(LogLevel.Debug, msg);

    public static void Info(string msg) => Emit(LogLevel.Info, msg);

    public static void Warn(string msg) => Emit(LogLevel.Warn, msg);

    public static void Error(string msg) => Emit(LogLevel.Error, msg);

    private static void Emit(LogLevel level, string msg)
    {
        var handler = Sink;

        if (handler is null)
        {
            return;
        }

        try
        {
            handler(level, msg);
        }
        catch
        {
            // 日志实现自身出错绝不能拖垮主流程
        }
    }

    /// <summary>把 Key 截成可安全打日志的形态（前 6 位 + 8 位指纹）。</summary>
    public static string MaskKey(string? key)
    {
        var s = (key ?? string.Empty).Trim();

        if (s.Length == 0)
        {
            return "(empty)";
        }

        var head = s.Length <= 6 ? s[..1] : s[..6];

        return head + "…#" + KeyFingerprint.IdOf(s);
    }
}

/// <summary>Key 的稳定指纹（只用于日志关联，不还原原文）。</summary>
public static class KeyFingerprint
{
    /// <summary>SHA-256 的前 8 位十六进制。</summary>
    public static string IdOf(string key)
    {
        var bytes = SHA256.HashData(Encoding.UTF8.GetBytes(key ?? string.Empty));
        var sb = new StringBuilder(8);

        for (var i = 0; i < 4; i++)
        {
            sb.Append(bytes[i].ToString("x2"));
        }

        return sb.ToString();
    }
}
