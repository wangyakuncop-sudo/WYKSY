using System.Windows.Threading;
using YY.Core.Speech;

namespace YY.App.Speech;

/// <summary>
/// 用 WPF 浮层（<see cref="SpeechOverlay"/>）实现 <see cref="ISpeechUi"/>。
///
/// 语音总管只认接口，浮层实例归宿主所有（YY 默认根本不创建它：
/// <c>settings.json</c> 里 <c>SpeechOverlay=true</c> 才开）。
///
/// 所有方法都转发给浮层；调用方不在 UI 线程时用 Dispatcher 投递 ——
/// 浮层是 WPF 窗口，跨线程调用会直接抛 <see cref="InvalidOperationException"/>。
/// </summary>
public sealed class OverlaySpeechUi : ISpeechUi
{
    private readonly SpeechOverlay _overlay;
    private readonly Dispatcher _dispatcher;

    public OverlaySpeechUi(SpeechOverlay overlay, Dispatcher dispatcher)
    {
        _overlay = overlay;
        _dispatcher = dispatcher;
    }

    public void Invoke(Action action)
    {
        if (_dispatcher.CheckAccess())
        {
            action();
        }
        else
        {
            _dispatcher.Invoke(action);
        }
    }

    public void BeginInvoke(Action action) => _dispatcher.BeginInvoke(action);

    /// <summary>读一个普通 bool 属性，不碰 WPF 对象图，跨线程读是安全的。</summary>
    public bool IsShowingPreview => _overlay.IsShowingPreview;

    public void PlaceNearCursor(double extraHeight = 0) => OnUi(() => _overlay.PlaceNearCursor(extraHeight));

    public void ShowPreview(string text) => OnUi(() => _overlay.ShowPreview(text));

    public void ShowRecording(double level) => OnUi(() => _overlay.ShowRecording(level));

    public void ShowBusy(string message) => OnUi(() => _overlay.ShowBusy(message));

    public void ShowResultAt(int screenX, int screenY, string message, bool isError) =>
        OnUi(() => _overlay.ShowResultAt(screenX, screenY, message, isError));

    public void Finish(string message, bool isError) => OnUi(() => _overlay.Finish(message, isError));

    public void ShowResult(string message, bool isError) => OnUi(() => _overlay.ShowResult(message, isError));

    /// <summary>
    /// 已在 UI 线程就同步执行（与原来"直接调浮层"的时序一致），否则异步投递。
    /// 用异步而不是 Invoke：语音总管的调用方可能是采集线程，同步等待会把它卡住。
    /// </summary>
    private void OnUi(Action action)
    {
        if (_dispatcher.CheckAccess())
        {
            action();
        }
        else
        {
            _dispatcher.BeginInvoke(action);
        }
    }
}
