using System.Windows.Threading;
using YY.Core.Speech;
using YY.Interop;

namespace YY.App.Speech;

/// <summary>
/// 极简形态的 UI 实现：没有浮层，但把**错误结果**用托盘气泡弹出来。
///
/// 为什么需要它：YY 默认不显示浮层，而"注入失败"时文本绝不能落地到别的窗口 ——
/// 这时如果什么都不显示，用户就白说了一遍。气泡是**瞬时**的：不写日志、不进剪贴板，
/// 比把口述内容写进日志文件干净得多。
///
/// 成功注入时不弹气泡（字已经写进目标窗口了，再弹一次只是噪音）。
/// </summary>
public sealed class TraySpeechUi : ISpeechUi
{
    private readonly TrayIcon? _tray;
    private readonly Dispatcher _dispatcher;

    public TraySpeechUi(TrayIcon? tray, Dispatcher dispatcher)
    {
        _tray = tray;
        _dispatcher = dispatcher;
    }

    public bool IsShowingPreview => false;

    public void Invoke(Action action) => _dispatcher.Invoke(action);

    public void BeginInvoke(Action action) => _dispatcher.BeginInvoke(action);

    public void PlaceNearCursor(double extraHeight = 0)
    {
    }

    /// <summary>预览不弹气泡：说话过程中会刷屏。</summary>
    public void ShowPreview(string text)
    {
    }

    public void ShowRecording(double level)
    {
    }

    public void ShowBusy(string message)
    {
    }

    public void ShowResultAt(int screenX, int screenY, string message, bool isError) =>
        ShowResult(message, isError);

    public void Finish(string message, bool isError) => ShowResult(message, isError);

    public void ShowResult(string message, bool isError)
    {
        if (!isError || _tray is null || string.IsNullOrWhiteSpace(message))
        {
            return;
        }

        try
        {
            _tray.ShowBalloon("YY · 未能写入", message, warning: true);
        }
        catch
        {
            // 气泡失败不影响主流程
        }
    }
}
