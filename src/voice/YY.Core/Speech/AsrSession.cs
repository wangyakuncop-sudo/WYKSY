using System.Diagnostics;

namespace YY.Core.Speech;

/// <summary>一次语音输入会话的状态。</summary>
public enum AsrState
{
    /// <summary>已开始录音，但云端连接还没就绪（音频进缓冲）。</summary>
    Buffering,

    /// <summary>连接就绪，音频在持续上送。</summary>
    Streaming,

    /// <summary>已停止录音，等最后一句的最终结果。</summary>
    Finishing,

    /// <summary>正常结束，有文本。</summary>
    Done,

    /// <summary>失败（没听清 / 网络不通 / 鉴权失败）。</summary>
    Failed,

    /// <summary>用户取消。</summary>
    Cancelled,
}

/// <summary>
/// 一次「按住说话」的完整会话：**采集与连接并行**，连接成功前的音频进环形缓冲，
/// 连上后补发；没连上也不丢开头；网络卡住时丢旧帧而不是无限堆积。
///
/// ── 为什么要有这一层（而不直接在采集回调里发 WS）──────
/// 三个问题必须在同一处解决，散开就必然出错：
/// 1. 时序：热键按下到 WS 握手成功之间有 150–800 ms，这段音频不能丢；
/// 2. 背压：网络差时发送会堆积，越堆越慢，最后「看起来卡死」；
/// 3. 归属：取消/重开后，服务端仍可能推来上一次的 FIN_TEXT。
///
/// ── 保留说明 ──
/// 账号未开通百度实时语音时服务端回 -3004，宿主暂未调用这条链路；按需求保留备用。
/// </summary>
public sealed class AsrSession : IDisposable
{
    /// <summary>连接就绪前最多缓存的音频时长。超过就丢最早的帧。</summary>
    private const int MaxBufferedMs = 3000;

    /// <summary>握手超时。超时不是失败——继续缓冲，等它连上或等到 <see cref="ConnectGiveUpMs"/>。</summary>
    private const int ConnectGiveUpMs = 6000;

    /// <summary>松开热键后等最后结果的时间。</summary>
    private const int FinishTimeoutMs = 2000;

    /// <summary>低于这个 RMS 视为静音（实测安静房间约 0.001–0.006，说话 0.02 以上）。</summary>
    private const double SilenceRms = 0.008;

    private readonly BaiduRealtimeAsr _asr;
    private readonly AsrTextComposer _composer = new();
    private readonly Queue<byte[]> _queue = new();
    private readonly SemaphoreSlim _signal = new(0);
    private readonly object _gate = new();
    private readonly CancellationTokenSource _cts = new();
    private readonly Stopwatch _clock = Stopwatch.StartNew();
    private readonly TaskCompletionSource<string> _completion =
        new(TaskCreationOptions.RunContinuationsAsynchronously);

    private int _bufferedBytes;
    private double _peakRms;
    private bool _finishing;
    private volatile bool _closed;
    private int _droppedFrames;
    private int _state = (int)AsrState.Buffering;

    private AsrSession(string apiKey, int sampleRate)
    {
        _asr = new BaiduRealtimeAsr(Guid.NewGuid().ToString("N"), sampleRate);

        _asr.Message += OnMessage;
        _asr.Closed += OnClosed;

        _ = Task.Run(() => RunAsync(apiKey));
    }

    /// <summary>草稿变化（定稿 + 当前句）。在接收线程上触发，UI 侧要自己合批。</summary>
    public event Action<string>? DraftChanged;

    /// <summary>失败原因（已经是可以直接给用户看的一句话）。</summary>
    public event Action<string>? Failed;

    public AsrState State => (AsrState)Volatile.Read(ref _state);

    /// <summary>当前草稿。</summary>
    public string Draft => _composer.Full;

    /// <summary>因为背压丢弃的帧数（排查用）。</summary>
    public int DroppedFrames => Volatile.Read(ref _droppedFrames);

    /// <summary>本次会话的峰值电平。</summary>
    public double PeakRms => _peakRms;

    /// <summary>开始一次会话。**立刻返回**：连接在后台进行，Push 可以马上调用。</summary>
    public static AsrSession Start(string apiKey, int sampleRate = AsrProtocol.DefaultSampleRate) =>
        new(apiKey, sampleRate);

    /// <summary>推一段 16 bit 单声道 PCM（采集线程调用，必须轻量）。</summary>
    public void Push(byte[] pcm16, double rms)
    {
        if (_finishing || _closed || pcm16.Length == 0)
        {
            return;
        }

        if (rms > _peakRms)
        {
            _peakRms = rms;
        }

        var maxBytes = AsrProtocol.DefaultSampleRate * 2 * MaxBufferedMs / 1000;

        lock (_gate)
        {
            _queue.Enqueue(pcm16);
            _bufferedBytes += pcm16.Length;

            // 背压：宁可丢最旧的帧，也不让队列无限长（否则延迟越滚越大）
            while (_bufferedBytes > maxBytes && _queue.Count > 1)
            {
                var dropped = _queue.Dequeue();
                _bufferedBytes -= dropped.Length;
                Interlocked.Increment(ref _droppedFrames);
            }
        }

        _signal.Release();
    }

    /// <summary>
    /// 停止录音并等最终结果。返回整段文本（可能为空）。
    /// **不会抛异常**：失败通过 <see cref="Failed"/> 与返回值体现。
    /// </summary>
    public async Task<string> FinishAsync()
    {
        lock (_gate)
        {
            _finishing = true;
        }

        _signal.Release();

        var finished = await Task.WhenAny(
            _completion.Task,
            Task.Delay(ConnectGiveUpMs + FinishTimeoutMs)).ConfigureAwait(false);

        return finished == _completion.Task ? await _completion.Task.ConfigureAwait(false) : _composer.Full;
    }

    /// <summary>取消（不等结果）。</summary>
    public void Cancel()
    {
        if (_closed)
        {
            return;
        }

        _closed = true;
        Volatile.Write(ref _state, (int)AsrState.Cancelled);

        lock (_gate)
        {
            _queue.Clear();
            _bufferedBytes = 0;
        }

        _cts.Cancel();

        try
        {
            _ = _asr.CancelAsync(CancellationToken.None);
        }
        catch (Exception)
        {
            // 连接已断时取消会抛，忽略
        }

        _completion.TrySetResult(string.Empty);
    }

    public void Dispose()
    {
        _cts.Cancel();
        _asr.Message -= OnMessage;
        _asr.Closed -= OnClosed;
        _ = _asr.DisposeAsync();
        _signal.Dispose();
        _cts.Dispose();
    }

    // ── 内部 ──

    private async Task RunAsync(string apiKey)
    {
        try
        {
            await _asr.ConnectAsync(apiKey, _cts.Token).ConfigureAwait(false);

            if (_closed)
            {
                return;
            }

            Volatile.Write(ref _state, (int)AsrState.Streaming);

            var receive = _asr.ReceiveLoopAsync(_cts.Token);

            await SendLoopAsync().ConfigureAwait(false);

            // 发完 FINISH 后最多再等 FinishTimeoutMs，让最后一句回来
            await Task.WhenAny(receive, Task.Delay(FinishTimeoutMs + 500)).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
            // 取消，正常路径
        }
        catch (Exception ex)
        {
            if (!_closed)
            {
                Fail(Describe(ex));
            }
        }
        finally
        {
            Complete();
        }
    }

    private async Task SendLoopAsync()
    {
        while (!_cts.IsCancellationRequested)
        {
            byte[]? chunk = null;

            lock (_gate)
            {
                if (_queue.Count > 0)
                {
                    chunk = _queue.Dequeue();
                    _bufferedBytes -= chunk.Length;
                }
            }

            if (chunk is null)
            {
                if (_finishing)
                {
                    break;
                }

                await _signal.WaitAsync(500, _cts.Token).ConfigureAwait(false);
                continue;
            }

            await _asr.SendPcmAsync(chunk, _cts.Token).ConfigureAwait(false);
        }

        if (!_closed)
        {
            Volatile.Write(ref _state, (int)AsrState.Finishing);
            await _asr.FinishAsync(_cts.Token).ConfigureAwait(false);
        }
    }

    private void OnMessage(AsrEvent e)
    {
        if (_closed)
        {
            return;
        }

        if (e.IsError && e.Kind == AsrEventKind.Final)
        {
            Fail(AsrProtocol.Describe(e.ErrorCode));
            return;
        }

        _composer.Apply(e);
        DraftChanged?.Invoke(_composer.Full);
    }

    private void OnClosed(AsrEvent _)
    {
        _closed = true;
        Complete();
    }

    private void Complete()
    {
        if (_completion.Task.IsCompleted)
        {
            return;
        }

        var text = _composer.Full;

        if (State != AsrState.Cancelled)
        {
            if (text.Length > 0)
            {
                Volatile.Write(ref _state, (int)AsrState.Done);
            }
            else if (_peakRms < SilenceRms)
            {
                Fail("没听清，请再说一次");
            }
            else
            {
                Fail("没有识别到内容");
            }
        }

        _completion.TrySetResult(text);
    }

    private void Fail(string reason)
    {
        if (State is AsrState.Failed or AsrState.Cancelled)
        {
            return;
        }

        Volatile.Write(ref _state, (int)AsrState.Failed);
        Failed?.Invoke(reason);
    }

    private static string Describe(Exception ex) => ex switch
    {
        System.Net.WebSockets.WebSocketException => "语音服务连接失败（网络或代理异常）",
        OperationCanceledException => "语音识别已取消",
        ArgumentException => ex.Message,
        _ => "语音识别失败：" + ex.Message,
    };
}
