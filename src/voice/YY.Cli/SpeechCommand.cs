using System.Diagnostics;
using System.Text;
using YY.Interop;

namespace YY.Cli;

/// <summary>语音落地通道自检：yy speech inject（降级链注入）与 yy speech doctor（体检）。</summary>
internal static class SpeechCommand
{
    public static int Run(string[] args)
    {
        Console.OutputEncoding = Encoding.UTF8;

        var positional = CliArgs.Positionals(args);
        var sub = positional.FirstOrDefault();

        return sub switch
        {
            "doctor" => Doctor(args),
            "inject" => Inject(positional.Skip(1).ToArray(), args),
            _ => Usage(),
        };
    }

    private static int Usage()
    {
        Console.Error.WriteLine("用法：");
        Console.Error.WriteLine("  yy speech inject \"<文本>\" [--mode type] [--pid N] [--verify]");
        Console.Error.WriteLine("      降级链（EM_REPLACESEL → 合成打字）写进**当前前台**窗口；");
        Console.Error.WriteLine("      --mode type 强制合成打字；--pid 只在进程一致时注入；--verify 激活 + 读回验证 + 还原原文");
        Console.Error.WriteLine("  yy speech doctor [--all]");
        Console.Error.WriteLine("      体检当前前台窗口能否接收注入；--all 扫描全系统可见窗口（只读）");
        return 2;
    }

    /// <summary>降级链自测：把文本写进**当前前台**窗口（先把目标点聚焦好再运行）。</summary>
    private static int Inject(string[] positional, string[] args)
    {
        var text = positional.FirstOrDefault() ?? "YY 注入测试 123";
        var target = ForegroundWindow.Handle;
        var pid = ForegroundWindow.ProcessIdOf(target);
        var mode = CliArgs.Value(args, "--mode");
        var expected = int.TryParse(CliArgs.Value(args, "--pid"), out var ep) ? ep : pid;

        Console.WriteLine("前台进程: " + pid + " (" + SafeName(pid) + ")" + (expected != pid ? " 期望=" + expected : ""));

        if (target == IntPtr.Zero)
        {
            Console.Error.WriteLine("没有前台窗口（当前会话可能不是交互式桌面），不注入");
            return 1;
        }

        // --verify 会自己把目标窗口激活，所以不受"必须已经是前台"的限制
        if (Array.IndexOf(args, "--verify") >= 0)
        {
            return InjectVerified(expected, text);
        }

        if (expected != pid)
        {
            Console.Error.WriteLine("前台进程与 --pid 不一致，拒绝注入（避免把字打进别的窗口）");
            return 3;
        }

        if (string.Equals(mode, "type", StringComparison.OrdinalIgnoreCase))
        {
            var forced = TextInject.TryType(target, text);
            Console.WriteLine("结果: " + (forced ? "合成打字成功（强制）" : "合成打字失败"));
            return forced ? 0 : 1;
        }

        if (TextInject.TryReplaceSelection(target, text))
        {
            Console.WriteLine("结果: EM_REPLACESEL 成功");
            return 0;
        }

        if (TextInject.TryType(target, text))
        {
            Console.WriteLine("结果: 合成打字成功");
            return 0;
        }

        Console.WriteLine("结果: 两种降级都失败");
        return 1;
    }

    /// <summary>
    /// 全链路体检：把"当前前台窗口能不能接收语音注入"的每一环都打出来。
    /// 专治"有的窗口能打、有的不能" —— 一眼看出卡在哪一环。
    /// </summary>
    private static int Doctor(string[] args)
    {
        if (Array.IndexOf(args, "--all") >= 0)
        {
            return DoctorAll();
        }

        var target = ForegroundWindow.Handle;
        var pid = ForegroundWindow.ProcessIdOf(target);
        var cls = ForegroundWindow.ClassNameOf(target);

        Console.WriteLine("前台窗口: pid=" + pid + " (" + SafeName(pid) + ")");
        Console.WriteLine("  类名: " + (cls.Length > 0 ? cls : "(none)"));
        Console.WriteLine("  整块屏幕: " + ForegroundWindow.IsFullscreen(target));
        Console.WriteLine("  Chromium 系: " + ForegroundWindow.IsChromiumLike(target));
        Console.WriteLine("  焦点控件: " + (TextInject.FocusedClassName(target) is { Length: > 0 } c ? c : "(无)"));
        Console.WriteLine("  可编辑元素持有焦点: " + UiaDoctor.HasEditableFocus(target));
        Console.WriteLine();

        Console.WriteLine("UI Automation 视图:");
        Console.WriteLine("  " + UiaDoctor.Describe(target));

        return 0;
    }

    /// <summary>
    /// 扫描**全系统**所有可见顶层窗口，逐个体检"能不能接收语音注入"。
    ///
    /// 这就是"对整个 Windows 检查"：不猜、不逐个应用试，直接列出每个窗口的结论。
    /// 只读操作，不会往任何窗口写东西。
    /// </summary>
    private static int DoctorAll()
    {
        var handles = Win32Windows.VisibleTopLevel();

        Console.WriteLine("扫描 " + handles.Count + " 个可见窗口……");
        Console.WriteLine();

        var injectable = 0;

        foreach (var (hwnd, pid, cls, title) in handles)
        {
            if (hwnd == IntPtr.Zero || title.Length == 0)
            {
                continue;
            }

            var conclusion = UiaDoctor.QuickVerdict(hwnd, out var detail);
            if (conclusion)
            {
                injectable++;
            }

            Console.WriteLine((conclusion ? "✅ " : "✗  ")
                              + SafeName(pid) + " [" + cls + "] " + Short(title));
            Console.WriteLine("     " + detail);
        }

        Console.WriteLine();
        Console.WriteLine("可注入窗口: " + injectable + " / " + handles.Count);
        return 0;
    }

    private static string Short(string value) =>
        value.Length <= 40 ? value : value[..40] + "…";

    /// <summary>
    /// 端到端验证注入：激活窗口 → UIA 设焦点 → 合成打字 → **读回**确认 →
    /// 失败则回退 UIA 设值 → 最后恢复原内容。全程有证据，不靠"调用成功"自欺。
    /// </summary>
    private static int InjectVerified(int pid, string text)
    {
        // 优先用"当前前台窗口"（用户正在操作的那个），它才是正确的那个窗口；
        // MainWindowOf 只取第一个有标题的顶层窗口，多窗口时可能选错。
        var hwnd = ForegroundWindow.CurrentProcessId() == pid
            ? ForegroundWindow.Handle
            : Win32Windows.MainWindowOf(pid);

        if (hwnd == IntPtr.Zero)
        {
            Console.Error.WriteLine("找不到该进程的主窗口");
            return 1;
        }

        var before = UiaDoctor.ReadBox(hwnd, out var box);
        Console.WriteLine("before: length=" + before.Length + " value=[" + before.Replace("\n", "\\n") + "]");

        var active = ForegroundWindow.Activate(hwnd);
        Console.WriteLine("激活目标窗口: " + active);
        Thread.Sleep(250);

        var focused = UiaDoctor.FocusBox(box);
        Console.WriteLine("UIA 设焦点: " + focused);
        Thread.Sleep(150);

        var typed = TextInject.TryType(hwnd, text);
        Thread.Sleep(400);

        var after = UiaDoctor.ReadBox(hwnd, out _);
        var grew = after.Length > before.Length;
        Console.WriteLine("合成打字调用=" + typed + "  读回长度 " + before.Length + " -> " + after.Length + "  生效=" + grew);

        var method = grew ? "type" : "none";

        if (!grew)
        {
            Console.WriteLine("回退：UIA 设值");
            UiaDoctor.SetBox(box, before + text);
            Thread.Sleep(300);
            var again = UiaDoctor.ReadBox(hwnd, out _);
            Console.WriteLine("UIA 设值后长度: " + again.Length + " 生效=" + (again.Length > before.Length));
            method = again.Length > before.Length ? "uia" : "none";
        }

        // 恢复原内容
        if (method != "none")
        {
            UiaDoctor.SetBox(box, before);
            Console.WriteLine("已恢复原内容");
        }

        Console.WriteLine("结论: " + (method == "none" ? "注入失败" : "注入成功（" + method + "）"));
        return method == "none" ? 1 : 0;
    }

    private static string SafeName(int pid)
    {
        try
        {
            return Process.GetProcessById(pid).ProcessName;
        }
        catch
        {
            return "?";
        }
    }
}
