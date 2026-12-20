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

    /// <summary>热词表路径（由宿主从 MoIME 个人词库生成；空 = 不启用热词）。</summary>
    private string? _hotwordsPath;

    /// <summary>载入 recognizer 时热词表的指纹（路径+时间+长度）；变了就重载。</summary>
    private string _loadedHotwordsKey = string.Empty;

    /// <summary>
    /// 可选热词表。热词需要 modified_beam_search；没有热词时保持 greedy_search
    /// （原来的低延迟路径不变）。
    /// </summary>
    public SherpaStreamingAsr(string? hotwordsPath = null)
    {
        _hotwordsPath = hotwordsPath;
    }

    /// <summary>更新热词表路径。真正重载在下一轮开始前由 <see cref="RefreshConfiguration"/> 触发。</summary>
    public void SetHotwords(string? hotwordsPath)
    {
        lock (_sync)
        {
            _hotwordsPath = hotwordsPath;
        }
    }

    private static string HotwordsKey(string? path)
    {
        if (string.IsNullOrWhiteSpace(path)) return string.Empty;
        try
        {
            var fi = new FileInfo(path);
            if (!fi.Exists) return string.Empty;
            return path + "|" + fi.LastWriteTimeUtc.Ticks + "|" + fi.Length;
        }
        catch
        {
            return string.Empty;
        }
    }

    /// <summary>
    /// 新一轮开始前检查热词表是否变化；变了就丢弃旧 recognizer（已停掉上一轮）
    /// 并在下一轮重新加载。只在两轮之间调用，不会碰正在解码的 stream。
    /// </summary>
    public void RefreshConfiguration()
    {
        string key;
        lock (_sync)
        {
            if (_disposed) return;
            key = HotwordsKey(_hotwordsPath);
            if (key == _loadedHotwordsKey) return;
        }

        StopRound(joinMs: 500);

        SherpaOnnx.OnlineRecognizer? old;
        lock (_sync)
        {
            if (_disposed) return;
            key = HotwordsKey(_hotwordsPath);
            if (key == _loadedHotwordsKey) return;
            old = _recognizer;
            _recognizer = null;
            _modelDir = null;
            _warmUp = null;
        }

        try
        {
            old?.Dispose();
        }
        catch
        {
        }
    }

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
    /// 模型已就绪且当前没有解码线程在跑。宿主在热词刷新后可以趁空闲
    /// 预先重建 recognizer，避免下一次说话时才在录音中重载。
    /// </summary>
    public bool IsReadyAndIdle
    {
        get
        {
            lock (_sync)
            {
                if (_disposed || _recognizer is null) return false;
                return _worker is null || !_worker.IsAlive;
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

            // 启动时同步工具可能刚好改了热词表：如果加载期间指纹变了，
            // 丢掉刚建好的 recognizer 用新文件再建一次，避免第一次说话
            // 还要在录音中重载模型（那会把首字拖到 2 秒级）。
            for (var attempt = 0; attempt < 2; attempt++)
            {
                string? hotwords;
                lock (_sync)
                {
                    hotwords = _hotwordsPath;
                }
                var hotwordsKey = HotwordsKey(hotwords);
                var useHotwords = !string.IsNullOrWhiteSpace(hotwords) && File.Exists(hotwords);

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
                    // 没有热词：保持原来的 greedy_search（最低延迟）。
                    // 有热词：sherpa 的热词只支持 modified_beam_search，且必须是
                    // transducer；本模型正是 streaming zipformer，tokens 是中文单字
                    // （cjkchar）。
                    DecodingMethod = useHotwords ? "modified_beam_search" : "greedy_search",
                    MaxActivePaths = 4,
                    EnableEndpoint = 1,
                    Rule1MinTrailingSilence = 2.4f,
                    Rule2MinTrailingSilence = 1.2f,
                    Rule3MinUtteranceLength = 20f,
                };
                if (useHotwords && hotwords is not null)
                {
                    config.HotwordsFile = hotwords;
                    config.HotwordsScore = 2.0f;
                    config.ModelConfig.ModelingUnit = "cjkchar";
                    config.ModelConfig.ModelType = "zipformer";
                }

                var recognizer = new SherpaOnnx.OnlineRecognizer(config);
                var stale = false;

                lock (_sync)
                {
                    if (_disposed)
                    {
                        // 加载期间已被 Dispose：别把 recognizer 挂上去（会变成没人管的泄漏）
                        recognizer.Dispose();
                        return false;
                    }

                    var currentKey = HotwordsKey(_hotwordsPath);
                    if (attempt == 0 && currentKey != hotwordsKey)
                    {
                        stale = true;   // 加载期间热词变了，重来一次
                    }
                    else
                    {
                        _recognizer = recognizer;
                        _modelDir = dir;
                        _loadedHotwordsKey = hotwordsKey;
                        return true;
                    }
                }

                if (stale)
                {
                    try { recognizer.Dispose(); } catch { }
                }
            }

            return false;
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
