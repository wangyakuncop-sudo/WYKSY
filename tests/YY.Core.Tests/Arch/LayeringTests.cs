using System.Reflection;
using System.Runtime.Versioning;
using YY.Core.Config;

namespace YY.Core.Tests;

/// <summary>
/// 架构约束测试。分层规则以前只写在文档里、靠 grep 人工查；
/// 这里把它变成会失败的测试 —— 谁把 WPF、上层类型或 WI 的程序集引进 Core，
/// 构建能过但测试立刻红。
/// </summary>
[TestGroup("架构约束")]
public sealed class LayeringTests
{
    private static Assembly Core => typeof(YySettings).Assembly;

    /// <summary>Core 只能引用 BCL。出现任何非 System.* 程序集都是破功。</summary>
    [Test]
    public static void CoreReferencesOnlyBcl()
    {
        var foreign = Core.GetReferencedAssemblies()
            .Select(a => a.Name)
            .Where(n => n is not null)
            .Where(n => !n!.StartsWith("System.", StringComparison.Ordinal)
                        && n != "netstandard"
                        && n != "mscorlib")
            .OrderBy(n => n)
            .ToList();

        Assert.SequenceEqual(System.Array.Empty<string>(), foreign,
            "YY.Core 只允许引用 BCL，出现上面这些就是引入了外部依赖");
    }

    /// <summary>Core 不许碰 WPF / WinForms / 上层项目，也不许碰 WI 的任何程序集。</summary>
    [Test]
    public static void CoreDoesNotReferenceUpperLayers()
    {
        var banned = new[]
        {
            "PresentationFramework", "PresentationCore", "WindowsBase", "System.Windows.Forms",
            "YY.Interop", "YY.Render", "YY.App", "YY.Speech.Local",
            "WI.Core", "WI.Interop", "WI.Render", "WI.App", "WI.Speech.Local",
        };

        var found = Core.GetReferencedAssemblies()
            .Select(a => a.Name)
            .Where(n => n is not null && banned.Contains(n, StringComparer.OrdinalIgnoreCase))
            .OrderBy(n => n)
            .ToList();

        Assert.SequenceEqual(System.Array.Empty<string>(), found,
            "Core 不许引用 WPF、上层项目或 WI 的任何程序集（会失去可移植性，测试也会被迫跑 STA）");
    }

    /// <summary>Core 必须保持不带 -windows 的纯 .NET TFM（当前 net10.0）。</summary>
    [Test]
    public static void CoreIsNotWindowsSpecific()
    {
        var tfm = Core.GetCustomAttribute<TargetFrameworkAttribute>()?.FrameworkName ?? "";

        Assert.True(tfm.StartsWith(".NETCoreApp", StringComparison.Ordinal),
            "Core 的 TFM 必须是纯 .NET（.NETCoreApp），实际：" + tfm);
        Assert.False(tfm.Contains("Windows", StringComparison.OrdinalIgnoreCase),
            "Core 的 TFM 带上了 -windows，说明引入了 Windows 依赖：" + tfm);
    }

    /// <summary>Core 的公开类型必须落在 YY.Core.* 命名空间下。</summary>
    [Test]
    public static void PublicTypesLiveUnderYyCoreNamespace()
    {
        var strays = Core.GetTypes()
            .Where(t => t.IsPublic)
            .Select(t => t.FullName ?? t.Name)
            .Where(n => !n.StartsWith("YY.Core.", StringComparison.Ordinal))
            .OrderBy(n => n)
            .ToList();

        Assert.SequenceEqual(System.Array.Empty<string>(), strays,
            "公开类型漏在 YY.Core 之外的命名空间");
    }

    /// <summary>
    /// Core 里唯一允许的反向依赖是 YySecretStore 的两个委托注入点。
    /// 再出现第三个「公开静态委托属性」，就说明又多了一条反向依赖。
    /// </summary>
    [Test]
    public static void OnlyOneReverseDependencyInjectionPoint()
    {
        var delegates = Core.GetTypes()
            .SelectMany(t => t.GetProperties(BindingFlags.Public | BindingFlags.Static))
            .Where(p => typeof(Delegate).IsAssignableFrom(p.PropertyType))
            .Select(p => p.DeclaringType!.Name + "." + p.Name)
            .OrderBy(n => n, StringComparer.Ordinal)
            .ToList();

        Assert.SequenceEqual(new[] { "YySecretStore.Protect", "YySecretStore.Unprotect" }, delegates,
            "Core 只允许 YySecretStore.Protect/Unprotect 这一处委托注入（DPAPI）；多出来的就是新的反向依赖");
    }
}
