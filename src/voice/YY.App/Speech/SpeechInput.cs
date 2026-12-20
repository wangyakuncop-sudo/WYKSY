using System.Diagnostics;
using System.IO;
using System.Windows.Threading;
using YY.Core.Config;
using YY.Core.Diagnostics;
using YY.Core.Speech;
using YY.Interop;

namespace YY.App.Speech;

/// <summary>
/// 语音输入总管：热键 → 采集 → 识别 → 注入当前焦点输入框。
///
/// ── 识别通道的选择（2026-12-01 实测后定的）────────────
/// ① **千帆应用实例接口** <c>qianfan.baidubce.com/v2/app/instance/vop_asr</c>：
///    用现有大模型 Key 就能调（不需要控制台开通任何语音服务），
///    一次上传整段音频、同步返回、**自带标点**。实测 5.5 s 音频 680 ms 出文本。
/// ② **本地 SAPI 引擎**：不需要任何 Key 与网络，云端失败时兜底。
/// ③ <c>aip.baidubce.com</c> 的实时流式：需要单独开通「语音识别大模型」，
///    本账号返回 -3004，代码保留（Core/Speech/BaiduRealtimeAsr、AsrSession）待开通后启用。
///
/// ── 落地通道 ─────────────────────────────────────────
/// 只走**外部注入**（UIA 整值 / 原生 Edit 的 EM_REPLACESEL / 合成 Unicode 打字），
/// 目标永远是「按下那一刻的前台窗口」的焦点输入框。
/// YY 没有自己的输入框，所以写不进目标时**绝不往任何窗口塞字**：
/// 只记日志 + 把结果标成错误交给 <see cref="ISpeechUi"/> 显示。
/// （TSF 文本服务已整体移除：它会把 DLL 加载进每个应用进程，曾打瘫整个桌面的右键与快捷键。）
/// </summary>
public sealed class SpeechInput : IDisposable
{
    private const int MaxRecordedBytes = 16000 * 2 * 60;

    /// <summary>短于这个长度的录音直接判「没听清」，不浪费一次请求。</summary>
    private const int MinRecordedBytes = 16000 * 2 / 2;

    /// <summary>
    /// 按住多久才认为是"在说话"（毫秒）。
    ///
    /// ── 为什么是 300 而不是 200（2026-12-02 定）──────────
    /// 触发键是**方向键**（默认 ↑，2026-12-12 前是右方向键），它的本职是"按住连续滚光标"。
    /// Windows 的键盘重复延迟通常 250–500 ms，阈值压在 200 时，
    /// 用户按住方向键快速移动光标会被误判成说话（录到一段环境音）。
    /// 300 ms 能过滤掉绝大多数滚动操作，代价只是说话开头多丢 0.1 s ——
    /// 反正提示文案本来就让用户"按下去稍顿再开口"。
    /// </summary>
    private const int HoldThresholdMs = 300;

    private readonly YySettings _config;

    /// <summary>结果 / 预览显示。默认是 <see cref="NullSpeechUi"/>：什么都不显示。</summary>
    private readonly ISpeechUi _ui;

    /// <summary>UI 线程：三个定时器与所有浮层调用都跑在它上面。</summary>
    private readonly Dispatcher _uiDispatcher;

    /// <summary>取云端 Key（宿主注入；每次识别现取，不缓存明文）。</summary>
    private readonly Func<string?> _apiKey;

    private readonly DispatcherTimer _hold;
    private readonly DispatcherTimer _poll;
    private readonly DispatcherTimer _threshold;
    private readonly MemoryStream _recorded = new();
    private readonly Stopwatch _clock = new();

    private GlobalHotKey? _hotKey;
    private RawKeyboard? _raw;
    private KeyboardHook? _hook;
    private AudioCapture? _capture;
    private uint _modifiers;
    private int _virtualKey;

    /// <summary>长按模式的虚拟键（0 = 未启用）。RightAlt=0xA5，LeftAlt=0xA4，Alt=0x12（左右都算）。</summary>
    private int _holdVk;
    private bool _wasDown;

    /// <summary>本次不做注入（前台是全屏窗口时不抢焦点、不发按键）。</summary>
    private bool _suppressInject;
    private long _downAt;
    private long _voiceStart;

    /// <summary>松手时刻（<see cref="_clock"/> 毫秒）。0 表示本轮还没松手 —— 时延日志靠它算「松手之后」。</summary>
    private long _releaseAt;

    /// <summary>拿到识别文本的时刻（松手之后、注入之前）。</summary>
    private long _textAt;

    /// <summary>上次预热识别通道的时刻；0 表示还没预热过。</summary>
    private long _lastWarmAt;

    /// <summary>采集已经开了但还没到阈值 —— 这段音频要不要用还没定。</summary>
    private bool _preCapturing;

    /// <summary>两次预热的最小间隔：连接池 5 分钟才失效，一分钟一次已经足够，别每句话都打一次接口。</summary>
    private const int WarmUpIntervalMs = 60_000;
    private bool _recording;
    private bool _disposed;

    /// <summary>千帆 app_id 缓存：第一次用时拉一次 /v2/apps，取第一个应用。</summary>
    private static string? _cachedAppId;

    /// <summary>本地流式识别器（可空；为空或不可用时行为与原来逐字一致）。</summary>
    private readonly IStreamingAsr? _localAsr;

    /// <summary>预览节流：两次刷新至少隔这么久，避免每块都刷 UI。</summary>
    private const int PreviewMinIntervalMs = 150;

    private long _lastPreviewAt = -1000;
    private string _lastPreviewText = string.Empty;

    /// <summary>本轮第一段非空预览出现的时刻（相对按下）；<0 = 还没出现。指标日志用。</summary>
    private long _firstPreviewAt = -1;

    /// <summary>预览文字是否已经写进了目标输入框（原生 Edit/RichEdit 才允许）；定稿时要替换掉。</summary>
    private bool _previewInTarget;

    /// <summary>写进目标输入框的预览字数（定稿时按这个长度撤回）。</summary>
    private int _previewInTargetLen;

    /// <summary>目标焦点控件是否原生 Edit / RichEdit（按下时判定一次）。</summary>
    private bool _canPreviewInTarget;

    /// <summary>目标控件支持 UIA ValuePattern（Chromium 输入框就是这种），预览可以整值写入。</summary>
    private bool _canPreviewViaUia;

    /// <summary>UIA 预览前的控件原文 —— 定稿时 = 原文 + 最终文字，空结果时 = 原文。</summary>
    private string _previewOriginal = string.Empty;

    /// <summary>合成打字预览：已经打进输入框的预览字数（定稿时按这个数 Backspace 撤回）。</summary>
    private int _typedPreviewLen;

    /// <summary>是否用合成打字做预览（UIA 不可用且非原生编辑器时的最后一层）。</summary>
    private bool _canPreviewByTyping;

    /// <summary>后台探针是否还在跑（跑完前预览先走浮层）。</summary>
    private volatile bool _probePending;

    /// <summary>本轮收到的音频块数（首字指标用来看是不是没数据进来）。</summary>
    private int _audioBlocks;

    /// <summary>语音活动门：静音段不进录音缓冲、不推本地解码。每轮新建（校准按本轮底噪）。</summary>
    private VoiceGate? _gate;

    /// <summary>pre-roll 是否已补回（只在第一次判定为语音时补一次）。</summary>
    private bool _preRollRestored;

    public SpeechInput(YySettings config, IStreamingAsr? localAsr, ISpeechUi ui, Dispatcher uiDispatcher, Func<string?> apiKey)
    {
        _config = config;
        _localAsr = localAsr;
        _ui = ui;
        _uiDispatcher = uiDispatcher;
        _apiKey = apiKey;

        // 定时器必须绑在 UI 线程的 Dispatcher 上（原来是从浮层实例上取的）。
        _hold = new DispatcherTimer(DispatcherPriority.Normal, uiDispatcher) { Interval = TimeSpan.FromMilliseconds(30) };
        _poll = new DispatcherTimer(DispatcherPriority.Normal, uiDispatcher) { Interval = TimeSpan.FromMilliseconds(25) };
        _threshold = new DispatcherTimer(DispatcherPriority.Normal, uiDispatcher) { Interval = TimeSpan.FromMilliseconds(20) };

        if (localAsr is not null)
        {
            localAsr.Partial += OnLocalPartial;
        }

        // 这个时钟必须一直在走：长按判定靠它算"按住多久"。
        // （曾经只在 Begin() 里 Restart 过一次，结果没开始录音时它永远为 0，
        //   于是 200ms 阈值永远达不到 —— 表现就是"长按没反应"。）
        _clock.Start();

        _hold.Tick += (_, _) => OnHoldTick();
        _poll.Tick += (_, _) => OnPollTick();
        _threshold.Tick += (_, _) => OnThresholdTick();
    }

    public event Action<string>? Status;

    public bool IsAvailable => _hotKey is not null || _raw is not null || _hook is not null || _holdVk != 0;

    /// <summary>按下那一刻的前台窗口（注入目标）。识别完成时用户可能已经切走了。</summary>
    public IntPtr TargetHwnd { get; private set; }

    /// <summary>按下那一刻的前台进程 ID（注入校验与日志用）。</summary>
    public int TargetPid { get; private set; }

    public bool Register()
    {
        // ① 长按单个修饰键（如 RightAlt / LeftShift；默认热键是方向键 ↑，走下面的钩子分支）：RegisterHotKey 不支持裸修饰键。
        //    优先 Raw Input（事件驱动、零轮询、不是钩子），注册失败退回 25 ms 轮询。
        if (TryParseHoldKey(_config.SpeechHotKey, out var holdVk))
        {
            _holdVk = holdVk;
            _wasDown = false;

            // 方向键必须用钩子：它的本职是"按住连续移动光标"，
            // 不拦截的话说话期间光标会一路移动，插入位置就错了。
            // 钩子只吞这一个键，短按（< 阈值）会补发一次，原有习惯不变。
            if (IsArrowKey(holdVk) && RegisterArrowHook(holdVk))
            {
                return true;
            }

            _raw = new RawKeyboard();

            if (_raw.Register())
            {
                _raw.KeyDown += OnRawKeyDown;
                _raw.KeyUp += OnRawKeyUp;

                Log.Info("语音输入：长按 " + _config.SpeechHotKey + " 说话（Raw Input）");
                return true;
            }

            _raw.Dispose();
            _raw = null;
            _poll.Start();

            Log.Warn("语音输入：Raw Input 注册失败，退回 25 ms 轮询");
            Log.Info("语音输入：长按 " + _config.SpeechHotKey + " 说话");
            return true;
        }

        // ② 组合热键（Ctrl+Alt+Space 之类）
        if (!ParseCombo(_config.SpeechHotKey, out var modifiers, out var key))
        {
            Log.Warn("语音热键无法解析：" + _config.SpeechHotKey);
            return false;
        }

        _modifiers = modifiers;
        _virtualKey = key;

        _hotKey = new GlobalHotKey();
        _hotKey.Pressed += OnHotKeyPressed;

        var ok = _hotKey.Register(modifiers, (uint)key,
            (0x0002u | 0x0004u, 0x20u),
            (0x0001u | 0x0004u, 0x53u));

        if (!ok)
        {
            _hotKey.Pressed -= OnHotKeyPressed;
            _hotKey.Dispose();
            _hotKey = null;
            return false;
        }

        if (_hotKey.RegisteredCombo != _config.SpeechHotKey)
        {
            Log.Info("语音热键降级为 " + _hotKey.RegisteredCombo);
        }

        return true;
    }

    /// <summary>方向键（↑/←/→）需要钩子拦截，其余按键用 Raw Input 即可。</summary>
    private static bool IsArrowKey(int vk) => vk is 0x25 or 0x26 or 0x27;

    private bool RegisterArrowHook(int vk)
    {
        var hook = new KeyboardHook();

        if (!hook.Register(vk, HoldThresholdMs))
        {
            hook.Dispose();
            Log.Warn("语音：方向键钩子安装失败，退回 Raw Input（说话时光标会移动）");
            return false;
        }

        hook.HoldStarted += OnArrowHoldStarted;

        // 2026-12-03（B1）：按下即开始采集，松开时再决定这段音频要不要用。
        // 所以不再订阅 HoldEnded（它只在长按时发），改订 Pressed / Released（长短都发）。
        hook.Pressed += OnArrowPressed;
        hook.Released += OnArrowReleased;
        _hook = hook;

        Log.Info("语音输入：长按 " + _config.SpeechHotKey + " 说话（最小键盘钩子，短按仍可移动光标）");
        return true;
    }

    private void OnArrowHoldStarted()
    {
        _uiDispatcher.BeginInvoke(new Action(() =>
        {
            if (_recording || _disposed)
            {
                return;
            }

            CaptureTarget();
            Log.Info("语音：长按达到阈值 " + HoldThresholdMs + "ms，开始录音");
            Begin();
        }));
    }

    /// <summary>方向键按下：立刻开麦（预采集），阈值只决定这段音频要不要用。</summary>
    private void OnArrowPressed()
    {
        _uiDispatcher.BeginInvoke(new Action(() =>
        {
            if (_recording || _disposed)
            {
                return;
            }

            // 目标窗口要在按下那一刻锁定（说话中途切窗口不能改目标）
            CaptureTarget();
            StartPreCapture();
        }));
    }

    /// <summary>方向键松开：够长就收尾识别，不够长就把预采集的音频整段丢掉。</summary>
    private void OnArrowReleased()
    {
        _uiDispatcher.BeginInvoke(new Action(() =>
        {
            if (_recording)
            {
                EndHold();      // 长按：正常收尾（钩子负责不补发方向键）
                return;
            }

            DiscardPreCapture();   // 短按：钩子会把方向键补发回去，这里只丢音频
        }));
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        _hold.Stop();
        _poll.Stop();
        _threshold.Stop();
        Cancel();

        if (_hook is not null)
        {
            _hook.HoldStarted -= OnArrowHoldStarted;
            _hook.Pressed -= OnArrowPressed;
            _hook.Released -= OnArrowReleased;
            _hook.Dispose();
            _hook = null;
        }

        if (_raw is not null)
        {
            _raw.KeyDown -= OnRawKeyDown;
            _raw.KeyUp -= OnRawKeyUp;
            _raw.Dispose();
            _raw = null;
        }

        if (_hotKey is not null)
        {
            _hotKey.Pressed -= OnHotKeyPressed;
            _hotKey.Dispose();
            _hotKey = null;
        }

        if (_localAsr is not null)
        {
            _localAsr.Partial -= OnLocalPartial;
            _localAsr.Dispose();
        }

        // 浮层归宿主所有（ISpeechUi 是注入进来的），这里不关它。
    }

    /// <summary>把 "Ctrl+Alt+Space" 解析成修饰位与虚拟键码。</summary>
    public static bool ParseCombo(string combo, out uint modifiers, out int virtualKey)
    {
        modifiers = 0;
        virtualKey = 0;

        if (string.IsNullOrWhiteSpace(combo))
        {
            return false;
        }

        foreach (var raw in combo.Split('+', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
        {
            switch (raw.ToLowerInvariant())
            {
                case "ctrl":
                case "control":
                    modifiers |= 0x0002;
                    break;

                case "alt":
                    modifiers |= 0x0001;
                    break;

                case "shift":
                    modifiers |= 0x0004;
                    break;

                case "win":
                    modifiers |= 0x0008;
                    break;

                case "space":
                    virtualKey = 0x20;
                    break;

                default:
                    if (raw.Length == 1 && char.IsLetterOrDigit(raw[0]))
                    {
                        virtualKey = char.ToUpperInvariant(raw[0]);
                    }
                    else if (raw.StartsWith('F') && int.TryParse(raw[1..], out var fn) && fn is >= 1 and <= 24)
                    {
                        virtualKey = 0x70 + fn - 1;
                    }
                    else
                    {
                        return false;
                    }

                    break;
            }
        }

        return virtualKey != 0 && modifiers != 0;
    }

    /// <summary>"RightAlt" / "LeftAlt" / "Alt" / "Ctrl" 这类单个修饰键 → 虚拟键码；不是则返回 false。</summary>
    public static bool TryParseHoldKey(string combo, out int virtualKey)
    {
        virtualKey = 0;

        switch ((combo ?? string.Empty).Trim().ToLowerInvariant())
        {
            // 方向键：VK_UP / VK_RIGHT / VK_LEFT（不分左右）
            case "up":
            case "arrowup":
                virtualKey = 0x26;
                return true;

            case "right":
            case "arrowright":
                virtualKey = 0x27;
                return true;

            case "left":
            case "arrowleft":
                virtualKey = 0x25;
                return true;

            // 0x10 = VK_SHIFT（左右都算）；0xA0/0xA1 = 左/右 Shift。
            // Raw Input 会把 Shift 归一化成 A0/A1，见 MatchesHold。
            case "shift":
                virtualKey = 0x10;
                return true;

            case "leftshift":
                virtualKey = 0xA0;
                return true;

            case "rightshift":
                virtualKey = 0xA1;
                return true;

            // 0x12 = VK_MENU（左右都算）；Raw Input 归一化成 A4/A5
            case "alt":
                virtualKey = 0x12;
                return true;

            case "leftalt":
                virtualKey = 0xA4;
                return true;

            case "rightalt":
                virtualKey = 0xA5;
                return true;

            case "ctrl":
            case "control":
                virtualKey = 0x11;
                return true;

            default:
                return false;
        }
    }

    // ── 触发 ──

    private bool MatchesHold(int vk) =>
        vk == _holdVk
        || (_holdVk == 0x10 && (vk == 0xA0 || vk == 0xA1))    // 裸 Shift：左右都算
        || (_holdVk == 0x12 && (vk == 0xA4 || vk == 0xA5));   // 裸 Alt：左右都算

    private void CaptureTarget()
    {
        TargetHwnd = ForegroundWindow.Handle;
        TargetPid = ForegroundWindow.ProcessIdOf(TargetHwnd);
        _suppressInject = false;
    }

    private void OnRawKeyDown(int vk)
    {
        if (_disposed || _wasDown || _recording || !MatchesHold(vk))
        {
            return;
        }

        CaptureTarget();
        _downAt = _clock.ElapsedMilliseconds;
        _wasDown = true;
        _threshold.Start();

        Log.Info("语音：检测到按键按下 vk=0x" + vk.ToString("X2") + " target=" + TargetPid);
    }

    private void OnRawKeyUp(int vk)
    {
        if (_disposed || !_wasDown || !MatchesHold(vk))
        {
            return;
        }

        _wasDown = false;
        _threshold.Stop();
        EndHold();
    }

    private void OnThresholdTick()
    {
        if (!_wasDown)
        {
            _threshold.Stop();
            return;
        }

        if (_recording || _clock.ElapsedMilliseconds - _downAt < HoldThresholdMs)
        {
            return;
        }

        _threshold.Stop();
        Log.Info("语音：长按达到阈值 " + HoldThresholdMs + "ms，开始录音");
        Begin();
    }

    /// <summary>
    /// 轮询回退路径：25 ms 一次看修饰键是否按下。
    ///
    /// ── 为什么必须"按下后再等一小会"才开录 ──────────────
    /// 裸 Alt 被无数正常操作用到（Alt+Tab、Alt+F4、Alt+菜单）。
    /// 如果一按下就开麦，用户每次 Alt+Tab 都会点亮一次麦克风指示灯 —— 那是隐私层面的坏体验，
    /// 也白白打开一次采集设备。折中：**按住 200 ms 才认为是在说话**。
    /// 代价是开头 200 ms 的语音收不到，所以提示文案写成「按住 Alt 稍等再说」。
    /// </summary>
    private void OnPollTick()
    {
        if (_holdVk == 0 || _disposed || _raw is not null)
        {
            return;
        }

        var down = KeyState.IsDown(_holdVk);

        if (down && !_wasDown)
        {
            CaptureTarget();
            _downAt = _clock.ElapsedMilliseconds;
            _wasDown = true;
            Log.Info("语音：检测到按键按下 vk=0x" + _holdVk.ToString("X2") + " target=" + TargetPid);
            return;
        }

        if (!down)
        {
            if (_wasDown)
            {
                _wasDown = false;
                EndHold();
            }

            return;
        }

        // 还按着：够长了就开始录音
        if (!_recording && _clock.ElapsedMilliseconds - _downAt >= HoldThresholdMs)
        {
            Log.Info("语音：长按达到阈值 " + HoldThresholdMs + "ms，开始录音");
            Begin();
        }
    }

    private void EndHold()
    {
        if (!_recording)
        {
            return;
        }

        _hold.Stop();
        _recording = false;
        StopCapture();

        // VAD 指标：底噪 / 门限 / 保留 / 丢弃，一眼看出它拦了多少
        if (_gate is not null)
        {
            Log.Info("语音：VAD 底噪=" + _gate.NoiseFloor.ToString("F4")
                     + " 门限=" + _gate.Threshold.ToString("F4")
                     + " 说话段=" + _gate.SpeechMs + "ms 丢弃=" + _gate.DroppedMs + "ms"
                     + (_gate.SpeechDetected ? "" : "（未检测到语音）"));
        }

        // 按住了但一直没说话：直接提示，不浪费一次云端请求
        if (_gate is not null && !_gate.SpeechDetected)
        {
            _recorded.SetLength(0);
            _ = _uiDispatcher.BeginInvoke(new Action(() => _ui.Finish("没检测到语音", true)));
            Status?.Invoke("识别完成：无语音");
            return;
        }

        // 时延的起点就是这里（用户松手那一刻），后面识别段/注入段都以它为基准
        _releaseAt = _clock.ElapsedMilliseconds;
        _textAt = 0;

        if (_config.SpeechOverlay)
        {
            _ui.ShowBusy("识别中……");
        }

        _ = TranscribeAsync();
    }

    // ── 热键（组合模式）──

    private void OnHotKeyPressed()
    {
        _uiDispatcher.BeginInvoke(new Action(() =>
        {
            if (_recording)
            {
                Cancel();
                Show("已取消", isError: false);
                return;
            }

            CaptureTarget();
            Begin();
        }));
    }

    /// <summary>
    /// 按下即开始采集 —— 「阈值前音频回补」（2026-12-03）。
    ///
    /// ── 为什么（老注释一直在用文案弥补实现）────────────
    /// 原来要按住满 300 ms 才开麦，用户「按下去就开口」时开头那半句直接丢了，
    /// 于是提示文案只能写"按下去稍顿再开口"。现在按下就采，阈值只决定**这段音频要不要用**：
    /// · 够长 → 连预采的 300 ms 一起送去识别，首字不再丢；
    /// · 短按 → 整段丢弃，钩子照常补发方向键，移动光标的习惯不变。
    ///
    /// ── 为什么只给方向键用 ─────────────────────────
    /// 裸 Alt / Shift 是 Alt+Tab、输入法切换这类日常按键，一按下就开麦会把麦克风指示灯
    /// 打成跑马灯（见 OnPollTick 里那段隐私说明）。方向键不是：用户按它就是为了移光标，
    /// 短按的代价只有"麦克风闪一下"。
    /// </summary>
    private void StartPreCapture()
    {
        if (_disposed || _recording || _capture is not null || !_config.SpeechEnabled)
        {
            return;
        }

        if (AudioCapture.DefaultDeviceName().Length == 0)
        {
            return;   // 没有麦克风：不做无用功，真按住时由 Begin 报错
        }

        AudioCapture capture;

        try
        {
            // 开系统回声消除 + 噪声抑制：背景视频/音乐声不会被录进去（2026-12-04 用户反馈）。
            // 驱动不支持时 AudioCapture 内部自动回退，EchoCancellationActive=false。
            capture = new AudioCapture { EnableEchoCancellation = _config.SpeechEchoCancellation };
        }
        catch (Exception ex)
        {
            // 设备被独占 / WASAPI 初始化失败：预采集放弃即可，真按住时 Begin 会再试一次
            Log.Warn("语音：创建采集器失败 " + ex.GetType().Name + "：" + ex.Message);
            return;
        }

        capture.Failed += reason =>
        {
            Log.Warn("语音采集失败：" + reason);

            // 一律回 UI 线程处理：Failed 是在采集线程上抛的，
            // 在那里调 StopCapture 会去 Join 自己（1.5 s 白等）。
            _uiDispatcher.BeginInvoke(new Action(() =>
            {
                var wasRecording = _recording;
                _preCapturing = false;
                StopCapture();

                // 预采集阶段失败要静默 —— 用户可能只是点了下方向键
                if (wasRecording)
                {
                    Show(reason, isError: true);
                }
            }));
        };

        capture.Data += OnAudio;

        _capture = capture;
        _recorded.SetLength(0);
        _voiceStart = _clock.ElapsedMilliseconds;
        _lastPreviewAt = -1000;
        _lastPreviewText = string.Empty;
        _firstPreviewAt = -1;
        _previewInTarget = false;
        _previewInTargetLen = 0;
        _audioBlocks = 0;
        _gate = _config.SpeechVoiceGate ? new VoiceGate(AudioCapture.ChunkMs) : null;
        _preRollRestored = false;

        if (_localAsr is not null)
        {
            // 热词表可能刚被同步工具/托盘更新；先让实现决定是否重载，
            // 再开始新一轮。重载只在两轮之间发生，不会动正在解码的流。
            _localAsr.RefreshConfiguration();
            _localAsr.Reset();

            // 模型懒加载：第一次按键时后台开始加载，不阻塞录音
            if (!_localAsr.IsAvailable)
            {
                _ = _localAsr.WarmUpAsync();
            }
        }

        try
        {
            capture.Start();
            _preCapturing = true;
        }
        catch (Exception ex)
        {
            Log.Warn("语音：启动采集失败 " + ex.GetType().Name + "：" + ex.Message);
            StopCapture();
            _preCapturing = false;
        }
    }

    /// <summary>短按：把预采集的音频整段丢掉（方向键的补发由钩子自己负责）。</summary>
    private void DiscardPreCapture()
    {
        if (_recording)
        {
            return;
        }

        if (_preCapturing)
        {
            Log.Info("语音：短按（未达阈值），丢弃预采集 " + _recorded.Length + " 字节");
        }

        StopCapture();
        _recorded.SetLength(0);
        _preCapturing = false;
    }

    /// <summary>本地流式的预览回调（后台线程）→ 节流后交给浮层。</summary>
    /// <summary>后台判定预览通道：能读能写（且写后读回一致）→ UIA 整值；否则 → 合成打字。</summary>
    private void ProbePreviewChannel(IntPtr hwnd)
    {
        try
        {
            if (!UiaInject.TryReadValue(hwnd, out var original))
            {
                // 读都读不到：UIA 对该窗口不可用（WorkBuddy 那种）→ 合成打字
                _previewOriginal = string.Empty;
                _canPreviewByTyping = true;
                Log.Info("语音：预览将用合成打字写入（UIA 不可读）");
                return;
            }

            _previewOriginal = original;

            if (UiaInject.TrySetValue(hwnd, original))
            {
                _canPreviewViaUia = true;
                Log.Info("语音：预览将写入目标输入框（UIA 整值），原文 " + original.Length + " 字");
            }
            else
            {
                _canPreviewByTyping = true;
                Log.Info("语音：预览将用合成打字写入（控件会丢弃 UIA 写入）");
            }
        }
        catch (Exception ex)
        {
            Log.Debug("语音：预览通道探针失败 " + ex.GetType().Name);
            _canPreviewByTyping = true;
        }
        finally
        {
            _probePending = false;
        }
    }

    private void OnLocalPartial(string text)
    {
        if (!_config.SpeechLocalPreview || string.IsNullOrWhiteSpace(text) || text == _lastPreviewText)
        {
            return;
        }

        var now = _clock.ElapsedMilliseconds;

        if (_firstPreviewAt < 0)
        {
            // 首字延迟：按下→第一段预览出现。方案门槛 ≤ 400 ms，超出说明模型太慢或队列被堵
            _firstPreviewAt = now - _voiceStart;
            Log.Info("本地流式：首字=" + _firstPreviewAt + "ms（按下→预览；音频块=" + _audioBlocks
                     + "，已推 " + (_recorded.Length / 32) + "ms）");
        }

        if (now - _lastPreviewAt < PreviewMinIntervalMs)
        {
            return;
        }

        _lastPreviewAt = now;
        _lastPreviewText = text;

        // ── 显示位置分层（2026-12-04 用户反馈"浮层闪烁看不清，最好在输入窗口显示"）──
        // ① 原生 Edit / RichEdit：直接写进输入框（定稿后 EM_SETSEL 选中撤回重写，安全）
        // ② 其它（Chromium / Office / Electron）：只能浮层 —— 对它们"撤回重打"是事故源
        // 探针还没跑完 → 先走浮层，别让预览等 UIA（否则首字会被拖到秒级）
        if (_probePending)
        {
            _ = _uiDispatcher.BeginInvoke(new Action(() =>
            {
                if (!_disposed)
                {
                    _ui.ShowPreview(text);
                }
            }), DispatcherPriority.Normal);
            return;
        }

        if (_config.SpeechLocalAsr == "preview" && _canPreviewViaUia)
        {
            // UIA 整值写入：原文 + 分隔 + 预览。定稿时再整值写一次（原文 + 最终文字）。
            // 不发按键、不碰焦点，对 Chromium 安全；代价是预览期间控件内容会整体变化。
            var sep = _previewOriginal.Length > 0 && !char.IsWhiteSpace(_previewOriginal[^1]) ? " " : string.Empty;
            _previewInTarget = true;
            _previewInTargetLen = text.Length;

            if (UiaInject.TrySetValue(TargetHwnd, _previewOriginal + sep + text + "…"))
            {
                return;
            }

            // UIA 写入被控件丢弃（DSH/React 实测）→ 这一轮起改用合成打字，预览继续在输入框里出
            Log.Info("语音：预览改走合成打字（UIA 写入被丢弃）");
            _canPreviewViaUia = false;
            _previewInTarget = false;
            _previewInTargetLen = 0;
            _canPreviewByTyping = true;
            _typedPreviewLen = 0;

            if (ForegroundWindow.Handle == TargetHwnd && TextInject.TryType(TargetHwnd, text))
            {
                _typedPreviewLen = text.Length;
                _previewInTarget = true;
            }

            return;
        }

        if (_config.SpeechLocalAsr == "preview" && _canPreviewByTyping)
        {
            // 合成打字预览：增量打新增的字符；无法增量时（撤回失败）退回浮层
            var toType = text.Length >= _typedPreviewLen ? text[_typedPreviewLen..] : string.Empty;

            if (_typedPreviewLen == 0 || toType.Length > 0)
            {
                if (ForegroundWindow.Handle == TargetHwnd && TextInject.TryType(TargetHwnd, toType))
                {
                    _typedPreviewLen += toType.Length;
                    _previewInTarget = true;
                    return;
                }
            }

            // 打字没成功（窗口失焦等）→ 不再尝试，改浮层
            _canPreviewByTyping = false;
        }

        if (_config.SpeechLocalAsr == "preview" && _canPreviewInTarget)
        {
            // 整段重写：撤回上次写的，再写这次的。原生控件 undo 栈是线性的，这样最稳。
            if (_previewInTarget && _previewInTargetLen > 0)
            {
                TextInject.ReplaceTail(TargetHwnd, _previewInTargetLen, text);
                _previewInTargetLen = text.Length;
            }
            else
            {
                if (TextInject.TryReplaceSelection(TargetHwnd, text))
                {
                    _previewInTarget = true;
                    _previewInTargetLen = text.Length;
                }
            }

            // 写进输入框后浮层只留一个极简状态，不再重复显示文字（否则两处都在变）
            _uiDispatcher.BeginInvoke(new Action(() =>
            {
                if (!_disposed)
                {
                    _ui.ShowPreview("（实时听写中…）");
                }
            }), DispatcherPriority.Background);

            return;
        }

        _uiDispatcher.BeginInvoke(new Action(() =>
        {
            if (!_disposed)
            {
                _ui.ShowPreview(text);
            }
        }), DispatcherPriority.Normal);
    }

    private void Begin()
    {
        if (AudioCapture.DefaultDeviceName().Length == 0)
        {
            Show("没有找到麦克风", isError: true);
            return;
        }

        // 前台是独占全屏窗口（游戏 / 全屏视频）时不做注入：它会把桌面输入流吸走，
        // 合成按键必然失败，强行激活还会掉帧 —— 只把结果交给 UI 显示，不抢焦点。
        if (_config.SpeechSkipFullscreen && ForegroundWindow.IsFullscreen(TargetHwnd))
        {
            _suppressInject = true;
            Log.Info("语音：前台是全屏窗口，跳过注入（只显示结果）");
        }

        // 方向键钩子路径在"按下那一刻"就已经开了采集（见 StartPreCapture）；
        // 组合热键路径没有那个信号，这里现开。已有采集时不重复开、也不清缓冲（预采集的音频要留着）。
        StartPreCapture();
        _preCapturing = false;

        if (_capture is null)
        {
            // 采集没起来就别进入"录音中"：否则用户说完才看到"没听清"，还以为是自己没说清
            Show("麦克风不可用", isError: true);
            return;
        }

        // ── 预览落点判定（每轮一次，放在 Begin 而不是 StartPreCapture：后者会被调两次）──
        _canPreviewInTarget = TargetHwnd != IntPtr.Zero && TextInject.IsNativeEditor(TargetHwnd);
        _previewOriginal = string.Empty;
        _canPreviewViaUia = false;

        // ── 探针放后台（2026-12-04 实测：它曾把首字拖到 2.4 s）──────────
        // TryReadValue + TrySetValue 各带 300 ms 超时，再加 60 ms 读回等待，
        // 跑在 UI 线程上时预览回调（Dispatcher.BeginInvoke）全排在它后面 ——
        // 结果"本地预览"比云端定稿还慢，流式形同虚设。现在只做判定、不阻塞录音；
        // 判定完成前，预览先走浮层（不丢字），判定后自动切到输入框。
        _probePending = !_canPreviewInTarget && TargetHwnd != IntPtr.Zero;

        if (_probePending)
        {
            var hwnd = TargetHwnd;
            _ = Task.Run(() => ProbePreviewChannel(hwnd));
        }
        else if (!_canPreviewInTarget && TargetHwnd != IntPtr.Zero)
        {
            // UIA 对该窗口不可用（如 WorkBuddy：UIA 树没开，只暴露 2 个元素）。
            // 退一步：用合成打字把预览真实打进输入框，定稿后 Backspace 撤回。
            _canPreviewByTyping = true;
            _typedPreviewLen = 0;
            Log.Info("语音：预览将用合成打字写入（UIA 不可用），定稿后 Backspace 撤回");
        }

        // 趁录着的 2~3 秒把识别通道预热好（用户感知不到的"白送时间"）
        WarmUpAsr();

        _recording = true;
        _hold.Start();

        if (_config.SpeechEchoCancellation)
        {
            Log.Info("语音：回声消除 " + (_capture?.EchoCancellationActive == true ? "已启用（系统 AEC + NS）" : "未生效（驱动不支持，普通采集）"));
        }

        if (_config.SpeechOverlay)
        {
            _ui.ShowRecording(0);
        }

        Status?.Invoke("开始录音");
    }

    private void OnAudio(AudioChunk chunk)
    {
        _audioBlocks++;

        // ── 语音活动门：静音块不进录音、不推解码 ──────────────────
        // 校准期（前 300 ms）一律先挡住，开口时把 pre-roll 补回来，所以不会漏首字。
        if (_gate is not null && !_gate.Accept(chunk.Pcm16, chunk.Rms))
        {
            return;
        }

        if (_gate is not null && !_preRollRestored && _gate.TakePreRollOnce(out var pre))
        {
            _preRollRestored = true;

            foreach (var block in pre)
            {
                AppendRecorded(block);

                if (_localAsr is not null && _localAsr.IsAvailable)
                {
                    _localAsr.Push(block);
                }
            }
        }

        AppendRecorded(chunk.Pcm16);

        // 本地流式：只是入队，绝不在采集线程上解码（实现方保证非阻塞）
        if (_localAsr is not null && _localAsr.IsAvailable)
        {
            _localAsr.Push(chunk.Pcm16);
        }

        if (_recording && _config.SpeechOverlay)
        {
            var level = chunk.Rms;

            _uiDispatcher.BeginInvoke(new Action(() =>
            {
                if (_recording)
                {
                    _ui.ShowRecording(level);
                }
            }), DispatcherPriority.Background);
        }
    }

    private void AppendRecorded(byte[] pcm)
    {
        if (_recorded.Length < MaxRecordedBytes)
        {
            _recorded.Write(pcm, 0, pcm.Length);
        }
    }

    private void OnHoldTick()
    {
        // 长按模式自己管松开，别让组合模式这条路径把它打断
        if (_holdVk != 0)
        {
            return;
        }

        if (!_recording)
        {
            _hold.Stop();
            return;
        }

        if (KeyState.IsComboDown(_modifiers, _virtualKey))
        {
            return;
        }

        EndHold();
    }

    // ── 识别 ──

    private async Task<string> TranscribeAsync() => await TranscribeCoreAsync().ConfigureAwait(true);

    private async Task<string> TranscribeCoreAsync()
    {
        var pcm = _recorded.ToArray();
        var text = string.Empty;
        var source = "none";

        if (pcm.Length < MinRecordedBytes)
        {
            _ = _uiDispatcher.BeginInvoke(new Action(() => _ui.Finish("没听清，请再说一次", true)));
            Log.Info("语音结束：source=none reason=too-short bytes=" + pcm.Length);
            return text;
        }

        var key = ResolveKey();

        if (key is not null)
        {
            // ── 超时改成按音频长度自适应（2026-12-04 实测驱动的调整）──────────
            // 原来固定 30 秒：服务端一抖动，用户就要对着"识别中……"干等半分钟
            //（实测两次撞满 30 秒，浮层一直转，体感就是"卡死"）。
            // 现在 5 秒底 + 每 10 秒音频 +1 秒，夹在 8~12 秒之间 —— 长录音留够时间，短句快速失败。
            var seconds = pcm.Length / (AudioCapture.SampleRate * 2.0);
            var timeout = TimeSpan.FromSeconds(Math.Clamp(seconds / 10 + 5, 8, 12));

            // 失败/超时重试一次：瞬时抖动占多数，第二次基本都能过；
            // 两次都不行就立刻降级本地，不再让用户等第三次。
            for (var attempt = 1; attempt <= 2 && text.Length == 0; attempt++)
            {
                try
                {
                    var appId = await ResolveAppIdAsync(key).ConfigureAwait(true);
                    var sw = Stopwatch.StartNew();

                    using var asr = new QianfanAsr(key, timeout);
                    text = await asr.TranscribeAsync(appId, pcm).ConfigureAwait(true);
                    source = "qianfan";

                    Log.Info("云端识别：第 " + attempt + " 次成功，" + sw.ElapsedMilliseconds
                             + "ms（上限 " + (int)timeout.TotalSeconds + "s，音频 " + (int)seconds + "s）");
                }
                catch (Exception ex)
                {
                    Log.Warn("云端识别失败（第 " + attempt + " 次）：" + ex.Message);
                }
            }
        }

        // 云端没回来（失败/超时）→ 先问本地流式要定稿，比 SAPI 强得多；本地也没有才退 SAPI。
        if (text.Length == 0 && _localAsr is not null && _localAsr.IsAvailable)
        {
            try
            {
                var localSw = Stopwatch.StartNew();
                text = await _localAsr.FinishAsync(TimeSpan.FromMilliseconds(400)).ConfigureAwait(true);

                if (text.Length > 0)
                {
                    source = "local-stream";
                    Log.Info("本地流式识别：定稿 " + text.Length + " 字，" + localSw.ElapsedMilliseconds + "ms");
                }
            }
            catch (Exception ex)
            {
                Log.Warn("本地流式识别失败：" + ex.GetType().Name);
            }
        }

        if (text.Length == 0)
        {
            try
            {
                var wav = new WavPcm(pcm, AudioCapture.SampleRate).ToWav();
                text = await Task.Run(() => LocalSpeech.Recognize(wav)).ConfigureAwait(true);
                source = text.Length > 0 ? "local" : "none";
            }
            catch (Exception ex)
            {
                Log.Warn("本地识别失败：" + ex.Message);
            }
        }

        Log.Info("语音结束：source=" + source
            + " chars=" + text.Length
            + " audio=" + (pcm.Length / 2 * 1000 / AudioCapture.SampleRate) + "ms"
            + " elapsed=" + (_clock.ElapsedMilliseconds - _voiceStart) + "ms");

        // ⚠️ 这里**不写识别文本**。
        //
        // 曾经写过一行 VOICE_TEXT 带全文给 MoIME 的词库桥接读，撤掉了：
        // 本文件的既有规则是「口述内容不落明文日志」（见写不进窗口那段
        // 的注释），那一行直接违反了它，而且 yy.log 是 8MB 滚动、
        // 不加密、任何进程都能读。
        //
        // 改成写 %LOCALAPPDATA%\YY\phrases\（见 PhraseSink）。
        // 那个目录只存「已成功写进输入框的短语」，与日志分离，
        // 删掉它不影响 YY 运行。

        // 识别段到此为止：后面全是注入的账
        _textAt = _clock.ElapsedMilliseconds;

        // 云端成功时也对照一下本地定稿（只统计，不落地）：
        // 一致率是"云端挂了能不能放心用本地兜底"的唯一依据，必须长期可观测。
        if (source == "qianfan" && text.Length > 0 && _localAsr is not null && _localAsr.IsAvailable)
        {
            try
            {
                var localText = await _localAsr.FinishAsync(TimeSpan.FromMilliseconds(300)).ConfigureAwait(true);

                if (localText.Length > 0)
                {
                    var d = TextMetrics.EditDistance(text, localText);
                    var rate = TextMetrics.Agreement(text, localText);
                    Log.Info("本地流式：定稿 " + localText.Length + " 字，一致率=" + (rate * 100).ToString("F0")
                             + "%（编辑距离 " + d + "/" + Math.Max(text.Length, localText.Length) + "）");
                }
            }
            catch
            {
                // 对照失败不影响主流程
            }
        }

        if (text.Length > 0)
        {
            // 预览已经写进了输入框 → 先把它替换成最终文本，后面的注入链就不再跑（避免写两遍）
            if (_previewInTarget && _canPreviewByTyping && _typedPreviewLen > 0)
            {
                var back = TextInject.Backspace(TargetHwnd, _typedPreviewLen);
                _previewInTarget = false;
                Log.Info("语音：合成打字预览已撤回（Backspace ×" + back + "/" + _typedPreviewLen + "）");
                _typedPreviewLen = 0;

                // 撤回后继续走下面的常规注入链（把最终文字打进去）
            }

            if (_previewInTarget && _canPreviewViaUia)
            {
                var sep = _previewOriginal.Length > 0 && !char.IsWhiteSpace(_previewOriginal[^1]) ? " " : string.Empty;
                var ok = UiaInject.TrySetValue(TargetHwnd, _previewOriginal + sep + text);
                _previewInTarget = false;
                _previewInTargetLen = 0;

                if (ok)
                {
                    Log.Info("语音：预览已替换为定稿（UIA 整值，" + text.Length + " 字，" + source + "）");
                    LogLatency(source, "preview-uia");
                    // 写入成功才算「说成了」——词库只收真正落进输入框的文本
                    PhraseSink.RecordConfirmed(text, TargetPid);
                    _ = _uiDispatcher.BeginInvoke(new Action(() => _ui.Finish(text, false)));
                    Status?.Invoke("识别完成：" + source + "（已写入前台应用）");
                    return text;
                }

                // UIA 定稿写入被丢弃：把预览（若有）还原成原文，再走下面的合成打字注入链
                Log.Warn("语音：UIA 定稿写入被丢弃，还原预览后改走合成打字");
                UiaInject.TrySetValue(TargetHwnd, _previewOriginal);
            }

            if (_previewInTarget && _previewInTargetLen > 0)
            {
                var replaced = TextInject.ReplaceTail(TargetHwnd, _previewInTargetLen, text);
                _previewInTarget = false;
                _previewInTargetLen = 0;

                if (replaced)
                {
                    Log.Info("语音：预览已原地替换为定稿（" + text.Length + " 字，" + source + "）");
                    LogLatency(source, "preview-replace");
                    PhraseSink.RecordConfirmed(text, TargetPid);
                    _ = _uiDispatcher.BeginInvoke(new Action(() => _ui.Finish(text, false)));
                    Status?.Invoke("识别完成：" + source + "（已写入前台应用）");
                    return text;
                }

                // 撤回失败（窗口切走等）：继续走下面的注入链，宁可多写一次也不能丢
                Log.Warn("语音：预览撤回失败，改走常规注入");
            }

            // ② 降级链：原生 Edit 直插 → 合成 Unicode 打字（Edge/Chrome 走这条）。
            //
            // ── 2026-12-03：整段注入挪到后台线程 ──────────────────────
            // 本方法跑在 **UI 线程**上（EndHold ← DispatcherTimer，ConfigureAwait(true) 一路回来），
            // 而 TryInjectFallback 里的 UIA 调用是「同步等结果」的，外加 Thread.Sleep。
            // 实测 110 次注入里有 16 次是「焦点超时 + 读回超时」= **整个窗口卡死 3 秒**。
            // 注入本身不碰 WPF，挪到线程池即可；回到 UI 线程只做浮层与状态通知。
            var (injected, method) = await Task.Run(() =>
            {
                var ok = TryInjectFallback(text, out var m);
                return (ok, m);
            }).ConfigureAwait(true);

            if (injected)
            {
                Log.Info("语音：降级写入成功（" + method + "）");
                LogLatency(source, method);
                PhraseSink.RecordConfirmed(text, TargetPid);
                Show(text, isError: false);
                Status?.Invoke("识别完成：" + source + "（" + method + "）");
                return text;
            }

            // ③ 写不进目标窗口时的行为 —— 这是硬规则：
            //    YY 没有自己的输入框，所以**绝不**往任何窗口塞字（插错窗口比丢字更糟），
            //    只记日志 + 把结果标成错误交给 UI 显示。
            LogLatency(source, "failed");
            // 只记字数，不记内容：口述内容落进明文日志是隐私问题。
            // 文本本身交给 UI（极简形态下是托盘气泡，瞬时、不落盘）。
            Log.Warn("语音：未能写入目标窗口 target=" + TargetPid + "，不落地（避免插进别的窗口）。识别文本 "
                     + text.Length + " 字（内容不落日志）");
            Show(text, isError: true);
            Status?.Invoke("识别完成：" + source + "（未能写入目标窗口）");
        }
        else
        {
            // 一个字都没识别出来，但预览可能已经写进输入框了 —— 必须清掉，不能留半截垃圾
            if (_previewInTarget && _canPreviewByTyping && _typedPreviewLen > 0)
            {
                TextInject.Backspace(TargetHwnd, _typedPreviewLen);
                _typedPreviewLen = 0;
                _previewInTarget = false;
            }
            else if (_previewInTarget && _canPreviewViaUia)
            {
                if (UiaInject.TrySetValue(TargetHwnd, _previewOriginal))
                {
                    Log.Info("语音：未识别出内容，已还原输入框原文（UIA）");
                }
            }
            else if (_previewInTarget && _previewInTargetLen > 0 && TextInject.ReplaceTail(TargetHwnd, _previewInTargetLen, ""))
            {
                Log.Info("语音：未识别出内容，已清除输入框里的预览");
            }

            _previewInTarget = false;
            _previewInTargetLen = 0;
            _ = _uiDispatcher.BeginInvoke(new Action(() => _ui.Finish("没能识别出内容", true)));
            Status?.Invoke("识别完成：无内容");
        }

        return text;
    }

    /// <summary>
    /// 注入的两级兜底：原生 Edit 直插 → 合成 Unicode 打字。
    /// 两者都要求目标仍然是前台（打字只发前台窗口），所以先校验。
    /// </summary>
    private bool TryInjectFallback(string text, out string method)
    {
        method = "none";

        if (_suppressInject || TargetHwnd == IntPtr.Zero || !ForegroundWindow.IsAlive(TargetHwnd))
        {
            return false;
        }

        if (ForegroundWindow.Handle != TargetHwnd)
        {
            Log.Info("语音：目标已不是前台窗口，跳过降级写入");
            method = "not-foreground";
            return false;
        }

        // ⓪ 先让目标窗口回到前台（浮层一闪、用户中途点了别处都会让它失活；
        //    而 SendInput 只发前台窗口，失活时键会被丢弃）。
        if (!ForegroundWindow.Activate(TargetHwnd))
        {
            Log.Info("语音：目标窗口无法回到前台，放弃注入");
            method = "not-foreground";
            return false;
        }

        // 再确保焦点落在真正可编辑的元素上。
        //    Chromium 常把焦点留在顶层框架（或用户点的是"搜索按钮"而非输入框），
        //    这种状态下合成键会被直接丢弃 —— 日志显示成功、框里没有字（GitHub 实测）。
        //    这里用 UIA 的 SetFocus（安全），把焦点推到可写控件上。
        UiaInject.EnsureFocus(TargetHwnd);

        // 给目标窗口一点时间把"被激活"这件事处理完（Chromium 会重建输入上下文）。
        // 2026-12-03：原来是无条件 Sleep(200)；实测激活到可打字通常只要 0~30 ms，这 200 ms 每次都白付。
        // 改成轮询「已回到前台 + 线程有焦点控件」+ 一段最短稳定时间，最坏仍只等 200 ms。
        WaitForTargetReady(TargetHwnd, ReadyTimeoutMs);


        // ① 原生 Edit / RichEdit：EM_REPLACESEL，光标处插入且保留撤销
        if (TextInject.TryReplaceSelection(TargetHwnd, text))
        {
            method = "replace";
            return true;
        }

        // ② 合成打字 + **读回验证**：SendInput 返回成功不算数，
        //    必须回读目标控件长度确认文字真的进去了；没进去就回退到 UIA 设值。
        if (UiaInject.TryTypeVerified(TargetHwnd, text, out var verified))
        {
            method = verified;
            return true;
        }

        // ③ 最后再试一次纯 UIA（读回不可用时上面的分支已经试过打字）
        if (UiaInject.TryAppend(TargetHwnd, text))
        {
            method = "type";
            return true;
        }

        return false;
    }

    /// <summary>激活后等目标就绪的时间上限；轮询命中就提前结束（原来是无条件 200 ms）。</summary>
    private const int ReadyTimeoutMs = 200;

    /// <summary>就绪后仍额外等的最短时间（Chromium 重建输入上下文需要一点时间）。</summary>
    private const int ReadySettleMs = 30;

    /// <summary>
    /// 等目标窗口真的能接收按键：前台已经是它，并且它的线程有焦点控件。
    ///
    /// 为什么不是直接 Sleep：<c>SetForegroundWindow</c> 返回之后，目标进程还要处理 WM_ACTIVATE、
    /// Chromium 还要重建输入上下文。实测这段时间通常是 0~30 ms，所以这里轮询（10 ms 一次）
    /// 到条件成立就往下走，最坏才等到 <paramref name="maxMs"/>。
    /// </summary>
    private static void WaitForTargetReady(IntPtr target, int maxMs)
    {
        var spent = 0;

        while (spent < maxMs)
        {
            if (ForegroundWindow.Handle == target && TextInject.FocusedControl(target) != IntPtr.Zero)
            {
                break;
            }

            System.Threading.Thread.Sleep(10);
            spent += 10;
        }

        System.Threading.Thread.Sleep(ReadySettleMs);
    }

    /// <summary>
    /// 趁录音期间预热识别通道。
    ///
    /// ── 为什么值得（2026-12-03 实测）──────────────
    /// 进程内**第一次**识别要多花 500~700 ms：一次 <c>GET /v2/apps</c> 拿 app_id（实测 248 ms）
    /// 加上冷连接握手；而且连接池空闲 5 分钟就失效，之后第一句又要重付一次。
    /// 录音本身要 2~3 秒，这段时间用户本来就在等自己说完 —— 预热完全免费。
    /// 节流一分钟一次：别每句话都去打一次接口。
    /// </summary>
    private void WarmUpAsr()
    {
        var now = _clock.ElapsedMilliseconds;

        if (_lastWarmAt != 0 && now - _lastWarmAt < WarmUpIntervalMs)
        {
            return;
        }

        _lastWarmAt = now;

        // 全部放后台：ResolveKey 要走 DPAPI 解密，不能压 UI 线程（录制的第一帧要马上出浮层）
        _ = Task.Run(async () =>
        {
            try
            {
                var key = ResolveKey();

                if (key is null)
                {
                    return;
                }

                using var asr = new QianfanAsr(key);
                var apps = await asr.ListAppsAsync().ConfigureAwait(false);

                if (_cachedAppId is null && apps.Count > 0)
                {
                    _cachedAppId = apps[0].Id;
                    Log.Info("语音：识别通道预热完成，app_id=" + _cachedAppId + "（连接已建立）");
                }
            }
            catch (Exception ex)
            {
                Log.Debug("语音：识别通道预热失败 " + ex.GetType().Name);
            }
        });
    }

    /// <summary>
    /// 一条能直接回归的端到端时延：**松手之后**的识别段 / 注入段 / 合计。
    ///
    /// 存在的理由（2026-12-03）：定位「语音慢」时只能 grep 十几条日志手工拼时间轴。
    /// 有这一行，以后任何改动都能一句话复测（直接对旧日志算 p50/p90）。
    /// </summary>
    private void LogLatency(string source, string method)
    {
        if (_releaseAt <= 0)
        {
            return;
        }

        var now = _clock.ElapsedMilliseconds;

        Log.Info("语音时延：识别=" + Math.Max(0, _textAt - _releaseAt) + "ms"
            + " 注入=" + Math.Max(0, now - _textAt) + "ms"
            + " 合计=" + (now - _releaseAt) + "ms"
            + "（" + source + "/" + method + "）");
    }

    private void StopCapture()
    {
        _capture?.Stop();
        _capture?.Dispose();
        _capture = null;
    }

    private void Cancel()
    {
        _hold.Stop();
        _recording = false;
        _preCapturing = false;

        if (_previewInTarget && _canPreviewByTyping && _typedPreviewLen > 0)
        {
            TextInject.Backspace(TargetHwnd, _typedPreviewLen);
            _typedPreviewLen = 0;
        }
        else if (_previewInTarget && _canPreviewViaUia)
        {
            UiaInject.TrySetValue(TargetHwnd, _previewOriginal);
        }
        else if (_previewInTarget && _previewInTargetLen > 0)
        {
            TextInject.ReplaceTail(TargetHwnd, _previewInTargetLen, "");
        }

        _previewInTarget = false;
        _previewInTargetLen = 0;
        StopCapture();
        _recorded.SetLength(0);
        _ = _uiDispatcher.BeginInvoke(new Action(() => _ui.Finish("已取消", false)));
    }

    private void Show(string message, bool isError)
    {
        if (_config.SpeechOverlay || isError)
        {
            _ui.ShowResult(message, isError);
        }
    }

    private async Task<string> ResolveAppIdAsync(string key)
    {
        // settings.json 里写死了 app_id 就直接用，不再打 /v2/apps。
        var configured = (_config.SpeechAppId ?? string.Empty).Trim();

        if (configured.Length > 0)
        {
            return configured;
        }

        if (_cachedAppId is not null)
        {
            return _cachedAppId;
        }

        using var asr = new QianfanAsr(key);
        var apps = await asr.ListAppsAsync().ConfigureAwait(true);

        if (apps.Count == 0)
        {
            throw new InvalidOperationException("账号下没有可用的千帆应用（需要至少一个应用实例）");
        }

        _cachedAppId = apps[0].Id;
        Log.Info("语音识别使用应用：" + apps[0].Name + " (" + _cachedAppId + ")");

        return _cachedAppId;
    }

    /// <summary>取云端 Key：宿主注入的取数器（DPAPI 解密在宿主那边）。失败只记类型名，不记内容。</summary>
    private string? ResolveKey()
    {
        try
        {
            return _apiKey();
        }
        catch (Exception ex)
        {
            Log.Warn("读取语音识别 Key 失败：" + ex.GetType().Name);
            return null;
        }
    }
}
