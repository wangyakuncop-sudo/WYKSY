using System.Threading.Tasks;
using System.Windows.Automation;
using YY.Core.Diagnostics;

namespace YY.Interop;

/// <summary>
/// 用 UI Automation 直接把文本写进当前窗口的输入控件。
///
/// ── 为什么需要（2026-12-02 实测）──────────────────────
/// Chromium / Electron 系拒绝第三方 TSF 编辑会话，又把焦点留在顶层框架
/// <c>Chrome_WidgetWin_1</c>，合成的键事件因此无人接收。
/// 但它们实现了 UIA 的 <c>ValuePattern</c>（输入框可读可写），
/// 而且**不需要抢焦点、不需要改线程输入队列**。
///
/// ── 选错控件的坑（2026-12-02 深夜实测）───────────────
/// 一个窗口里往往有好几个 Edit：DSH 的窗口里就有
/// <c>GAkraW_searchInput</c>（侧栏搜索框）和 <c>GRgSLq_input</c>（消息输入框）。
/// 之前取「Document 下第一个 Edit」→ 文字被写进侧栏搜索框，表现就是「输不进去」。
/// 现在按「焦点元素 → 焦点元素后代 → 取最后一个 Edit」的顺序选，并且把选中的控件记进日志。
///
/// ── 限制（必须认账）────────────────────────────────
/// · <c>ValuePattern.SetValue</c> 只能**整体替换**：先读旧值再把新文本拼进去；
/// · 光标会跑到末尾（对"说完往框里加一句"够用）；
/// · <c>contenteditable</c> 富文本区常常没有 ValuePattern —— 那时只能靠合成打字。
///
/// ── 生命周期（全局静态状态，必须知道）───────────────
/// 本类是**进程级静态类**，没有实例、没有 Dispose：
/// · 内部有一份「UIA 不可用窗口」记忆（hwnd → 到期时刻，TTL 2 分钟），
///   存在静态 <c>ConcurrentDictionary</c> 里，**不随任何对象释放，也没有 Clear/Reset 入口**；
/// · 它只在进程存活期间有效，进程退出即消失（不落盘、不跨进程）；
/// · 因此同一进程内对同一 hwnd 的所有调用共享这份记忆；窗口换 hwnd（关掉重开）自然不受影响。
/// </summary>
public static class UiaInject
{
    /// <summary>
    /// UIA 调用的超时上限。跨进程 UIA 在目标繁忙时会**阻塞**（实测可卡 1–2 秒），
    /// 而我们的调用发生在语音流程里 —— 卡住就等于麦克风指示灯一直亮着、用户以为死机。
    /// 超时即放弃该策略，降级到合成打字（那条路是异步安全的）。
    ///
    /// ── 2026-12-03：1500 → 300（按 133 次真实识别的日志下调）──────
    /// UIA 正常时一次调用只要 10–30 ms；而 110 次注入里有 16 次是连续两次「超时 1500 ms」，
    /// 每次白等 3 秒 —— 占「松手到出字」总时间的 75%。
    /// 更关键的是**等完也没有收益**：超时之后代码走的还是「打字 + 无法验证」(type-unverified)，
    /// 与不等是同一条路。所以上限压到 300 ms：正常调用不受影响，卡住的调用只白等 300 ms。
    /// </summary>
    private const int UiaTimeoutMs = 300;

    /// <summary>
    /// 打字后读回的重试节奏：每 <see cref="ReadbackStepMs"/> 读一次，最多 <see cref="ReadbackTries"/> 次。
    /// 原来是固定 <c>Sleep(120)</c> 后读一次 —— 实测 34 个字的打字本身只要 163 ms，那 120 ms 是白等；
    /// 而读回一旦超时又要再等满一整个超时。
    /// </summary>
    private const int ReadbackStepMs = 30;

    /// <summary>读回最多试几次（最坏 3 × 30 ms，而不是固定 120 ms 再加一次可能超时的读回）。</summary>
    private const int ReadbackTries = 3;

    /// <summary>
    /// 每个窗口的「UIA 不可用」记忆（hwnd → 到期时刻）。
    ///
    /// ── 为什么需要（2026-12-04 实测）──────────────
    /// 有些窗口的 UIA 提供程序常年不响应（本次是 WorkBuddy/Chromium）：一句 5.3 s 的话，
    /// 「设置焦点」和「读回(前)」各撞满 300 ms，注入段稳定 650 ms —— 白等到最后走的还是盲打。
    /// 更糟的是**超时只是放弃等待，底层 UIA 请求仍在后台跑**，它可能把焦点抢走，
    /// 于是随后的打字因为「目标已不是前台」整句丢弃（23:46 实测丢了一句）。
    ///
    /// 所以：超时就按窗口记一笔，2 分钟内不再对该窗口发起 UIA 调用，直接走合成打字。
    /// 窗口换了（hwnd 不同）自然不受影响；用户关掉重开也是新 hwnd。
    /// </summary>
    private static readonly System.Collections.Concurrent.ConcurrentDictionary<IntPtr, long> UnusableUntil = new();

    private const int UnusableTtlMs = 120_000;

    private static bool IsKnownUnusable(IntPtr target) =>
        target != IntPtr.Zero
        && UnusableUntil.TryGetValue(target, out var until)
        && Environment.TickCount64 < until;

    private static void MarkUnusable(IntPtr target)
    {
        if (target != IntPtr.Zero)
        {
            UnusableUntil[target] = Environment.TickCount64 + UnusableTtlMs;
            Log.Info("UIA：该窗口 UIA 不可用，后续 " + (UnusableTtlMs / 1000) + " 秒内直接走合成打字");
        }
    }

    private static void ClearUnusable(IntPtr target) => UnusableUntil.TryRemove(target, out _);

    /// <summary>在独立任务里执行 UIA 操作，超过 <see cref="UiaTimeoutMs"/> 就放弃。</summary>
    private static bool RunGuarded(IntPtr target, Func<bool> work, string what)
    {
        try
        {
            var ok = Task.Run(work).WaitAsync(TimeSpan.FromMilliseconds(UiaTimeoutMs)).GetAwaiter().GetResult();
            ClearUnusable(target);
            return ok;
        }
        catch (TimeoutException)
        {
            Log.Warn("UIA： " + what + " 超时（" + UiaTimeoutMs + "ms），放弃该策略");
            MarkUnusable(target);
            return false;
        }
        catch (Exception ex)
        {
            Log.Warn("UIA： " + what + " 失败 " + ex.GetType().Name);
            return false;
        }
    }

    /// <summary>读值也带超时；超时按"读不到"处理，并按窗口记一笔不可用。</summary>
    private static (bool Ok, string Value) RunGuardedRead(IntPtr target, Func<(bool, string)> work, string what)
    {
        try
        {
            var result = Task.Run(work).WaitAsync(TimeSpan.FromMilliseconds(UiaTimeoutMs)).GetAwaiter().GetResult();
            ClearUnusable(target);
            return result;
        }
        catch (TimeoutException)
        {
            Log.Warn("UIA： " + what + " 超时（" + UiaTimeoutMs + "ms）");
            MarkUnusable(target);
            return (false, string.Empty);
        }
        catch
        {
            return (false, string.Empty);
        }
    }

    /// <summary>
    /// 读目标窗口里"将被写入的那个控件"的当前值（给预览用：记住原文，定稿时才能精确还原）。
    /// 读不到（无 ValuePattern / UIA 不可用）返回 false。
    /// </summary>
    public static bool TryReadValue(IntPtr target, out string value)
    {
        value = string.Empty;

        if (IsKnownUnusable(target))
        {
            return false;
        }

        // 只认"持有键盘焦点 + 可写"的那个控件：绝不退到"第一个可写控件"——
        // Chromium 页面里第一个可写控件往往是地址栏（Omnibox），碰它是 I13 红线。
        var r = RunGuardedRead(target, () => ReadFocusedValue(target), "读预览原文");
        value = r.Value;
        return r.Ok;
    }

    private static (bool Ok, string Value) ReadFocusedValue(IntPtr target)
    {
        try
        {
            var root = AutomationElement.FromHandle(target);
            var focused = root.FindFirst(TreeScope.Descendants,
                new AndCondition(
                    new PropertyCondition(AutomationElement.HasKeyboardFocusProperty, true),
                    new PropertyCondition(AutomationElement.IsValuePatternAvailableProperty, true)));

            if (focused is null || IsBrowserChrome(focused))
            {
                return (false, string.Empty);
            }

            if (!focused.TryGetCurrentPattern(ValuePattern.Pattern, out var pattern))
            {
                return (false, string.Empty);
            }

            var vp = (ValuePattern)pattern;
            return vp.Current.IsReadOnly ? (false, string.Empty) : (true, vp.Current.Value ?? string.Empty);
        }
        catch
        {
            return (false, string.Empty);
        }
    }

    /// <summary>
    /// 把目标控件整个值设为 <paramref name="newValue"/>（给预览用：原文 + 预览文字）。
    /// 只改 ValuePattern，**不发按键、不碰焦点**，所以对 Chromium 也安全。
    /// </summary>
    public static bool TrySetValue(IntPtr target, string newValue)
    {
        if (IsKnownUnusable(target))
        {
            return false;
        }

        return RunGuarded(target, () => TrySetValueCore(target, newValue), "写预览");
    }

    private static bool TrySetValueCore(IntPtr target, string newValue)
    {
        try
        {
            var root = AutomationElement.FromHandle(target);
            var element = root.FindFirst(TreeScope.Descendants,
                new AndCondition(
                    new PropertyCondition(AutomationElement.HasKeyboardFocusProperty, true),
                    new PropertyCondition(AutomationElement.IsValuePatternAvailableProperty, true)));

            if (element is null || IsBrowserChrome(element))
            {
                return false;
            }

            if (!element.TryGetCurrentPattern(ValuePattern.Pattern, out var pattern))
            {
                return false;
            }

            var vp = (ValuePattern)pattern;

            if (vp.Current.IsReadOnly)
            {
                return false;
            }

            vp.SetValue(newValue);

            // ── 写后必须读回（2026-12-04 实测事故）──────────────────
            // DSH / React 受控输入：SetValue 不抛异常、返回成功，但框架把值丢掉了，
            // 读回仍是空串。之前只看"没抛异常"就当写入成功 → 日志写"已写入前台应用"，
            // 用户看到的是输入框空空如也。读回不等于写入值 → 返回 false，让调用方退回合成打字。
            Thread.Sleep(60);

            var readBack = vp.Current.Value ?? string.Empty;

            if (!string.Equals(readBack, newValue, StringComparison.Ordinal))
            {
                Log.Info("UIA：SetValue 未生效（读回 " + readBack.Length + " 字，期望 " + newValue.Length
                         + " 字）→ 该控件会丢弃 UIA 写入，改走合成打字");
                return false;
            }

            return true;
        }
        catch (Exception ex)
        {
            Log.Debug("UIA：写预览失败 " + ex.GetType().Name);
            return false;
        }
    }

    /// <summary>把 <paramref name="text"/> 追加进目标窗口里最可能是"正在输入"的控件。成功返回 true。</summary>
    public static bool TryAppend(IntPtr target, string text)
    {
        if (IsKnownUnusable(target))
        {
            return false;
        }

        return RunGuarded(target, () => TryAppendCore(target, text), "UIA 设值");
    }

    private static bool TryAppendCore(IntPtr target, string text)
    {
        try
        {
            var root = AutomationElement.FromHandle(target);
            if (root is null)
            {
                return false;
            }

            var element = FindWritable(root, out var how);
            if (element is null)
            {
                Log.Info("UIA：没找到可写的输入控件（" + how + "）");
                return false;
            }

            if (!element.TryGetCurrentPattern(ValuePattern.Pattern, out var pattern))
            {
                Log.Info("UIA：控件 " + Describe(element) + " 不支持 ValuePattern");
                return false;
            }

            var valuePattern = (ValuePattern)pattern;
            if (valuePattern.Current.IsReadOnly)
            {
                Log.Info("UIA：控件 " + Describe(element) + " 只读");
                return false;
            }

            var existing = valuePattern.Current.Value ?? string.Empty;
            var merged = existing.Length == 0 || char.IsWhiteSpace(existing[^1])
                ? existing + text
                : existing + " " + text;

            valuePattern.SetValue(merged);

            Log.Info("UIA：写入成功（" + Describe(element) + "，经 " + how + "，长度 "
                     + existing.Length + " -> " + merged.Length + "）");
            return true;
        }
        catch (Exception ex)
        {
            Log.Warn("UIA：写入失败 " + ex.GetType().Name + " " + ex.Message);
            return false;
        }
    }

    /// <summary>
    /// 「可能接收文本」的控件类型。
    ///
    /// ⚠️ 不能只认 Edit / Document：
    /// Google 翻译的输入区在 UIA 里是 **ComboBox**（class <c>er8xn</c>，名"原文"），
    /// 只按 Edit 找会整块漏掉，表现就是"这个网站怎么都输入不进去"（2026-12-02 实测）。
    /// </summary>
    private static readonly Condition EditableCondition = new OrCondition(
        new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Edit),
        new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.Document),
        new PropertyCondition(AutomationElement.ControlTypeProperty, ControlType.ComboBox));

    /// <summary>
    /// 把焦点落到"真正可编辑"的元素上。
    ///
    /// ── 为什么需要（2026-12-02 GitHub 实测）──────────────
    /// 用户点击的常常不是 input 本身（GitHub 的 "Search or jump to..." 是个按钮），
    /// 或页面把焦点留在顶层框架 <c>Chrome_WidgetWin_1</c>。此时合成键事件被 Chromium 直接丢弃：
    /// 日志写着"写入成功"，框里却没有字。
    /// 这里用 **UIA 标准的 <c>SetFocus()</c>**（不是 AttachThreadInput，不会破坏线程输入队列），
    /// 把焦点推到可写控件上，然后再合成打字。
    /// </summary>
    public static bool EnsureFocus(IntPtr target)
    {
        if (IsKnownUnusable(target))
        {
            Log.Debug("UIA：该窗口 UIA 已知不可用，跳过设置焦点");
            return false;
        }

        return RunGuarded(target, () => EnsureFocusCore(target), "设置焦点");
    }

    private static bool EnsureFocusCore(IntPtr target)
    {
        try
        {
            var root = AutomationElement.FromHandle(target);
            if (root is null)
            {
                return false;
            }

            // ① 已经有一个可编辑元素持有键盘焦点（含 Word 正文 _WwG 这类只有 TextPattern 的）→ 什么都不做
            if (HasEditableKeyboardFocus(root))
            {
                return true;
            }

            // ② 页面里恰好只有**一个**可写控件 → 设焦点到它（没有歧义）
            var writable = WritableInPage(root);
            if (writable.Count == 1)
            {
                writable[0].SetFocus();
                Log.Info("UIA：页面只有一个可写控件，已把焦点设到 " + Describe(writable[0]));
                return true;
            }

            // ③ 多个可写控件又没有焦点 → **不设**。
            //    Word 就是这种情况：正文（_WwG）没有 ValuePattern，而「字体」「字号」「Microsoft 搜索」
            //    全都"可写"。一旦按可写性挑，焦点会被设到字体框上 —— 比打不进去严重得多。
            Log.Info("UIA：没有可编辑元素持有焦点（候选 " + writable.Count + " 个），不调整焦点");
            return false;
        }
        catch (Exception ex)
        {
            Log.Warn("UIA：设置焦点失败 " + ex.GetType().Name + " " + ex.Message);
            return false;
        }
    }

    /// <summary>
    /// 带**读回验证**的注入：先合成打字，再用 UIA 读一次目标控件，
    /// 长度没变就说明键被目标应用丢弃了，回退到 UIA 设值。
    ///
    /// ── 为什么必须验证（2026-12-02 教训）──────────────
    /// <c>SendInput</c> 返回成功只代表"系统收下了按键"，不代表目标应用接住了。
    /// Chromium/Electron 在"页面里没有聚焦的可编辑元素"时会静默丢弃这些键 ——
    /// 日志写着"写入成功"，框里却一个字没有。这种"假成功"比明确失败更难排查。
    /// </summary>
    public static bool TryTypeVerified(IntPtr target, string text, out string method)
    {
        method = "none";

        // 已知该窗口 UIA 不可用（多半是同一句话里 EnsureFocus 刚超时）→ 连"读回(前)"都不做，
        // 再付一次 300 ms 也只会得到同样的结果。
        var before = IsKnownUnusable(target)
            ? (Ok: false, Value: string.Empty)
            : RunGuardedRead(target, () => ReadValue(target), "读回(前)");

        if (!before.Ok)
        {
            // 读不到值（不是可写控件 / UIA 不可用）→ 只能老老实实发键，结果无法验证
            method = TextInject.TryType(target, text) ? "type-unverified" : "none";
            return method != "none";
        }

        if (TextInject.TryType(target, text))
        {
            // 给目标一点时间处理键事件，再读回。
            // 2026-12-03：原来是固定 Sleep(120) 再读一次；实测打字本身很快、那 120 ms 白等，
            // 而读回一旦卡住又要等满一整个超时。改成短轮询：变了就立刻返回。
            var after = PollReadbackUntilGrown(target, before.Value.Length);

            if (after.Ok && after.Value.Length > before.Value.Length)
            {
                method = "type";
                Log.Info("UIA：合成打字已验证生效（长度 " + before.Value.Length + " -> " + after.Value.Length + "）");
                return true;
            }

            Log.Info("UIA：合成打字**未生效**（长度 " + before.Value.Length + " -> "
                     + (after.Ok ? after.Value.Length.ToString() : "?") + "），回退到 UIA 设值");
        }

        return TryAppend(target, text) ? SetMethod(ref method, "uia") : false;
    }

    /// <summary>
    /// 等目标控件的值真的变长：每 <see cref="ReadbackStepMs"/> 读一次，最多 <see cref="ReadbackTries"/> 次。
    /// **第一次就读不回来时立即返回**（UIA 不可用），否则每次重试都要再付一整个 <see cref="UiaTimeoutMs"/>。
    /// </summary>
    private static (bool Ok, string Value) PollReadbackUntilGrown(IntPtr target, int baseline)
    {
        var last = (Ok: false, Value: string.Empty);

        for (var attempt = 0; attempt < ReadbackTries; attempt++)
        {
            Thread.Sleep(ReadbackStepMs);

            last = RunGuardedRead(target, () => ReadValue(target), "读回(后)");

            if (!last.Ok || last.Value.Length > baseline)
            {
                return last;
            }
        }

        return last;
    }

    private static bool SetMethod(ref string method, string value)
    {
        method = value;
        return true;
    }

    /// <summary>
    /// 读目标窗口里"将被写入的那个控件"的当前值。
    ///
    /// 两级：
    /// · <c>ValuePattern</c> —— 普通输入框；
    /// · <c>TextPattern.GetText()</c> —— **Word 正文（_WwG）这类只有文本模式的富编辑区**，
    ///   它没有 ValuePattern，不给读回就无法验证打字是否生效（2026-12-02 实测）。
    /// </summary>
    private static (bool Ok, string Value) ReadValue(IntPtr target)
    {
        try
        {
            var root = AutomationElement.FromHandle(target);
            if (root is null)
            {
                return (false, string.Empty);
            }

            var element = FindTypingTarget(root, out _);
            if (element is null)
            {
                return (false, string.Empty);
            }

            if (element.TryGetCurrentPattern(ValuePattern.Pattern, out var vp))
            {
                return (true, ((ValuePattern)vp).Current.Value ?? string.Empty);
            }

            if (element.TryGetCurrentPattern(TextPattern.Pattern, out var tp))
            {
                var range = ((TextPattern)tp).DocumentRange;
                // 只取前 2000 字符做长度对比，整篇文档可能很长
                return (true, range.GetText(2000));
            }

            return (false, string.Empty);
        }
        catch
        {
            return (false, string.Empty);
        }
    }

    /// <summary>
    /// 找"打字目标"：**持有键盘焦点的可编辑元素**（含没有 ValuePattern 的 Word 正文）。
    /// 与 <see cref="FindWritable"/> 的区别：后者要求 ValuePattern（用于 UIA 设值），
    /// 打字不需要 —— 只要焦点在那儿，合成键就能进去。
    /// </summary>
    private static AutomationElement? FindTypingTarget(AutomationElement root, out string how)
    {
        try
        {
            var candidates = root.FindAll(TreeScope.Descendants, EditableCondition);

            for (var i = 0; i < candidates.Count; i++)
            {
                var e = candidates[i];

                try
                {
                    if (!e.Current.HasKeyboardFocus || !e.Current.IsKeyboardFocusable || IsBrowserChrome(e))
                    {
                        continue;
                    }

                    // 整页根文档不算
                    if (e.Current.ControlType == ControlType.Document && e.Current.ClassName == "RootWebArea")
                    {
                        continue;
                    }

                    how = "持有键盘焦点的 " + e.Current.ControlType.ProgrammaticName;
                    return e;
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

        how = "没有可编辑元素持有键盘焦点";
        return null;
    }

    private static AutomationElement? FindWritable(AutomationElement root, out string how)
    {
        // ── 选择策略（对标微软 TSF：**只认真实键盘焦点，不猜**）──────────
        // 猜错会把字写进别的输入框（侧栏搜索、地址栏），比"打不进去"更糟。

        // ① 页面内真正持有键盘焦点的可编辑元素 —— 这是用户正在输入的地方，最可信
        var focusedInPage = PageElementWithKeyboardFocus(root);
        if (focusedInPage is not null)
        {
            how = "页面内有键盘焦点的控件";
            return focusedInPage;
        }

        // ② 全局焦点元素，且确实属于目标窗口
        try
        {
            var focused = AutomationElement.FocusedElement;
            if (focused is not null && IsWritable(focused) && !IsBrowserChrome(focused) && BelongsTo(focused, root))
            {
                how = "全局焦点元素";
                return focused;
            }
        }
        catch
        {
            // 焦点元素拿不到就继续
        }

        // ③ 页面里**唯一**的可写控件：没有歧义，可以安全使用
        var writable = WritableInPage(root);
        if (writable.Count == 1)
        {
            how = "页面内唯一的可写控件";
            return writable[0];
        }

        // ④ 多个可写控件又没有焦点 → 不猜，报告数量让调用方提示用户
        how = writable.Count == 0
            ? "页面内没有可写的输入控件（先用鼠标点中要输入的地方）"
            : "页面内有 " + writable.Count + " 个可写输入框但没有一个持有焦点（先点中要输入的那个）";

        return null;
    }

    /// <summary>
    /// 页面里是否已有"可编辑元素"持有键盘焦点。
    ///
    /// 覆盖两类：
    /// · <c>Edit</c> + <c>ValuePattern</c>：普通输入框；
    /// · <c>Document</c> + 键盘焦点：<c>contenteditable</c> 富文本编辑器（知乎/公众号/代码编辑器常见），
    ///   它没有 ValuePattern，UIA 写不进去，但**合成打字完全可用** —— 这类不该被跳过。
    /// </summary>
    private static bool HasEditableKeyboardFocus(AutomationElement root)
    {
        try
        {
            var scope = root;

            var candidates = scope.FindAll(TreeScope.Descendants, EditableCondition);

            for (var i = 0; i < candidates.Count; i++)
            {
                var e = candidates[i];

                try
                {
                    if (!e.Current.HasKeyboardFocus || !e.Current.IsKeyboardFocusable || IsBrowserChrome(e))
                    {
                        continue;
                    }

                    // Document 还要排除整页根节点（RootWebArea 永远有"焦点能力"，但那是页面本身）
                    if (e.Current.ControlType == ControlType.Document && e.Current.ClassName == "RootWebArea")
                    {
                        continue;
                    }

                    return IsWritable(e) || e.Current.ControlType == ControlType.Document;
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

    /// <summary>页面文档里持有键盘焦点的可编辑元素。</summary>
    private static AutomationElement? PageElementWithKeyboardFocus(AutomationElement root)
    {
        try
        {
            var scope = root;

            var candidates = scope.FindAll(TreeScope.Descendants, EditableCondition);

            for (var i = 0; i < candidates.Count; i++)
            {
                var e = candidates[i];

                try
                {
                    if (!e.Current.HasKeyboardFocus || !e.Current.IsKeyboardFocusable)
                    {
                        continue;
                    }

                    if (IsBrowserChrome(e) || !IsWritable(e))
                    {
                        continue;
                    }

                    return e;
                }
                catch
                {
                    // 元素失效，继续看下一个
                }
            }
        }
        catch
        {
            // UIA 不可用
        }

        return null;
    }

    private static List<AutomationElement> WritableInPage(AutomationElement root)
    {
        var result = new List<AutomationElement>();

        try
        {
            // ⚠️ 从**窗口根**找，不要限制在 Document 子树里：
            // Google 翻译的输入框（ComboBox er8xn）根本不在 Document 内部，
            // 限定范围会整块漏掉（2026-12-02 实测）。地址栏靠类名排除即可。
            var edits = root.FindAll(TreeScope.Descendants, EditableCondition);

            for (var i = 0; i < edits.Count; i++)
            {
                if (IsWritable(edits[i]) && !IsBrowserChrome(edits[i]))
                {
                    result.Add(edits[i]);
                }
            }
        }
        catch
        {
            // 忽略
        }

        return result;
    }

    /// <summary>该元素是否属于目标窗口（沿父链上溯比较，最多 30 层）。</summary>
    private static bool BelongsTo(AutomationElement element, AutomationElement root)
    {
        try
        {
            var rootHwnd = root.Current.NativeWindowHandle;
            var current = element;

            for (var depth = 0; depth < 30 && current is not null; depth++)
            {
                if (current.Current.NativeWindowHandle == rootHwnd)
                {
                    return true;
                }

                current = TreeWalker.ControlViewWalker.GetParent(current);
            }
        }
        catch
        {
            // 上溯失败就当它不属于
        }

        return false;
    }

    private static AutomationElement? LastWritable(AutomationElement scope)
    {
        var edits = scope.FindAll(TreeScope.Descendants, EditableCondition);

        AutomationElement? last = null;
        for (var i = 0; i < edits.Count; i++)
        {
            if (IsWritable(edits[i]))
            {
                last = edits[i];
            }
        }

        return last;
    }

    /// <summary>浏览器自带的 UI（地址栏等），绝不能往里写。</summary>
    private static bool IsBrowserChrome(AutomationElement element)
    {
        try
        {
            var cls = element.Current.ClassName ?? string.Empty;
            return cls.Contains("Omnibox", StringComparison.OrdinalIgnoreCase)
                   || cls.Contains("LocationBar", StringComparison.OrdinalIgnoreCase);
        }
        catch
        {
            return true;   // 拿不到类名就当它是危险控件，宁可不写
        }
    }

    private static AutomationElement? FirstWritable(AutomationElement scope, TreeScope tree)
    {
        var edits = scope.FindAll(tree, EditableCondition);

        for (var i = 0; i < edits.Count; i++)
        {
            if (IsWritable(edits[i]) && !IsBrowserChrome(edits[i]))
            {
                return edits[i];
            }
        }

        return null;
    }

    private static bool IsWritable(AutomationElement element)
    {
        try
        {
            if (!element.TryGetCurrentPattern(ValuePattern.Pattern, out var pattern))
            {
                return false;
            }

            return !((ValuePattern)pattern).Current.IsReadOnly;
        }
        catch
        {
            return false;
        }
    }

    private static string Describe(AutomationElement element)
    {
        try
        {
            return element.Current.ControlType.ProgrammaticName
                   + " / " + element.Current.ClassName
                   + " name=[" + Trim(element.Current.Name) + "]";
        }
        catch
        {
            return "(unknown)";
        }
    }

    private static string Trim(string value) =>
        value.Length <= 24 ? value : value[..24] + "…";
}