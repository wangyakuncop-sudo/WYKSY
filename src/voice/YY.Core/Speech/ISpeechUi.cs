namespace YY.Core.Speech;

/// <summary>
/// 语音模块对 UI 的全部要求：UI 线程调度 + 结果/预览显示。
///
/// 抽出接口是为了让语音总管（<c>SpeechInput</c>）不依赖具体的 WPF 浮层：
/// · YY 默认极简形态用 <see cref="NullSpeechUi"/>（什么都不显示，方法直接同步执行）；
/// · 想要浮层时，宿主包一层 WPF 浮层实现同一个接口即可。
/// </summary>
public interface ISpeechUi
{
    /// <summary>在 UI 线程上同步执行。</summary>
    void Invoke(Action action);

    /// <summary>在 UI 线程上异步执行（不阻塞调用方）。</summary>
    void BeginInvoke(Action action);

    /// <summary>当前是否正在显示预览。</summary>
    bool IsShowingPreview { get; }

    /// <summary>把浮层挪到光标旁。</summary>
    void PlaceNearCursor(double extraHeight = 0);

    /// <summary>显示流式预览。</summary>
    void ShowPreview(string text);

    /// <summary>显示录音中（电平 0~1）。</summary>
    void ShowRecording(double level);

    /// <summary>显示忙碌提示（如"识别中……"）。</summary>
    void ShowBusy(string message);

    /// <summary>在指定屏幕坐标显示结果。</summary>
    void ShowResultAt(int screenX, int screenY, string message, bool isError);

    /// <summary>收尾：显示最终信息并淡出。</summary>
    void Finish(string message, bool isError);

    /// <summary>显示结果（不指定坐标）。</summary>
    void ShowResult(string message, bool isError);
}

/// <summary>
/// 什么都不显示的实现：极简形态（只有热键 + 托盘）用它。
/// 调度方法**直接同步执行**（宿主保证调用方已在合适的线程上）。
/// </summary>
public sealed class NullSpeechUi : ISpeechUi
{
    public static readonly NullSpeechUi Instance = new();

    public bool IsShowingPreview => false;

    public void Invoke(Action action) => action();

    public void BeginInvoke(Action action) => action();

    public void PlaceNearCursor(double extraHeight = 0)
    {
    }

    public void ShowPreview(string text)
    {
    }

    public void ShowRecording(double level)
    {
    }

    public void ShowBusy(string message)
    {
    }

    public void ShowResultAt(int screenX, int screenY, string message, bool isError)
    {
    }

    public void Finish(string message, bool isError)
    {
    }

    public void ShowResult(string message, bool isError)
    {
    }
}
