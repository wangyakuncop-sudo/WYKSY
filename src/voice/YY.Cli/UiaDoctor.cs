using System.Windows.Automation;

namespace YY.Cli;

/// <summary>
/// 语音注入的"体检器"：只读地判断当前前台窗口能不能接收语音文本，并给出结论。
///
/// ── 为什么需要它 ───────────────────────────────
/// 用户看到的现象是"有的窗口能打、有的不能"，而日志只能说明 SendInput 调用成功。
/// 真正的判据是：**页面里有没有一个已获得焦点、可写的输入控件**。
/// 这个工具把每一环都打出来，直接指出卡在哪里。
/// </summary>
internal static class UiaDoctor
{
    /// <summary>可能接收文本的控件：Edit / Document / ComboBox（Google 翻译的输入区就是 ComboBox）。</summary>
    private static readonly Condition Editable = new OrCondition(
        new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Edit),
        new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Document),
        new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.ComboBox));

    /// <summary>页面里是否已有可编辑元素持有键盘焦点（决定合成打字能不能生效）。</summary>
    public static bool HasEditableFocus(IntPtr hwnd)
    {
        try
        {
            var root = AutomationElement.FromHandle(hwnd);
            if (root is null)
            {
                return false;
            }

            var scope = root;

            var candidates = scope.FindAll(TreeScope.Descendants, Editable);

            for (var i = 0; i < candidates.Count; i++)
            {
                var e = candidates[i];
                try
                {
                    if (!e.Current.HasKeyboardFocus || !e.Current.IsKeyboardFocusable)
                    {
                        continue;
                    }

                    var cls = e.Current.ClassName ?? string.Empty;
                    if (cls.Contains("Omnibox", StringComparison.OrdinalIgnoreCase))
                    {
                        continue;
                    }

                    if (e.Current.ControlType == ControlType.Document && cls == "RootWebArea")
                    {
                        continue;
                    }

                    return true;
                }
                catch
                {
                    // 元素失效
                }
            }
        }
        catch
        {
            // UIA 不可用
        }

        return false;
    }

    /// <summary>读目标窗口里"将被写入的那个控件"的值。</summary>
    public static string ReadBox(IntPtr hwnd, out AutomationElement? box)
    {
        box = null;

        try
        {
            var root = AutomationElement.FromHandle(hwnd);
            if (root is null)
            {
                return string.Empty;
            }

            var scope = root;

            var edits = scope.FindAll(TreeScope.Descendants, Editable);

            AutomationElement? last = null;
            for (var i = 0; i < edits.Count; i++)
            {
                var e = edits[i];
                var cls = e.Current.ClassName ?? string.Empty;
                if (cls.Contains("Omnibox", StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }

                try
                {
                    if (e.TryGetCurrentPattern(ValuePattern.Pattern, out var vp) && !((ValuePattern)vp).Current.IsReadOnly)
                    {
                        last = e;
                    }
                }
                catch
                {
                    // 控件失效
                }
            }

            box = last;
            if (last is null)
            {
                return string.Empty;
            }

            var pattern = (ValuePattern)last.GetCurrentPattern(ValuePattern.Pattern);
            return pattern.Current.Value ?? string.Empty;
        }
        catch
        {
            return string.Empty;
        }
    }

    public static bool FocusBox(AutomationElement? box)
    {
        try
        {
            box?.SetFocus();
            return box is not null;
        }
        catch
        {
            return false;
        }
    }

    public static bool SetBox(AutomationElement? box, string value)
    {
        try
        {
            if (box is null)
            {
                return false;
            }

            ((ValuePattern)box.GetCurrentPattern(ValuePattern.Pattern)).SetValue(value);
            return true;
        }
        catch
        {
            return false;
        }
    }

    /// <summary>快速判定：这个窗口现在能不能接收语音注入（只读）。</summary>
    public static bool QuickVerdict(IntPtr hwnd, out string detail)
    {
        try
        {
            var root = AutomationElement.FromHandle(hwnd);
            if (root is null)
            {
                detail = "无法取得 UIA 根元素";
                return false;
            }

            var doc = root.FindFirst(TreeScope.Descendants,
                new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Document));

            var scope = doc ?? root;
            var edits = scope.FindAll(TreeScope.Descendants, Editable);

            for (var i = 0; i < edits.Count; i++)
            {
                var e = edits[i];
                var cls = e.Current.ClassName ?? string.Empty;

                if (cls.Contains("Omnibox", StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }

                try
                {
                    if (e.TryGetCurrentPattern(ValuePattern.Pattern, out var vp) && !((ValuePattern)vp).Current.IsReadOnly)
                    {
                        detail = "可写控件: " + cls + " name=[" + e.Current.Name + "]";
                        return true;
                    }
                }
                catch
                {
                    // 控件失效，继续看下一个
                }
            }

            detail = doc is null ? "无页面文档，也没有可写输入框" : "页面里没有已激活的可写输入框";
            return false;
        }
        catch (Exception ex)
        {
            detail = "诊断失败: " + ex.GetType().Name;
            return false;
        }
    }

    public static string Describe(IntPtr target)
    {
        try
        {
            var root = AutomationElement.FromHandle(target);
            if (root is null)
            {
                return "无法从 HWND 取得 UIA 根元素";
            }

            var report = new System.Text.StringBuilder();

            var doc = root.FindFirst(TreeScope.Descendants,
                new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Document));

            var scope = doc ?? root;
            report.AppendLine(doc is not null ? "页面文档: 有" : "页面文档: 无（不是浏览器页面？）");

            var edits = scope.FindAll(TreeScope.Descendants, Editable);

            AutomationElement? picked = null;
            var writable = 0;

            for (var i = 0; i < edits.Count; i++)
            {
                var e = edits[i];
                var cls = e.Current.ClassName ?? string.Empty;
                var isChrome = cls.Contains("Omnibox", StringComparison.OrdinalIgnoreCase);

                var canWrite = false;
                try
                {
                    canWrite = e.TryGetCurrentPattern(ValuePattern.Pattern, out var vp)
                               && !((ValuePattern)vp).Current.IsReadOnly;
                }
                catch
                {
                    // 控件在枚举后失效
                }

                if (canWrite && !isChrome)
                {
                    writable++;
                    picked = e;
                }

                report.AppendLine("  [" + (i + 1) + "] " + cls + " name=[" + e.Current.Name + "]"
                                  + (isChrome ? " (浏览器自带，跳过)" : canWrite ? " ✅可写" : " ✗不可写"));
            }

            report.AppendLine();
            report.AppendLine("结论: " + (picked is not null
                ? "可注入 —— 将写入 " + picked.Current.ClassName + " name=[" + picked.Current.Name + "]"
                : "不可注入 —— 页面里没有已激活的可写输入框，请先用鼠标点中要输入的地方"));

            return report.ToString().TrimEnd();
        }
        catch (Exception ex)
        {
            return "UIA 诊断失败: " + ex.GetType().Name + " " + ex.Message;
        }
    }
}
