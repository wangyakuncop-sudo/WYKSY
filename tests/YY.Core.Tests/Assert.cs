using System.Diagnostics;

namespace YY.Core.Tests;

/// <summary>
/// 最小断言库。故意保持极简：只有真正需要的几个。
/// 每个断言都带"期望 / 实际"，失败信息要能直接定位问题，不用再去翻代码。
/// </summary>
public static class Assert
{
    public static void True(bool condition, string? because = null)
    {
        if (!condition)
        {
            throw new AssertFailedException("断言为真失败" + Suffix(because));
        }
    }

    public static void False(bool condition, string? because = null)
    {
        if (condition)
        {
            throw new AssertFailedException("断言为假失败（实际为 true）" + Suffix(because));
        }
    }

    public static void Equal<T>(T expected, T actual, string? because = null)
    {
        if (!EqualityComparer<T>.Default.Equals(expected, actual))
        {
            throw new AssertFailedException(
                "值不相等" + Suffix(because)
                + "\n  期望：" + Render(expected)
                + "\n  实际：" + Render(actual));
        }
    }

    public static void Equal(double expected, double actual, int precision, string? because = null)
    {
        if (Math.Abs(expected - actual) > Math.Pow(10, -precision) / 2)
        {
            throw new AssertFailedException(
                "数值不相等（精度 " + precision + "）" + Suffix(because)
                + "\n  期望：" + expected
                + "\n  实际：" + actual);
        }
    }

    public static void NotEqual<T>(T notExpected, T actual, string? because = null)
    {
        if (EqualityComparer<T>.Default.Equals(notExpected, actual))
        {
            throw new AssertFailedException("值不应相等，但相等了：" + Render(actual) + Suffix(because));
        }
    }

    public static void Contains(string expected, string actual, string? because = null)
    {
        if (!actual.Contains(expected, StringComparison.Ordinal))
        {
            throw new AssertFailedException(
                "文本未包含子串" + Suffix(because)
                + "\n  应包含：" + Render(expected)
                + "\n  实际值：" + Render(actual));
        }
    }

    public static void DoesNotContain(string unexpected, string actual, string? because = null)
    {
        if (actual.Contains(unexpected, StringComparison.Ordinal))
        {
            throw new AssertFailedException(
                "文本不应包含子串" + Suffix(because)
                + "\n  不应含：" + Render(unexpected)
                + "\n  实际值：" + Render(actual));
        }
    }

    public static void SequenceEqual<T>(IReadOnlyList<T> expected, IReadOnlyList<T> actual, string? because = null)
    {
        if (expected.Count != actual.Count)
        {
            throw new AssertFailedException(
                "序列长度不同" + Suffix(because)
                + "\n  期望 " + expected.Count + " 项：" + Render(expected)
                + "\n  实际 " + actual.Count + " 项：" + Render(actual));
        }

        for (var i = 0; i < expected.Count; i++)
        {
            if (!EqualityComparer<T>.Default.Equals(expected[i], actual[i]))
            {
                throw new AssertFailedException(
                    "序列第 " + i + " 项不同" + Suffix(because)
                    + "\n  期望：" + Render(expected[i])
                    + "\n  实际：" + Render(actual[i]));
            }
        }
    }

    public static void Fail(string message)
    {
        throw new AssertFailedException(message);
    }

    public static void Skip(string reason)
    {
        throw new SkipException(reason);
    }

    private static string Suffix(string? because) =>
        string.IsNullOrEmpty(because) ? string.Empty : "\n  说明：" + because;

    private static string Render(object? v)
    {
        return v switch
        {
            null => "null",
            string s => s.Length == 0 ? "\"\"" : "\"" + s.Replace("\n", "\\n").Replace("\r", "\\r") + "\"",
            System.Collections.IEnumerable e and not string =>
                "[" + string.Join(", ", e.Cast<object?>().Select(Render)) + "]",
            _ => v.ToString() ?? "null",
        };
    }
}

public sealed class AssertFailedException : Exception
{
    public AssertFailedException(string message) : base(message)
    {
    }
}