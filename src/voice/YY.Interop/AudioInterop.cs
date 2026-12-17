using System.Runtime.InteropServices;

namespace YY.Interop;

/// <summary>
/// WASAPI 采集所需的 COM 与 Win32 声明。
///
/// 单独一个文件、单独一个静态类（而不是往 Native.cs 里塞）：
/// Native.cs 是"全项目共用的 Win32 词汇表"，音频这套 IMMDevice/IAudioClient
/// 只有采集器会用，混进去会让本就 316 行的 Native.cs 更难读。
/// </summary>
internal static class AudioNative
{
    public const uint COINIT_MULTITHREADED = 0;

    /// <summary>EDataFlow：采集设备是 1，渲染设备是 0（写反了就拿到扬声器）。</summary>
    public static class EDataFlow
    {
        public const int Render = 0;
        public const int Capture = 1;
        public const int All = 2;
    }

    /// <summary>ERole。</summary>
    public static class ERole
    {
        public const int Console = 0;
        public const int Multimedia = 1;
        public const int Communications = 2;
    }

    public const uint CLSCTX_ALL = 23;

    public const uint STGM_READ = 0;

    public const int AUDCLNT_SHAREMODE_SHARED = 0;

    public const int AUDCLNT_STREAMFLAGS_EVENTCALLBACK = 0x00040000;

    public const int AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM = unchecked((int)0x80000000);

    public const int AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY = 0x08000000;

    public const uint AUDCLNT_BUFFERFLAGS_SILENT = 0x2;

    public static readonly Guid CLSID_MMDeviceEnumerator = new("BCDE0395-E52F-467C-8E3D-C4579291692E");

    /// <summary>PKEY_Device_FriendlyName = {{a45c254e-df1c-4efd-8020-67d146a850e0}}, 14</summary>
    public static readonly PROPERTYKEY PKEY_Device_FriendlyName = new()
    {
        fmtid = new Guid("a45c254e-df1c-4efd-8020-67d146a850e0"),
        pid = 14,
    };

    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    public struct WAVEFORMATEX
    {
        public ushort wFormatTag;
        public ushort nChannels;
        public uint nSamplesPerSec;
        public uint nAvgBytesPerSec;
        public ushort nBlockAlign;
        public ushort wBitsPerSample;
        public ushort cbSize;
    }

    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    public struct PROPERTYKEY
    {
        public Guid fmtid;
        public int pid;
    }

    /// <summary>只处理 VT_LPWSTR 的简化版本（够读设备名）。</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct PROPVARIANT
    {
        public ushort vt;
        public ushort wReserved1;
        public ushort wReserved2;
        public ushort wReserved3;
        public IntPtr pointer;
        public IntPtr pointer2;
    }

    [DllImport("ole32.dll")]
    public static extern int CoInitializeEx(IntPtr reserved, uint coInit);

    [DllImport("ole32.dll")]
    public static extern void CoUninitialize();

    [DllImport("ole32.dll", ExactSpelling = true, PreserveSig = false)]
    public static extern void PropVariantClear(ref PROPVARIANT pvar);

    [DllImport("avrt.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr AvSetMmThreadCharacteristicsW(string taskName, out uint taskIndex);

    [DllImport("avrt.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool AvRevertMmThreadCharacteristics(IntPtr handle);
}

[ComImport]
[Guid("A95664D2-9614-4F35-A746-DE8DB63617E6")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IMMDeviceEnumerator
{
    [PreserveSig]
    int EnumAudioEndpoints(int dataFlow, int stateMask, out IntPtr devices);

    [PreserveSig]
    int GetDefaultAudioEndpoint(int dataFlow, int role, out IMMDevice device);

    [PreserveSig]
    int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string id, out IMMDevice device);

    [PreserveSig]
    int RegisterEndpointNotificationCallback(IntPtr client);

    [PreserveSig]
    int UnregisterEndpointNotificationCallback(IntPtr client);
}

[ComImport]
[Guid("D666063F-1587-4E43-81F1-B948E807363F")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IMMDevice
{
    void Activate(ref Guid iid, uint clsCtx, IntPtr activationParams,
        [MarshalAs(UnmanagedType.IUnknown)] out object iface);

    void OpenPropertyStore(uint access, out IPropertyStore properties);

    void GetId([MarshalAs(UnmanagedType.LPWStr)] out string id);

    void GetState(out uint state);
}

[ComImport]
[Guid("886d8eeb-8cf2-4446-8d02-cdba1dbdcf99")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IPropertyStore
{
    void GetCount(out uint count);

    void GetAt(uint index, out AudioNative.PROPERTYKEY key);

    void GetValue(ref AudioNative.PROPERTYKEY key, out AudioNative.PROPVARIANT value);

    void SetValue(ref AudioNative.PROPERTYKEY key, ref AudioNative.PROPVARIANT value);

    void Commit();
}

[ComImport]
[Guid("1CB9AD4C-DBFA-4C32-B178-C2F568A703B2")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IAudioClient
{
    [PreserveSig]
    int Initialize(int shareMode, int streamFlags, long bufferDuration, long periodicity,
        IntPtr format, IntPtr sessionGuid);

    [PreserveSig]
    int GetBufferSize(out uint frames);

    [PreserveSig]
    int GetStreamLatency(out long latency);

    [PreserveSig]
    int GetCurrentPadding(out uint padding);

    [PreserveSig]
    int IsFormatSupported(int shareMode, IntPtr format, out IntPtr closestMatch);

    [PreserveSig]
    int GetMixFormat(out IntPtr deviceFormat);

    [PreserveSig]
    int GetDevicePeriod(out long defaultPeriod, out long minimumPeriod);

    [PreserveSig]
    int Start();

    [PreserveSig]
    int Stop();

    [PreserveSig]
    int Reset();

    [PreserveSig]
    int SetEventHandle(IntPtr handle);

    [PreserveSig]
    int GetService(ref Guid iid, [MarshalAs(UnmanagedType.IUnknown)] out object service);
}

/// <summary>
/// IAudioClient2 = IAudioClient + SetClientProperties / GetBufferSizeLimits / SetVolume.
/// 用来开 Windows 自带的**语音处理**（回声消除 + 噪声抑制）：背景视频/音乐声不会被录进来。
/// COM 接口继承：vtable 前半段必须与 IAudioClient 完全一致，这里显式声明一遍以保证顺序。
/// </summary>
[ComImport]
[Guid("726778CD-F60A-4EDA-82DE-E47610CD78AA")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IAudioClient2
{
    // ── IAudioClient ──
    [PreserveSig] int Initialize(int shareMode, int streamFlags, long bufferDuration, long periodicity, IntPtr format, IntPtr sessionGuid);
    [PreserveSig] int GetBufferSize(out uint frames);
    [PreserveSig] int GetStreamLatency(out long latency);
    [PreserveSig] int GetCurrentPadding(out uint padding);
    [PreserveSig] int IsFormatSupported(int shareMode, IntPtr format, out IntPtr closestMatch);
    [PreserveSig] int GetMixFormat(out IntPtr deviceFormat);
    [PreserveSig] int GetDevicePeriod(out long defaultPeriod, out long minimumPeriod);
    [PreserveSig] int Start();
    [PreserveSig] int Stop();
    [PreserveSig] int Reset();
    [PreserveSig] int SetEventHandle(IntPtr handle);
    [PreserveSig] int GetService(ref Guid iid, [MarshalAs(UnmanagedType.IUnknown)] out object service);

    // ── IAudioClient2 ──
    [PreserveSig] int SetClientProperties(ref AudioClientOptions properties);
    [PreserveSig] int GetBufferSizeLimits(IntPtr format, int shareMode, out long defaultPeriod, out long minPeriod);
    [PreserveSig] int SetVolume(float value);
}

/// <summary>
/// IAudioEffectsManager：对**某条音频流**枚举/开关系统音频效果（AEC、噪声抑制）。
///
/// ── 怎么拿（官方文档）────────────────────────────────
/// 通过 <c>IAudioClient.GetService(IID_IAudioEffectsManager)</c> 取，**不是**独立 COM 激活；
/// 必须在 <c>Initialize</c> 之后、<c>Start</c> 之前调。
///
/// ── 为什么要它（2026-12-04）────────────────────────
/// 用户反馈：背景视频/音乐声会被录进去一起识别。Windows 自带的回声消除正是干这个的
/// （Teams / 微信语音都用它），不用引入任何模型。
/// </summary>
[ComImport]
[Guid("4460B3AE-4B44-4527-8676-7548A8ACD260")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IAudioEffectsManager
{
    /// <summary>枚举这条流上可用的效果。返回 CoTaskMem 数组，调用方释放。</summary>
    [PreserveSig] int GetAudioEffects(out IntPtr effects, out uint numEffects);

    /// <summary>开/关某个效果（<see cref="AudioEffectState"/>）。</summary>
    [PreserveSig] int SetAudioEffectState(ref Guid effectId, int state);
}

/// <summary>audioclient.h 的 AudioEffect：一个效果条目（id + 名称 +状态）。</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct AudioEffect
{
    public Guid Id;
    public int State;
    [MarshalAs(UnmanagedType.LPWStr)] public string? Name;
}

internal static class AudioEffectState
{
    public const int Off = 0;
    public const int On = 1;
}

/// <summary>ksmedia.h：AUDIO_EFFECT_TYPE_ACOUSTIC_ECHO_CANCELLATION。</summary>
internal static class AudioEffectTypes
{
    public static readonly Guid AcousticEchoCancellation = new("6f64adbe-8211-11e2-8c70-2c27d7f001fa");

    /// <summary>ksmedia.h：AUDIO_EFFECT_TYPE_NOISE_SUPPRESSION。</summary>
    public static readonly Guid NoiseSuppression = new("49c36f8c-1e4a-4b9a-9d3d-5ee2b1a1f3d1");
}

/// <summary>AudioClientProperties（Windows 8+）：开 RAW 或"语音处理"二选一。</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct AudioClientOptions
{
    public uint cbSize;
    public int bIsOffload;
    public int bIsRaw;
    public uint Options;
}

internal static class AudioClientOptionsFlags
{
    /// <summary>AUDCLNT_STREAMOPTIONS_RAW：绕过音频引擎的全部处理（我们要反过来：要处理）。</summary>
    public const uint RAW = 0x1;

    /// <summary>AUDCLNT_STREAMOPTIONS_AMBISONICS：无关。</summary>
    public const uint AMBISONICS = 0x4;
}

[ComImport]
[Guid("C8ADBD64-E71E-48A0-A4DE-185C395CD317")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IAudioCaptureClient
{
    [PreserveSig]
    int GetBuffer(out IntPtr data, out uint framesRead, out uint flags,
        out long devicePosition, out long qpcPosition);

    [PreserveSig]
    int ReleaseBuffer(uint framesRead);

    [PreserveSig]
    int GetNextPacketSize(out uint packetSize);
}
