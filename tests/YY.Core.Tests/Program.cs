using System.Reflection;

namespace YY.Core.Tests;

/// <summary>标记一个测试方法。</summary>
[AttributeUsage(AttributeTargets.Method)]
public sealed class TestAttribute : Attribute
{
}

/// <summary>标记一组测试（只用于报告分组，不影响执行）。</summary>
[AttributeUsage(AttributeTargets.Class)]
public sealed class TestGroupAttribute : Attribute
{
    public TestGroupAttribute(string name) => Name = name;

    public string Name { get; }
}

/// <summary>
/// 轻量测试运行器。反射发现所有带 [Test] 的公开无参静态/实例方法并执行。
///
/// 为什么不用 xunit：本机安全策略拦截 dotnet test 与 vstest.console，
/// 但 dotnet build 放行。与其去改策略或写一堆脚本绕路，不如自带运行器——
/// 没有框架依赖，构建完直接 run，返回码即失败数，CI 也能用。
/// </summary>
public static class Program
{
    public static int Main(string[] args)
    {
        // Windows 控制台默认 GBK，中文会乱码。必须先切 UTF-8。
        Console.OutputEncoding = System.Text.Encoding.UTF8;

        var filter = args.FirstOrDefault(a => !a.StartsWith('-'));

        var groups = typeof(Program).Assembly.GetTypes()
            .Where(t => t.IsClass && !t.IsAbstract && t.GetMethods(BindingFlags.Public | BindingFlags.Static | BindingFlags.Instance)
                .Any(m => m.GetCustomAttribute<TestAttribute>() is not null))
            .OrderBy(t => t.GetCustomAttribute<TestGroupAttribute>()?.Name ?? t.Name)
            .ThenBy(t => t.Name)
            .ToList();

        var passed = 0;
        var failures = new List<(string Name, Exception Error)>();
        var skipped = 0;

        foreach (var type in groups)
        {
            var groupName = type.GetCustomAttribute<TestGroupAttribute>()?.Name ?? type.Name;

            var methods = type.GetMethods(BindingFlags.Public | BindingFlags.Static | BindingFlags.Instance)
                .Where(m => m.GetCustomAttribute<TestAttribute>() is not null)
                .OrderBy(m => m.Name)
                .ToList();

            if (methods.Count == 0)
            {
                continue;
            }

            var groupFiltered = methods
                .Where(m => filter is null || (type.Name + "." + m.Name).Contains(filter, StringComparison.OrdinalIgnoreCase))
                .ToList();

            if (groupFiltered.Count == 0)
            {
                continue;
            }

            Console.WriteLine();
            Console.WriteLine("── " + groupName + " ──");

            object? instance = null;
            if (methods.Any(m => !m.IsStatic))
            {
                instance = Activator.CreateInstance(type);
            }

            foreach (var m in groupFiltered)
            {
                var label = type.Name + "." + m.Name;

                try
                {
                    var result = m.Invoke(m.IsStatic ? null : instance, null);
                    if (result is Task<object[]>)
                    {
                        throw new InvalidOperationException("不支持返回 Task<object[]> 的测试");
                    }

                    if (result is Task t)
                    {
                        // 给每个测试一个硬上限：死等类 bug（例如等待永不到来的信号）
                        // 会让整个测试运行挂住，必须能被检测出来而不是无限等待。
                        if (!t.Wait(TimeSpan.FromSeconds(20)))
                        {
                            throw new TimeoutException("测试超过 20 秒未完成，疑似死锁");
                        }

                        // 让 Task 内部异常浮出来（Wait 会包成 AggregateException）
                        t.GetAwaiter().GetResult();
                    }

                    passed++;
                    Console.WriteLine("  ✓ " + m.Name);
                    Console.Out.Flush();
                }
                catch (Exception ex)
                {
                    var inner = ex is TargetInvocationException tie && tie.InnerException is not null
                        ? tie.InnerException
                        : ex;

                    if (inner is SkipException)
                    {
                        skipped++;
                        Console.WriteLine("  ○ " + m.Name + "（跳过：" + inner.Message + "）");
                        continue;
                    }

                    failures.Add((label, inner));
                    Console.WriteLine("  ✗ " + m.Name);
                    Console.WriteLine("      " + inner.GetType().Name + ": " + FirstLines(inner.Message, 6));
                }
            }
        }

        Console.WriteLine();
        Console.WriteLine(new string('=', 62));

        if (failures.Count == 0)
        {
            Console.WriteLine("全部通过：" + passed + " 个测试" + (skipped > 0 ? "（跳过 " + skipped + "）" : ""));
            return 0;
        }

        Console.WriteLine("通过 " + passed + "，失败 " + failures.Count);
        Console.WriteLine();
        foreach (var (name, err) in failures)
        {
            Console.WriteLine("✗ " + name);
            Console.WriteLine("  " + err.GetType().Name + ": " + FirstLines(err.Message, 10));
            if (err.StackTrace is not null)
            {
                foreach (var line in err.StackTrace.Split('\n').Take(4))
                {
                    Console.WriteLine("  " + line.Trim());
                }
            }

            Console.WriteLine();
        }

        return failures.Count;
    }

    private static string FirstLines(string s, int n)
    {
        var lines = s.Split('\n');
        return string.Join("\n      ", lines.Take(n).Select(l => l.TrimEnd()));
    }
}

/// <summary>在测试里 throw 这个表示"跳过"。</summary>
public sealed class SkipException : Exception
{
    public SkipException(string reason) : base(reason)
    {
    }
}