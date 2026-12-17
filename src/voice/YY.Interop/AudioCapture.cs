using System.Runtime.InteropServices;

namespace YY.Interop;

/// <summary>一段已归一化的音频（16 bit 单声道，采样率见 <see cref="AudioCapture.SampleRate"/>）。</summary>
public sealed class AudioChunk
{
    public AudioChunk(byte[] pcm16, double rms)
    {
        Pcm16 = pcm16;
        Rms = rms;
    }

    /// <summary>16 bit 单声道小端 PCM。</summary>
    public byte[] Pcm16 { get; }

    /// <summary>均方根电平，0..1。用于「有没有说话」的静音判定与录音指示。</summary>
    public double Rms { get; }
}

/// <summary>
/// 麦克风采集（WASAPI 共享模式），输出固定 **16 kHz / 16 bit / 单声道** PCM。
///
/// ── 为什么自己写而不是引 NAudio ──────────────────
/// Interop 层刻意保持零第三方依赖（唯一例外是 Render 层的 SkiaSharp）。
/// WASAPI 采集核心就是「枚举设备 → 初始化 → 事件驱动循环 → 取包」四步，
/// 引一个库换来的是多一层排查面，而这里恰恰是最需要看清每一行的地方。
///
/// ── 两个必须处理的现实 ────────────────────────
/// ① **采样率不匹配**：蓝牙耳麦常见 8 k / 48 k，USB 麦常见 44.1 k。
///    首选 <c>AUTOCONVERTPCM</c> 让系统替我们转；驱动不支持时回落到
///    「按设备混音格式采集 + 自己线性重采样」，否则就是一整个「没声音」。
/// ② **线程优先级**：采集线程不注册 MMCSS（Pro Audio），系统一忙就会丢包，
///    表现是「偶发吞字」——只在真机上才看得到，代码里看不出来。
/// </summary>
public sealed class AudioCapture : IDisposable
{
    /// <summary>下游（云端 ASR / 本地模型）统一要求的采样率。</summary>
    public const int SampleRate = 16000;

    private const int BytesPerSample = 2;

    /// <summary>每次交给下游的音频时长（毫秒）。100 ms 在「延迟」与「请求数」之间比较平衡。</summary>
    public const int ChunkMs = 100;

    private readonly object _gate = new();
    private Thread? _thread;
    private AutoResetEvent? _signal;

    private volatile bool _stop;
    private bool _disposed;

    /// <summary>采集到音频（在采集线程上触发，回调里不要做重活）。</summary>
    public event Action<AudioChunk>? Data;

    /// <summary>采集失败（设备被占用 / 拔掉 / 初始化失败）。传的是给用户看的短句。</summary>
    public event Action<string>? Failed;

    public bool IsRunning => _thread is { IsAlive: true };

    /// <summary>当前默认麦克风的名字（用于设置页显示）。没有设备时返回空串。</summary>
    public static string DefaultDeviceName()
    {
        try
        {
            var enumerator = CreateEnumerator();
            enumerator.GetDefaultAudioEndpoint(AudioNative.EDataFlow.Capture, AudioNative.ERole.Console, out var device);
            return GetFriendlyName(device);
        }
        catch (Exception)
        {
            return string.Empty;
        }
    }

    public void Start()
    {
        lock (_gate)
        {
            if (_disposed || IsRunning)
            {
                return;
            }

            _stop = false;
            _signal = new AutoResetEvent(false);
            _thread = new Thread(Run) { IsBackground = true, Name = "YY.AudioCapture" };
            _thread.Start();
        }
    }

    public void Stop()
    {
        lock (_gate)
        {
            _stop = true;

            // 先停线程再释放信号量：线程可能正卡在 WaitOne 上
            var thread = _thread;
            _thread = null;

            if (thread is null)
            {
                return;
            }

            _signal?.Set();

            if (!thread.Join(1500))
            {
                YY.Core.Diagnostics.Log.Warn("音频采集线程未在 1.5s 内退出（设备可能挂起）");
            }
        }
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        Stop();
        _disposed = true;
        _signal?.Dispose();
    }

    // ── 采集线程 ──

    private void Run()
    {
        var comReady = false;

        try
        {
            var hr = AudioNative.CoInitializeEx(IntPtr.Zero, AudioNative.COINIT_MULTITHREADED);
            comReady = hr >= 0;

            var taskIndex = AudioNative.AvSetMmThreadCharacteristicsW("Pro Audio", out _);

            try
            {
                CaptureLoop();
            }
            finally
            {
                if (taskIndex != IntPtr.Zero)
                {
                    AudioNative.AvRevertMmThreadCharacteristics(taskIndex);
                }
            }
        }
        catch (Exception ex)
        {
            YY.Core.Diagnostics.Log.Warn("音频采集失败：" + ex);
            Failed?.Invoke(DescribeFailure(ex));
        }
        finally
        {
            if (comReady)
            {
                AudioNative.CoUninitialize();
            }
        }
    }

    /// <summary>
    /// 是否让 Windows 音频引擎对采集做**语音处理**（回声消除 + 噪声抑制）。
    ///
    /// ── 为什么（2026-12-04 用户反馈：背景视频声会被识别进去）────────
    /// 扬声器放的声音会被麦克风录进来，和用户的话混在一起送云端，模型分不清谁是谁。
    /// Windows 自带的 AEC 正是干这个的（Teams/微信语音都用它），不用引入任何模型。
    /// 代价：多 ~10 ms 延迟；个别驱动不支持 → 自动回退到普通采集。
    /// </summary>
    public bool EnableEchoCancellation { get; set; }

    /// <summary>AEC 是否真的生效了（驱动不支持时为 false，日志会说明）。</summary>
    public bool EchoCancellationActive { get; private set; }

    private void CaptureLoop()
    {
        var enumerator = CreateEnumerator();
        enumerator.GetDefaultAudioEndpoint(AudioNative.EDataFlow.Capture, AudioNative.ERole.Console, out var device);

        // 按 IAudioClient2 激活：它的 vtable 前 12 项与 IAudioClient 完全一致，
        // 所以后面的 Initialize/Start/GetService 全部在它上面调即可（COM 接口不能隐式互转）。
        var iidClient2 = typeof(IAudioClient2).GUID;
        device.Activate(ref iidClient2, AudioNative.CLSCTX_ALL, IntPtr.Zero, out var client2Object);

        var client2 = client2Object as IAudioClient2
                      ?? throw new InvalidOperationException("无法激活 IAudioClient2（音频驱动过旧）");

        // 明确要"处理过"的流（不设 RAW），让音频引擎保留 AEC/NS 的能力
        if (EnableEchoCancellation && client2 is not null)
        {
            try
            {
                var props = new AudioClientOptions
                {
                    cbSize = (uint)Marshal.SizeOf<AudioClientOptions>(),
                    bIsOffload = 0,
                    bIsRaw = 0,
                    Options = 0,
                };
                client2.SetClientProperties(ref props);
            }
            catch
            {
                // 驱动太老没有 IAudioClient2：下面就当普通流用
            }
        }

        var formatPtr = Marshal.AllocHGlobal(Marshal.SizeOf<AudioNative.WAVEFORMATEX>());

        try
        {
            // 首选：直接要 16k/16bit/mono，让音频引擎替我们重采样
            var wfx = new AudioNative.WAVEFORMATEX
            {
                wFormatTag = 1,
                nChannels = 1,
                nSamplesPerSec = SampleRate,
                wBitsPerSample = 16,
                nBlockAlign = 2,
                nAvgBytesPerSec = SampleRate * 2,
                cbSize = 0,
            };

            Marshal.StructureToPtr(wfx, formatPtr, false);

            var flags = AudioNative.AUDCLNT_STREAMFLAGS_EVENTCALLBACK
                        | AudioNative.AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                        | AudioNative.AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

            var hr = client2!.Initialize(AudioNative.AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, formatPtr, IntPtr.Zero);

            if (hr < 0)
            {
                // 回落：按设备混音格式采集，自己转换（蓝牙 / 部分 USB 麦会走到这里）
                client2.GetMixFormat(out var mixPtr);

                try
                {
                    hr = client2.Initialize(
                        AudioNative.AUDCLNT_SHAREMODE_SHARED,
                        AudioNative.AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                        0, 0, mixPtr, IntPtr.Zero);

                    Marshal.ThrowExceptionForHR(hr);
                    _deviceFormat = Marshal.PtrToStructure<AudioNative.WAVEFORMATEX>(mixPtr);
                    _pending = new List<byte>(64 * 1024);   // 非 null → 走转换路径
                }
                finally
                {
                    Marshal.FreeCoTaskMem(mixPtr);
                }
            }
            else
            {
                _deviceFormat = wfx;
                _pending = new List<byte>(64 * 1024);       // 同样累积成 100 ms 块
            }

            // ── 开系统回声消除 + 噪声抑制（必须在 Initialize 之后、Start 之前）────
            if (EnableEchoCancellation)
            {
                try
                {
                    var iidEffects = typeof(IAudioEffectsManager).GUID;
                    var hrMgr = client2.GetService(iidEffects, out var mgrObj);

                    if (hrMgr >= 0 && mgrObj is IAudioEffectsManager mgr)
                    {
                        var aecId = AudioEffectTypes.AcousticEchoCancellation;
                        var hrAec = mgr.SetAudioEffectState(ref aecId, AudioEffectState.On);

                        if (hrAec >= 0)
                        {
                            EchoCancellationActive = true;
                        }

                        var nsId = AudioEffectTypes.NoiseSuppression;
                        mgr.SetAudioEffectState(ref nsId, AudioEffectState.On);
                    }
                }
                catch
                {
                    EchoCancellationActive = false;
                }
            }

            client2.SetEventHandle(_signal!.SafeWaitHandle.DangerousGetHandle());

            var iidCapture = typeof(IAudioCaptureClient).GUID;
            client2.GetService(ref iidCapture, out var captureObject);
            var capture = (IAudioCaptureClient)captureObject;

            client2.Start();

            try
            {
                PumpCapture(capture);
            }
            finally
            {
                client2.Stop();
            }
        }
        finally
        {
            Marshal.FreeHGlobal(formatPtr);
            Marshal.ReleaseComObject(client2!);
            Marshal.ReleaseComObject(device);
            Marshal.ReleaseComObject(enumerator);
        }
    }

    private AudioNative.WAVEFORMATEX _deviceFormat;
    private List<byte>? _pending;

    private void PumpCapture(IAudioCaptureClient capture)
    {
        while (!_stop)
        {
            _signal!.WaitOne(500);

            while (!_stop)
            {
                capture.GetNextPacketSize(out var packetFrames);

                if (packetFrames == 0)
                {
                    break;
                }

                capture.GetBuffer(out var data, out var frames, out var flags, out _, out _);

                try
                {
                    Emit(data, (int)frames, flags);
                }
                finally
                {
                    capture.ReleaseBuffer(frames);
                }
            }
        }
    }

    /// <summary>
    /// 把一包设备数据累积成固定 100 ms 的块再交给下游。
    ///
    /// **必须累积**：共享模式的事件周期通常只有 10 ms（实测 Realtek 麦克风就是 10 ms/包），
    /// 直接往上抛的话，云端帧长要求是 20–200 ms，10 ms 的帧会被服务端按它的节奏切，
    /// 延迟和准确率都吃亏。
    /// </summary>
    private void Emit(IntPtr data, int frames, uint flags)
    {
        byte[] piece;

        if (_deviceFormat.wBitsPerSample == 16 && _deviceFormat.nChannels == 1 && _deviceFormat.nSamplesPerSec == SampleRate)
        {
            // 设备已按 16k/16bit/mono 输出（AUTOCONVERT 成功），直接拷
            piece = new byte[frames * BytesPerSample];

            if ((flags & AudioNative.AUDCLNT_BUFFERFLAGS_SILENT) == 0 && data != IntPtr.Zero)
            {
                Marshal.Copy(data, piece, 0, piece.Length);
            }
        }
        else
        {
            // 回落路径：先转成 16k/16bit/mono
            piece = ConvertFrames(data, frames, flags);
        }

        if (piece.Length == 0)
        {
            return;
        }

        var pending = _pending ??= new List<byte>(64 * 1024);

        pending.AddRange(piece);

        var want = SampleRate * BytesPerSample * ChunkMs / 1000;

        while (pending.Count >= want)
        {
            var chunk = pending.GetRange(0, want).ToArray();
            pending.RemoveRange(0, want);

            Data?.Invoke(new AudioChunk(chunk, Rms(chunk)));
        }
    }

    /// <summary>把设备格式的一包数据转成 16 bit 单声道 16 kHz。</summary>
    private byte[] ConvertFrames(IntPtr data, int frames, uint flags)
    {
        var channels = Math.Max(1, (int)_deviceFormat.nChannels);
        var bits = (int)_deviceFormat.wBitsPerSample;
        var rate = (int)_deviceFormat.nSamplesPerSec;

        // 32 bit + tag=3（float）或 extensible：按 float 读
        var isFloat = _deviceFormat.wFormatTag == 3;

        var mono = new float[frames];
        var bytesPerSample = bits / 8;

        if ((flags & AudioNative.AUDCLNT_BUFFERFLAGS_SILENT) == 0 && data != IntPtr.Zero)
        {
            var raw = new byte[frames * channels * bytesPerSample];
            Marshal.Copy(data, raw, 0, raw.Length);

            for (var f = 0; f < frames; f++)
            {
                double sum = 0;

                for (var c = 0; c < channels; c++)
                {
                    var offset = (f * channels + c) * bytesPerSample;
                    sum += ReadSample(raw, offset, bits, isFloat);
                }

                mono[f] = (float)(sum / channels);
            }
        }

        // 线性重采样到 16 kHz
        var ratio = (double)rate / SampleRate;
        var outCount = (int)(frames / ratio);
        var result = new byte[Math.Max(0, outCount) * 2];

        for (var i = 0; i < outCount; i++)
        {
            var source = i * ratio;
            var i0 = Math.Min((int)source, Math.Max(0, frames - 1));
            var i1 = Math.Min(i0 + 1, Math.Max(0, frames - 1));
            var frac = source - i0;
            var v = mono[i0] + (mono[i1] - mono[i0]) * (float)frac;
            // float(-1..1) → short
            var scaled = (short)Math.Clamp(v * short.MaxValue, short.MinValue, short.MaxValue);
            result[i * 2] = (byte)(scaled & 0xFF);
            result[(i * 2) + 1] = (byte)((scaled >> 8) & 0xFF);
        }

        return result;
    }

    private static float ReadSample(byte[] raw, int offset, int bits, bool isFloat)
    {
        switch (bits)
        {
            case 16:
            {
                var v = (short)(raw[offset] | (raw[offset + 1] << 8));
                return v / (float)short.MaxValue;
            }

            case 32 when isFloat:
                return BitConverter.ToSingle(raw, offset);

            case 32:
            {
                var v = BitConverter.ToInt32(raw, offset);
                return v / (float)int.MaxValue;
            }

            case 24:
            {
                var v = raw[offset] | (raw[offset + 1] << 8) | (raw[offset + 2] << 16);

                if ((v & 0x800000) != 0)
                {
                    v -= 0x1000000;
                }

                return v / 8388608f;
            }

            case 8:
                return (raw[offset] - 128) / 128f;

            default:
                return 0;
        }
    }

    /// <summary>16 bit PCM 的均方根电平，0..1。</summary>
    private static double Rms(byte[] pcm16)
    {
        if (pcm16.Length < 2)
        {
            return 0;
        }

        double sum = 0;
        var count = pcm16.Length / 2;

        for (var i = 0; i < count; i++)
        {
            var v = (short)(pcm16[i * 2] | (pcm16[(i * 2) + 1] << 8)) / 32768.0;
            sum += v * v;
        }

        return Math.Sqrt(sum / count);
    }

    private static string DescribeFailure(Exception ex)
    {
        var message = ex.Message;

        if (ex is COMException com)
        {
            return com.HResult switch
            {
                unchecked((int)0x80070005) => "没有麦克风访问权限，请在系统设置里允许桌面应用使用麦克风",
                unchecked((int)0x88890008) => "麦克风不支持所需的音频格式",
                unchecked((int)0x8007001F) => "麦克风正被其它程序独占",
                unchecked((int)0x80070490) => "找不到麦克风设备",
                _ => "麦克风初始化失败（0x" + com.HResult.ToString("X8") + "）",
            };
        }

        return message.Length > 0 ? message : "音频采集失败";
    }

    private static IMMDeviceEnumerator CreateEnumerator()
    {
        var type = Type.GetTypeFromCLSID(AudioNative.CLSID_MMDeviceEnumerator, throwOnError: true)!;
        return (IMMDeviceEnumerator)Activator.CreateInstance(type)!;
    }

    private static string GetFriendlyName(IMMDevice device)
    {
        try
        {
            device.OpenPropertyStore(AudioNative.STGM_READ, out var store);
            var key = AudioNative.PKEY_Device_FriendlyName;
            store.GetValue(ref key, out var value);

            try
            {
                return value.vt == 31 /*VT_LPWSTR*/ && value.pointer != IntPtr.Zero
                    ? Marshal.PtrToStringUni(value.pointer) ?? string.Empty
                    : string.Empty;
            }
            finally
            {
                AudioNative.PropVariantClear(ref value);
                Marshal.ReleaseComObject(store);
            }
        }
        catch (Exception)
        {
            return string.Empty;
        }
    }
}