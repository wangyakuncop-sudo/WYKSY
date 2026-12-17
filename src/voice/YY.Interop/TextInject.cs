using System.Runtime.InteropServices;
using YY.Core.Diagnostics;

namespace YY.Interop;

/// <summary>
/// TSF 写不进去时的两级降级。
///
/// ── 为什么需要（2026-12-02 实测）────────────────────
/// Chromium 系（Edge/Chrome）会接受我们加载 TIP、也能拿到焦点上下文（GetFocus/GetTop 都是 S_OK），
/// 但 <c>RequestEditSession</c> 直接回 **E_UNEXPECTED(0x8000FFFF)** —— 它不让我们这条编辑会话入场。
/// 记事本、WinForms 文本框都是成功的，所以这不是链路问题，而是 Chromium 的 TSF 立场。
/// 结论：必须有"不依赖 TSF"的兜底，否则 Edge 里永远说不出字。
///
/// 顺序：<c>EM_REPLACESEL</c>（原生 Edit/RichEdit，光标处插入且保留撤销）→
/// <c>SendInput</c> Unicode 打字（覆盖面最广，但只发前台窗口）。
/// </summary>
public static class TextInject
{
    private const int EM_REPLACESEL = 0x00C2;
    private const uint KEYEVENTF_UNICODE = 0x0004;
    private const uint KEYEVENTF_KEYUP = 0x0002;

    /// <summary>目标窗口里当前有焦点的子控件句柄（拿不到返回 0）。</summary>
    public static IntPtr FocusedControl(IntPtr foreground)
    {
        if (foreground == IntPtr.Zero)
        {
            return IntPtr.Zero;
        }

        var tid = GetWindowThreadProcessId(foreground, out _);
        if (tid == 0)
        {
            return IntPtr.Zero;
        }

        var info = new GUITHREADINFO { cbSize = (uint)Marshal.SizeOf<GUITHREADINFO>() };
        return GetGUIThreadInfo(tid, ref info) ? info.hwndFocus : IntPtr.Zero;
    }

    /// <summary>
    /// 退格 <paramref name="count"/> 次（用于把打进去的预览撤回）。
    /// 只对**前台**窗口发；每次退格是一对 down/up，与合成打字同一套标记。
    /// 返回实际发出的次数。
    /// </summary>
    public static int Backspace(IntPtr target, int count)
    {
        if (count <= 0 || target == IntPtr.Zero || GetForegroundWindow() != target)
        {
            return 0;
        }

        const uint KEYEVENTF_KEYUP = 0x0002;
        var extra = GetMessageExtraInfo();
        var sent = 0;

        for (var i = 0; i < count; i++)
        {
            var inputs = new INPUT[2];
            inputs[0].type = 1; inputs[0].ki.wVk = 0x08; inputs[0].ki.dwExtraInfo = extra;
            inputs[1].type = 1; inputs[1].ki.wVk = 0x08; inputs[1].ki.dwFlags = KEYEVENTF_KEYUP; inputs[1].ki.dwExtraInfo = extra;

            if (SendInput(2, inputs, (uint)Marshal.SizeOf<INPUT>()) != 2)
            {
                break;
            }

            sent++;
        }

        return sent;
    }

    /// <summary>
    /// 目标窗口当前焦点控件是否**原生 Edit / RichEdit** —— 只有这类控件才能安全地
    /// 「先写预览、定稿后撤回重写」（有 EM_SETSEL + EM_REPLACESEL，且撤销栈是线性的）。
    /// Chromium / Office / Electron 的内容控件不在此列，对它们只能看浮层。
    /// </summary>
    public static bool IsNativeEditor(IntPtr foreground)
    {
        var hwnd = FocusedControl(foreground);
        return hwnd != IntPtr.Zero && IsNativeEdit(ClassNameOf(hwnd));
    }

    /// <summary>
    /// 把焦点控件里**从末尾往前数 <paramref name="length"/> 个字符**选中并替换成 <paramref name="replacement"/>。
    /// 用于「预览先写进去，云端定稿后原地改正」。
    /// </summary>
    public static bool ReplaceTail(IntPtr foreground, int length, string replacement)
    {
        var hwnd = FocusedControl(foreground);

        if (hwnd == IntPtr.Zero || length < 0)
        {
            return false;
        }

        var cls = ClassNameOf(hwnd);

        if (!IsNativeEdit(cls))
        {
            return false;
        }

        // 取全文长度，从末尾往前 length 个字符设选区
        var total = (int)SendMessageW(hwnd, WM_GETTEXTLENGTH, IntPtr.Zero, IntPtr.Zero);
        var start = Math.Max(0, total - length);
        SendMessageW(hwnd, EM_SETSEL, (IntPtr)start, (IntPtr)total);
        SendMessageW(hwnd, EM_REPLACESEL, (IntPtr)1, replacement);
        return true;
    }

    private const int WM_GETTEXTLENGTH = 0x000E;
    private const int EM_SETSEL = 0x00B1;

    /// <summary>原生 Edit / RichEdit 直接插入（<c>EM_REPLACESEL</c>）。类别不在白名单里直接放弃。</summary>
    public static bool TryReplaceSelection(IntPtr foreground, string text)
    {
        var hwnd = FocusedControl(foreground);
        if (hwnd == IntPtr.Zero || text.Length == 0)
        {
            return false;
        }

        var cls = ClassNameOf(hwnd);
        if (!IsNativeEdit(cls))
        {
            Log.Debug("TextInject：焦点控件 " + cls + " 不是原生 Edit/RichEdit，跳过 EM_REPLACESEL");
            return false;
        }

        // wParam=TRUE 保留撤销；lParam 是宽字符指针
        SendMessageW(hwnd, EM_REPLACESEL, (IntPtr)1, text);
        return true;
    }

    /// <summary>
    /// 判断目标窗口当前是否处于"可以接收键入"的状态。
    ///
    /// ── 为什么这里**不再**调整焦点（2026-12-02 晚回滚）──────────
    /// 上一版用 <c>AttachThreadInput</c> + <c>SetFocus</c> 把焦点推给渲染子窗。
    /// 实测的副作用远大于收益：<c>AttachThreadInput</c> 把两个线程的输入队列接在一起，
    /// 一旦宿主进程（Chromium 渲染进程）状态异常，整个桌面的焦点/右键/全局热键都会变得时灵时不灵。
    /// 结论：**不碰线程输入队列**。焦点不对就不打字，改用 UIA 直接设值（见 YY.Interop/UiaInject.cs）。
    /// </summary>
    /// <summary>目标窗口当前焦点控件的类名（诊断用；空串 = 没有焦点）。</summary>
    public static string FocusedClassName(IntPtr target)
    {
        var focus = FocusedControl(target);
        return focus == IntPtr.Zero ? string.Empty : ClassNameOf(focus);
    }

    public static bool CanReceiveTyping(IntPtr target)
    {
        var focus = FocusedControl(target);
        if (focus == IntPtr.Zero)
        {
            return false;
        }

        var cls = ClassNameOf(focus);
        return !cls.Equals("Chrome_WidgetWin_1", StringComparison.OrdinalIgnoreCase)
               && !cls.Equals("Chrome_WidgetWin_0", StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>
    /// 合成 Unicode 打字。**只前台**：SendInput 永远发给当前前台窗口，
    /// 所以调用方必须保证目标仍是前台，否则文字会落到别人家里。
    /// </summary>
    public static bool TryType(IntPtr target, string text, int batchSize = 16, int batchDelayMs = 0)
    {
        if (text.Length == 0 || target == IntPtr.Zero)
        {
            return false;
        }

        if (GetForegroundWindow() != target)
        {
            Log.Debug("TextInject：目标已不是前台窗口，放弃打字（避免打到别的应用）");
            return false;
        }


        // 把焦点控件类名写进日志：Chromium 里若焦点停在顶层框架（Chrome_WidgetWin_1）
        // 而不是渲染子窗（Chrome_RenderWidgetHostHWND），说明页面根本没焦点，打字必然落空。
        var focusClass = ClassNameOf(FocusedControl(target));
        Log.Info("TextInject：打字准备，焦点控件=" + (focusClass.Length > 0 ? focusClass : "(none)"));

        // 对标 vocotype-cli（app/output.py）：逐字符发一对 keydown/keyup，
        // 并把 GetMessageExtraInfo() 塞进 dwExtraInfo —— 标记成"真实硬件消息"，
        // 某些应用（含 Chromium 的输入过滤）会因此少一层怀疑。
        var extra = GetMessageExtraInfo();
        var sent = 0;

        foreach (var ch in text)
        {
            var inputs = new INPUT[2];

            inputs[0].type = 1;
            inputs[0].ki.wVk = 0;
            inputs[0].ki.wScan = ch;
            inputs[0].ki.dwFlags = KEYEVENTF_UNICODE;
            inputs[0].ki.dwExtraInfo = extra;

            inputs[1].type = 1;
            inputs[1].ki.wVk = 0;
            inputs[1].ki.wScan = ch;
            inputs[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            inputs[1].ki.dwExtraInfo = extra;

            var n = SendInput(2, inputs, (uint)Marshal.SizeOf<INPUT>());
            if (n != 2)
            {
                Log.Warn("TextInject：SendInput 被拒（err=" + Marshal.GetLastWin32Error() + "，已发 " + sent + " 字）");
                return sent > 0;
            }

            sent++;

            if (batchDelayMs > 0)
            {
                Thread.Sleep(batchDelayMs);
            }
        }

        return sent > 0;
    }

    private static bool IsNativeEdit(string cls)
    {
        // WinForms 的类名是 WindowsForms10.EDIT.app.0.xxx —— 用包含判断，别只认 "Edit"。
        return cls.Contains("Edit", StringComparison.OrdinalIgnoreCase)
               || cls.Contains("RichEdit", StringComparison.OrdinalIgnoreCase);
    }

    private static string ClassNameOf(IntPtr hwnd)
    {
        var buffer = new char[256];
        var n = GetClassNameW(hwnd, buffer, buffer.Length);
        return n > 0 ? new string(buffer, 0, n) : string.Empty;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct RECT
    {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct GUITHREADINFO
    {
        public uint cbSize;
        public uint flags;
        public IntPtr hwndActive;
        public IntPtr hwndFocus;
        public IntPtr hwndCapture;
        public IntPtr hwndMenuOwner;
        public IntPtr hwndMoveSize;
        public IntPtr hwndCaret;
        public RECT rcCaret;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct KEYBDINPUT
    {
        public ushort wVk;
        public ushort wScan;
        public uint dwFlags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Explicit, Size = 40)]
    private struct INPUT
    {
        [FieldOffset(0)] public uint type;
        [FieldOffset(8)] public KEYBDINPUT ki;
    }

    [DllImport("user32.dll")]
    private static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);

    [DllImport("user32.dll")]
    private static extern bool GetGUIThreadInfo(uint tid, ref GUITHREADINFO info);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassNameW(IntPtr hwnd, char[] buffer, int size);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr SendMessageW(IntPtr hwnd, int msg, IntPtr wParam, string lParam);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr SendMessageW(IntPtr hwnd, int msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint SendInput(uint count, INPUT[] inputs, uint size);

    [DllImport("user32.dll")]
    private static extern IntPtr GetMessageExtraInfo();

}