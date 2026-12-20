namespace YY.Core.Speech;

/// <summary>
/// 本地流式识别器（说话中出字 + 云端失败时兜底）。
///
/// ── 为什么放在 Core 却是个纯接口 ───────────────────────
/// 本地模型要引入 sherpa-onnx / onnxruntime 两个原生依赖，
/// 而 Core 的不变量是「零 NuGet、零 Win32、纯 BCL」。
/// 所以 Core 只定义契约，实现由上层 <c>src/YY.Speech.Local</c> 提供，宿主注入。
///
/// 没有实现时用 <see cref="NullStreamingAsr"/>，行为与"没有本地识别"逐字一致。
/// </summary>
public interface IStreamingAsr : IDisposable
{
    /// <summary>模型是否可用。缺失/加载失败时为 false，调用方应完全退回"只有云端"。</summary>
    bool IsAvailable { get; }

    /// <summary>
    /// 喂一块 16 kHz / 16 bit 小端 / 单声道 PCM。
    /// <b>实现必须非阻塞</b>（只入队）：这个方法是从采集线程调用的，任何解码都不能跑在上面。
    /// </summary>
    void Push(ReadOnlySpan<byte> pcm16);

    /// <summary>
    /// 当前累计文本（会被反复覆盖）。
    /// 回调在后台线程上，订阅方负责切回 UI 线程，并且**只用于预览**：
    /// 预览文字绝不能写进用户的窗口（它会变）。
    /// </summary>
    event Action<string>? Partial;

    /// <summary>松手：解码剩余音频并给出本地定稿。没识别出内容返回空串（调用方不得注入空串）。</summary>
    Task<string> FinishAsync(TimeSpan grace, CancellationToken ct = default);

    /// <summary>开始新一轮前清空内部状态（队列、解码上下文、累计文本）。</summary>
    void Reset();

    /// <summary>
    /// 新一轮开始前调用：让实现有机会按最新配置（例如个人词库生成的热词表）
    /// 重载模型。默认空操作；实现必须保证不会影响正在进行的上一轮（先收尾再换）。
    /// </summary>
    void RefreshConfiguration()
    {
    }

    /// <summary>后台预热（加载模型）。返回是否可用；不等待也能继续 Push。</summary>
    Task<bool> WarmUpAsync(CancellationToken ct = default);
}

/// <summary>没有本地实现时的占位：<c>IsAvailable=false</c>，所有调用都是空操作。</summary>
public sealed class NullStreamingAsr : IStreamingAsr
{
    /// <summary>全局唯一实例（无状态）。</summary>
    public static readonly NullStreamingAsr Instance = new();

    private NullStreamingAsr()
    {
    }

    public bool IsAvailable => false;

    public event Action<string>? Partial
    {
        add { }
        remove { }
    }

    public void Push(ReadOnlySpan<byte> pcm16)
    {
    }

    public Task<string> FinishAsync(TimeSpan grace, CancellationToken ct = default) =>
        Task.FromResult(string.Empty);

    public void Reset()
    {
    }

    public Task<bool> WarmUpAsync(CancellationToken ct = default) => Task.FromResult(false);

    public void Dispose()
    {
    }
}
