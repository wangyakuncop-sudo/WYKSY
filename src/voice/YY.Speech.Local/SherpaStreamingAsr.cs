using System.Collections.Concurrent;
using System.IO;
using YY.Core.Speech;

namespace YY.Speech.Local;

/// <summary>
/// 基于 sherpa-onnx 的本地流式识别（streaming zipformer）。
///
/// ── 线程模型 ─────────────────────────────────────────
/// · <see cref="Push"/> 由**采集线程**调用：只做 byte[]→short[] 转换并入队，绝不解码；
/// · 解码跑在专属线程 <see cref="Pump"/>：取块 → AcceptWaveform → while(IsReady) Decode → GetResult；
/// · <see cref="Partial"/> 在解码线程上触发，订阅方自己切回 UI 线程。
///
/// ── 2026-12-06 事故与铁律（务必别改回去）──────────────
/// 原实现里 <see cref="Reset"/> / <see cref="Dispose"/> 会在**外面**直接 <c>_stream.Dispose()</c>，
/// 而解码线程可能正卡在 <c>stream.InputFinished()</c> 上 —— 对已释放的 native 句柄调用
/// 直接 **0xC0000005 访问违例**，整个进程被带走（Windows 事件日志：.NET Runtime 1026 +
/// Application Error 1000，栈顶 <c>SherpaOnnxOnlineStreamInputFinished</c>）。
/// 实测：每次说完话（哪怕 VAD 判定"无语音"）就崩一次，表现为"YY 莫名其妙消失"。
///
/// 铁律：**谁创建 stream 谁释放**。外面只能"取消 + 等它自己收尾"（有界 Join），
/// 绝不能碰解码线程手里的 stream。
/// </summary>
public sealed class SherpaStreamingAsr : IStreamingAsr
{
    private const int SampleRate = 16000;
    private const int PartialIntervalMs = 150;

    /// <summary>
    /// 待解码块数上限。按 100 ms 一块、最长 60 s 录音算，600 块能装下一整句话，
    /// 内存只有 600 × 3200 B ≈ 1.9 MB。超出才丢最旧。
    /// </summary>
    private const int MaxQueuedChunks = 600;

    private readonly object _sync = new();

    private SherpaOnnx.OnlineRecognizer? _recognizer;
    private Thread? _worker;
    private BlockingCollection<short[]>? _queue;
    private CancellationTokenSource? _cts;
    private TaskCompletionSource<bool>? _drained;

    private string? _modelDir;
    private Task<bool>? _warmUp;
    private bool _disposed;

    private long _lastPartialAt;
    private string _lastText = string.Empty;

    public event Action<string>? Partial;

    public bool IsAvailable
    {
        get
        {
            lock (_sync)
            {
                return _recognizer is not null;
            }
        }
    }

    public string? ModelDir
    {
        get
        {
            lock (_sync)
            {
                return _modelDir;
            }
        }
    }

    /// <summary>
    /// 后台加载模型（200–600 ms）。可重复调用，返回同一个进行中的任务。
    /// 模型缺失 / 加载异常 → 返回 false，之后 <see cref="IsAvailable"/> 保持 false。
    /// </summary>
    public Task<bool> WarmUpAsync(CancellationToken ct = default)
    {
        lock (_sync)
        {
            if (_disposed)
            {
                return Task.FromResult(false);
            }

            if (_recognizer is not null)
            {
                return Task.FromResult(true);
            }

            return _warmUp ??= Task.Run(() => Load(), CancellationToken.None);
        }
    }

    private bool Load()
    {
        try
        {
            var dir = ModelLocator.Find();

            if (dir is null)
            {
                return false;
            }

            var config = new SherpaOnnx.OnlineRecognizerConfig
            {
                FeatConfig = new SherpaOnnx.FeatureConfig { SampleRate = SampleRate, FeatureDim = 80 },
                ModelConfig = new SherpaOnnx.OnlineModelConfig
                {
                    Transducer = new SherpaOnnx.OnlineTransducerModelConfig
                    {
                        Encoder = Path.Combine(dir, ModelLocator.RequiredFiles[0]),
                        Decoder = Path.Combine(dir, ModelLocator.RequiredFiles[1]),
                        Joiner = Path.Combine(dir, ModelLocator.RequiredFiles[2]),
                    },
                    Tokens = Path.Combine(dir, ModelLocator.RequiredFiles[3]),
                    NumThreads = 1,
                    Provider = "cpu",
                    Debug = 0,
                },
                DecodingMethod = "greedy_search",
                MaxActivePaths = 4,
                EnableEndpoint = 1,
                Rule1MinTrailingSilence = 2.4f,
                Rule2MinTrailingSilence = 1.2f,
                Rule3MinUtteranceLength = 20f,
            };

            var recognizer = new SherpaOnnx.OnlineRecognizer(config);

            lock (_sync)
            {
                if (_disposed)
                {
                    // 加载期间已被 Dispose：别把 recognizer 挂上去（会变成没人管的泄漏）
                    recognizer.Dispose();
                    return false;
                }

                _recognizer = recognizer;
                _modelDir = dir;
            }

            return true;
        }
        catch (Exception)
        {
            return false;
        }
    }

    public void Push(ReadOnlySpan<byte> pcm16)
    {
        BlockingCollection<short[]>? queue;
        bool needRound;

        lock (_sync)
        {
            queue = _queue;

            // 时序兜底：Reset() 可能比模型加载更早被调用（那时 _recognizer 还是 null，什么都没起）。
            // 加载完成后第一个 Push 到来时在这里把这一轮补起来，否则整段音频都被静默丢弃。
            needRound = queue is null && _recognizer is not null && !_disposed;
        }

        if (needRound)
        {
            Reset();

            lock (_sync)
            {
                queue = _queue;
            }
        }

        if (queue is null)
        {
            return;
        }

        // 16 bit 小端 → short
        var samples = new short[pcm16.Length / 2];

        for (var i = 0; i < samples.Length; i++)
        {
            samples[i] = (short)(pcm16[i * 2] | (pcm16[i * 2 + 1] << 8));
        }

        // 有界：满了丢最旧。TryTake 失败（刚好被取走）就继续 TryAdd。
        while (queue.Count >= MaxQueuedChunks && queue.TryTake(out _))
        {
        }

        queue.TryAdd(samples);
    }

    /// <summary>
    /// 开始新一轮：停掉上一轮（等它自己收尾），再建新队列并起解码线程。
    /// 模型还没加载好时什么都不做 —— 加载完成后下一轮 <see cref="Reset"/> 会把线程拉起来；
    /// 这一轮的音频只会进云端，不会出错。
    /// </summary>
    public void Reset()
    {
        StopRound(joinMs: 500);

        lock (_sync)
        {
            _lastText = string.Empty;
            _lastPartialAt = 0;

            if (_recognizer is null || _disposed)
            {
                return;
            }

            _queue = new BlockingCollection<short[]>();
            _drained = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            _cts = new CancellationTokenSource();
            _worker = new Thread(Pump) { IsBackground = true, Name = "YY.LocalAsr" };
            _worker.Start((_queue, _drained, _cts.Token));
        }
    }

    /// <summary>
    /// 停掉当前这一轮：取消 + 让解码线程**自己**收尾并释放它的 stream（有界等待）。
    /// 绝不在这里碰 stream —— 见类注释的 2026-12-06 事故。
    /// </summary>
    private void StopRound(int joinMs)
    {
        Thread? worker;
        BlockingCollection<short[]>? queue;
        CancellationTokenSource? cts;

        lock (_sync)
        {
            worker = _worker;
            queue = _queue;
            cts = _cts;

            _worker = null;
            _queue = null;
            _cts = null;
            _drained = null;
        }

        if (worker is null && queue is null)
        {
            return;
        }

        try
        {
            cts?.Cancel();
        }
        catch
        {
        }

        try
        {
            queue?.CompleteAdding();
        }
        catch
        {
        }

        if (worker is not null && worker.IsAlive)
        {
            try
            {
                worker.Join(joinMs);
            }
            catch
            {
            }
        }

        try
        {
            cts?.Dispose();
        }
        catch
        {
        }

        try
        {
            queue?.Dispose();
        }
        catch
        {
        }
    }

    public async Task<string> FinishAsync(TimeSpan grace, CancellationToken ct = default)
    {
        BlockingCollection<short[]>? queue;
        TaskCompletionSource<bool>? drained;

        lock (_sync)
        {
            queue = _queue;
            drained = _drained;
        }

        if (queue is null || drained is null)
        {
            return string.Empty;
        }

        // 让解码线程把剩余块消化完，并**明确等到它收尾**。
        try
        {
            queue.CompleteAdding();
        }
        catch
        {
        }

        try
        {
            await Task.WhenAny(drained.Task, Task.Delay(grace, ct)).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
            // 调用方取消：返回当前已有的文本
        }

        lock (_sync)
        {
            return _lastText;
        }
    }

    private void Pump(object? state)
    {
        var (queue, drained, ct) =
            ((BlockingCollection<short[]>, TaskCompletionSource<bool>, CancellationToken))state!;

        SherpaOnnx.OnlineRecognizer? recognizer;

        lock (_sync)
        {
            recognizer = _recognizer;
        }

        if (recognizer is null)
        {
            drained.TrySetResult(false);
            return;
        }

        SherpaOnnx.OnlineStream? stream = null;

        try
        {
            // stream 归本线程所有：创建、用、释放都在这里（见类注释铁律）
            stream = recognizer.CreateStream();

            foreach (var chunk in queue.GetConsumingEnumerable(ct))
            {
                var samples = new float[chunk.Length];

                for (var i = 0; i < chunk.Length; i++)
                {
                    samples[i] = chunk[i] / 32768f;
                }

                stream.AcceptWaveform(SampleRate, samples);

                while (recognizer.IsReady(stream))
                {
                    recognizer.Decode(stream);
                }

                PublishIfChanged(recognizer, stream);
            }

            // 输入结束：把尾部状态解码完。
            // 被取消（新一轮 Reset / Dispose）时**不做**这一步：那时没人会在乎结果，
            // 而对正在释放的句柄调用 InputFinished 正是当初崩溃的原因。
            if (!ct.IsCancellationRequested)
            {
                stream.InputFinished();

                while (recognizer.IsReady(stream))
                {
                    recognizer.Decode(stream);
                }

                PublishIfChanged(recognizer, stream, force: true);
            }
        }
        catch (OperationCanceledException)
        {
            // 被取消：正常收尾
        }
        catch (Exception)
        {
            // 本地识别出错不该拖垮整个进程（云端 / SAPI 还能兜底）
        }
        finally
        {
            try
            {
                stream?.Dispose();
            }
            catch
            {
            }

            // 通知 FinishAsync：本轮真的收尾了（放在最后，保证 GetResult 之后才置位）
            drained.TrySetResult(true);
        }
    }

    public void Dispose()
    {
        SherpaOnnx.OnlineRecognizer? recognizer;

        lock (_sync)
        {
            if (_disposed)
            {
                return;
            }

            _disposed = true;
            recognizer = _recognizer;
            _recognizer = null;
        }

        // 先等解码线程退出（它会自己释放 stream），再释放 recognizer
        StopRound(joinMs: 1000);

        try
        {
            recognizer?.Dispose();
        }
        catch
        {
        }
    }

    private void PublishIfChanged(SherpaOnnx.OnlineRecognizer recognizer, SherpaOnnx.OnlineStream stream, bool force = false)
    {
        string text;

        try
        {
            text = recognizer.GetResult(stream).Text ?? string.Empty;
        }
        catch
        {
            return;
        }

        var now = Environment.TickCount64;
        var fire = false;

        lock (_sync)
        {
            if (text != _lastText)
            {
                _lastText = text;

                if (force || now - _lastPartialAt >= PartialIntervalMs)
                {
                    _lastPartialAt = now;
                    fire = true;
                }
            }
        }

        if (fire)
        {
            Partial?.Invoke(text);
        }
    }
}
