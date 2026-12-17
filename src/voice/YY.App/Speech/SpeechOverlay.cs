using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Threading;
using YY.Interop;

namespace YY.App.Speech;

/// <summary>
/// 语音输入的浮动提示：跟着鼠标走，显示「录音中 / 识别中 / 结果 / 失败」。
///
/// ── 为什么必须有个浮层（而不是只改悬浮球的颜色）────────
/// 球固定在屏幕右上角，用户在副屏、全屏应用里说话时根本看不见它，
/// 于是"没反应"的错觉全落在功能本身上。提示必须出现在**用户视线所在的位置**。
///
/// 窗口属性：不抢焦点（ShowActivated=false + WS_EX_NOACTIVATE），
/// 否则用户正在别的应用里打字会被打断。
/// </summary>
public sealed class SpeechOverlay : Window
{
    private readonly TextBlock _text = new();
    private readonly Border _levelFill = new();
    private readonly DispatcherTimer _fade = new() { Interval = TimeSpan.FromMilliseconds(1200) };

    public SpeechOverlay()
    {
        WindowStyle = WindowStyle.None;
        AllowsTransparency = true;
        Background = Brushes.Transparent;
        Topmost = true;
        ShowInTaskbar = false;
        ShowActivated = false;
        ResizeMode = ResizeMode.NoResize;
        SizeToContent = SizeToContent.WidthAndHeight;
        WindowStartupLocation = WindowStartupLocation.Manual;

        var levelTrack = new Border
        {
            Height = 4,
            CornerRadius = new CornerRadius(2),
            Background = new SolidColorBrush(Color.FromArgb(60, 255, 255, 255)),
            Margin = new Thickness(0, 8, 0, 0),
            Child = _levelFill,
        };

        _levelFill.HorizontalAlignment = HorizontalAlignment.Left;
        _levelFill.Width = 0;
        _levelFill.CornerRadius = new CornerRadius(2);
        _levelFill.Background = new SolidColorBrush(Color.FromRgb(0x6B, 0x9C, 0xFF));

        _text.Foreground = Brushes.White;
        _text.FontSize = 13;
        _text.MaxWidth = 520;
        _text.TextTrimming = TextTrimming.CharacterEllipsis;

        var panel = new StackPanel();
        panel.Children.Add(_text);
        panel.Children.Add(levelTrack);

        var shell = new Border
        {
            Background = new SolidColorBrush(Color.FromArgb(235, 27, 30, 37)),
            BorderBrush = new SolidColorBrush(Color.FromArgb(90, 0x6B, 0x9C, 0xFF)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(10),
            Padding = new Thickness(14, 10, 14, 10),
            Child = panel,
        };

        shell.IsHitTestVisible = false;
        Content = shell;

        _fade.Tick += (_, _) =>
        {
            _fade.Stop();
            Hide();
        };
    }

    /// <summary>
    /// 浮层必须**点击穿透**（WS_EX_TRANSPARENT）。
    ///
    /// ── 为什么（2026-12-02 实测事故）──────────────────
    /// 浮层现在贴在**插入点**旁边显示识别结果，而插入点正是用户双击选词、
    /// 右键弹菜单的位置。Topmost + WS_EX_NOACTIVATE 只阻止窗口被激活，
    /// **不阻止它收点击**：结果淡出前的那 1.2 秒里，这一片区域的点击全被浮层吃掉，
    /// 表现就是"双击失效、右键没反应"，很像卡顿。
    /// </summary>
    protected override void OnSourceInitialized(EventArgs e)
    {
        base.OnSourceInitialized(e);
        ApplyClickThrough();
    }

    /// <summary>
    /// 每次显示后再应用一次：WPF 在 Show() 时会重算窗口样式（AllowsTransparency 会设 WS_EX_LAYERED），
    /// 有可能把我们加的 WS_EX_TRANSPARENT 覆盖掉 —— 一旦丢掉，浮层就会开始吃鼠标点击，
    /// 表现是"双击/右键失灵"（2026-12-02 两次踩到）。
    /// </summary>
    private void ApplyClickThrough()
    {
        var hwnd = new WindowInteropHelper(this).Handle;
        if (hwnd == IntPtr.Zero)
        {
            return;
        }

        const int GWL_EXSTYLE = -20;
        const int WS_EX_TRANSPARENT = 0x00000020;

        var style = Native.GetWindowLongPtrW(hwnd, GWL_EXSTYLE).ToInt64();
        if ((style & WS_EX_TRANSPARENT) == 0)
        {
            Native.SetWindowLongPtrW(hwnd, GWL_EXSTYLE, (IntPtr)(style | WS_EX_TRANSPARENT));
        }
    }

    /// <summary>预览期间锁定位置：文字变长时不再重新定位，否则窗口会在光标两侧来回跳（闪烁）。</summary>
    private bool _placeLocked;

    /// <summary>定位到鼠标右下方，并夹在工作区内（多显示器按光标所在屏算）。</summary>
    public void PlaceNearCursor(double extraHeight = 0)
    {
        if (_placeLocked && IsVisible)
        {
            return;
        }

        Native.GetCursorPos(out var point);

        var (mx, my, mw, mh) = MonitorWorkArea.At(point.X, point.Y);

        UpdateLayout();

        var dpi = DpiContext.SystemDpi();
        var width = (int)(ActualWidth * dpi);
        var height = (int)(ActualHeight * dpi);

        var x = point.X + 18;
        var y = point.Y + 18;

        if (x + width > mx + mw)
        {
            x = point.X - width - 18;
        }

        if (y + height > my + mh)
        {
            y = point.Y - height - 18;
        }

        Left = x / dpi;
        Top = y / dpi;
    }

    /// <summary>
    /// 本地流式识别的**预览**：灰蓝色 + 「预览：」前缀，明确告诉用户"这还不是最终结果"。
    /// 只在浮层显示，绝不写进用户窗口。
    /// </summary>
    /// <summary>是否正在显示预览（录音电平刷新不得覆盖它）。</summary>
    public bool IsShowingPreview { get; private set; }

    /// <summary>
    /// 本地流式识别的**预览**：灰蓝色 + 「预览：」前缀，明确告诉用户"这还不是最终结果"。
    /// 只在浮层显示，绝不写进用户窗口。
    ///
    /// ── 闪烁的两个来源（2026-12-04 用户反馈）──────────────
    /// ① 每 100 ms 的录音电平刷新会把它覆盖回「正在听……」→ 两个文本交替；
    /// ② 文字变长时宽度变化，每次重定位会让窗口在光标两侧跳。
    /// 修：预览期间电平刷新只更新进度条不动文字；位置在预览开始时锁定一次。
    /// </summary>
    public void ShowPreview(string text)
    {
        _fade.Stop();
        _text.Text = "预览：" + text;
        _text.Foreground = new SolidColorBrush(Color.FromArgb(230, 176, 190, 214));
        IsShowingPreview = true;

        if (!IsVisible)
        {
            _placeLocked = false;
            Show();
        }

        ApplyClickThrough();
        PlaceNearCursor();
        _placeLocked = true;
    }

    public void ShowRecording(double level)
    {
        _fade.Stop();

        if (!IsShowingPreview)
        {
            _text.Foreground = Brushes.White;
            _text.Text = "正在听……松开结束";
        }

        SetLevel(level);

        if (!IsVisible)
        {
            _placeLocked = false;
            Show();
        }

        ApplyClickThrough();
        PlaceNearCursor();
    }

    public void ShowBusy(string message)
    {
        IsShowingPreview = false;
        _placeLocked = false;
        _text.Foreground = Brushes.White;
        _fade.Stop();
        _text.Text = message;
        SetLevel(0);

        if (!IsVisible)
        {
            Show();
        }

        ApplyClickThrough();
    }

    /// <summary>按屏幕物理坐标（插入点）显示结果 —— TIP 回执里的 caret 矩形就是它。</summary>
    public void ShowResultAt(int screenX, int screenY, string message, bool isError)
    {
        IsShowingPreview = false;
        _placeLocked = false;
        _text.Text = message;
        _text.Foreground = isError
            ? new SolidColorBrush(Color.FromRgb(0xF7, 0x73, 0x70))
            : Brushes.White;

        SetLevel(0);

        if (!IsVisible)
        {
            Show();
        }

        ApplyClickThrough();
        UpdateLayout();

        var dpi = DpiContext.SystemDpi();
        Left = screenX / dpi;
        Top = (screenY + 8) / dpi;

        _fade.Stop();
        _fade.Start();
    }

    /// <summary>
    /// 一轮识别收尾：无论走哪条注入路径都必须调它，否则「识别中……」或预览文字会留在屏幕上
    /// （2026-12-04 用户截图：浮层停在"识别中……"且底下还有一层预览残影）。
    /// </summary>
    public void Finish(string message, bool isError)
    {
        IsShowingPreview = false;
        _placeLocked = false;
        _text.Text = message;
        _text.Foreground = isError
            ? new SolidColorBrush(Color.FromRgb(0xF7, 0x73, 0x70))
            : Brushes.White;
        SetLevel(0);

        if (!IsVisible)
        {
            return;   // 本来就没显示：不要为了显示一条结果再把窗口拉出来
        }

        ApplyClickThrough();
        PlaceNearCursor();
        _fade.Stop();
        _fade.Start();
    }

    public void ShowResult(string message, bool isError)
    {
        IsShowingPreview = false;
        _placeLocked = false;
        _text.Text = message;
        _text.Foreground = isError
            ? new SolidColorBrush(Color.FromRgb(0xF7, 0x73, 0x70))
            : Brushes.White;

        SetLevel(0);

        if (!IsVisible)
        {
            Show();
        }

        ApplyClickThrough();
        PlaceNearCursor();

        _fade.Stop();
        _fade.Start();
    }

    private void SetLevel(double level)
    {
        var max = Math.Max(1, ((Border)_levelFill.Parent).ActualWidth);
        _levelFill.Width = Math.Clamp(level * 6, 0, 1) * max;
    }
}
