using System.Diagnostics;
using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Threading;
using YY.App.Speech;
using YY.Core.Config;
using YY.Core.Diagnostics;
using YY.Core.Speech;
using YY.Interop;
using YY.Speech.Local;

namespace YY.App;

/// <summary>
/// 应用入口 / 组合根。
///
/// 形态是**极简后台**：托盘图标 + 全局热键 + 语音转文字；
/// 没有主窗口、没有设置窗（设置靠手改 <c>%LOCALAPPDATA%\YY\settings.json</c>）。
///
/// ShutdownMode 必须显式设为 OnExplicitShutdown（App.xaml 里已声明）：
/// 本应用没有"主窗口"，用默认的 OnLastWindowClose 会在浮层关闭时把进程带走。
/// </summary>
public partial class App : Application
{
    private const string TrayTooltip = "YY · 语音转文字";

    private YySettings _settings = new();

    private SpeechInput? _speech;
    private ISpeechUi _speechUi = NullSpeechUi.Instance;

    /// <summary>识别浮层（可选）。归宿主所有：SpeechInput 只通过 <see cref="ISpeechUi"/> 用它。</summary>
    private SpeechOverlay? _overlay;

    private TrayIcon? _tray;
    private ContextMenu? _trayMenu;
    private MenuItem? _speechToggle;
    private MenuItem? _autoStartToggle;

    // 语音词库同步（mo_dict_sync.exe）的托盘项与自动定时器。
    private MenuItem? _dictSyncStatus;
    private MenuItem? _dictSyncNow;
    private MenuItem? _dictUndo;
    private MenuItem? _dictAutoToggle;
    private MenuItem? _dictPendingItem;
    private DispatcherTimer? _dictSyncTimer;
    private bool _dictSyncRunning;
    private SherpaStreamingAsr? _localSherpa;

    /// <summary>开机自启（<c>--autostart</c>）：静默启动，不弹气泡。</summary>
    private bool _autoStart;

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);

        _autoStart = e.Args.Any(a => a.Equals("--autostart", StringComparison.OrdinalIgnoreCase));

        // ① 日志必须最先挂上：后面每一步（单实例、设置载入、语音接线）都要留痕。
        InitLogging();

        // ② 单实例：必须在建任何窗口之前判定。第二个实例只把命令行转发给已在运行的那个，
        //    然后自己退出 —— 两个实例会各自注册一遍全局热键（第二次必然失败或降级）。
        if (!SingleInstance.TryBecomePrimary())
        {
            var forwarded = SingleInstance.Forward(e.Args);

            Log.Warn(forwarded
                ? "已有实例在运行，命令行已转发，本次启动不创建任何窗口"
                : "已有实例在运行，但命令行转发失败（管道没连上），本次启动放弃");

            Shutdown();
            return;
        }

        // 转发过来的命令行在后台线程收到，必须回 UI 线程再处理。
        SingleInstance.Listen(args => Dispatcher.BeginInvoke(new Action(() => HandleForwardedArgs(args))));

        // ③ DPAPI 适配：Core 不引用 Win32，加解密实现由宿主注入。
        //    必须挂在读密钥之前 —— 否则 YySecretStore.Load 只会回空。
        YySecretStore.Protect = plain => CryptProtect.Protect(Encoding.UTF8.GetString(plain));
        YySecretStore.Unprotect = cipher => Encoding.UTF8.GetBytes(CryptProtect.Unprotect(cipher) ?? string.Empty);

        // ④ 设置（明文 json，手改即可；没有设置窗）。
        _settings = YySettingsStore.Load();

        // ⑤ 兜底：后台常驻应用静默退出最难查，任何未捕获的 UI 线程异常都不杀进程。
        DispatcherUnhandledException += (_, args) =>
        {
            Log.Error("UI 线程未捕获异常：" + args.Exception);
            args.Handled = true;
        };

        AppDomain.CurrentDomain.UnhandledException += (_, args) =>
            Log.Error("域级未捕获异常：" + args.ExceptionObject);

        // ⑥
        Log.Info("YY 启动" + (_autoStart ? "（--autostart，静默）" : string.Empty));

        // ⑦ 开机自启：配置是"真相"，注册表是它的投影 —— 每次启动对齐一次
        //    （用户可能在任务管理器里禁用了，或换了 exe 位置）。
        AlignAutoStart();

        // ⑧ 托盘
        SetupTray();

        // ⑨ 语音
        SetupSpeech();

        // ⑩ 语音词库同步：启动时追平一次，之后定时检查（短语有新内容才跑）。
        StartDictSync();

        // ⑪ 自检：本地模型是否就位、云端 Key 是否已配置（只记有无，绝不记原文）。
        LogStartupState();

        // 正常启动弹一条气泡提示热键；开机自启保持静默。
        if (!_autoStart)
        {
            ShowStartupHint();
        }
    }

    protected override void OnExit(ExitEventArgs e)
    {
        Cleanup();
        base.OnExit(e);
    }

    // ── 日志 ─────────────────────────────────────────────

    /// <summary>
    /// 桌面应用没有控制台，日志必须落盘，否则出问题只能看到"没反应"。
    /// </summary>
    private static void InitLogging()
    {
        // 带字节上限的写入器（Core.Diagnostics.LogFile）：
        // · 主文件 8 MB，超了滚成 yy.log.1（只留一份备份）；
        // · 启动时若发现历史文件已大得离谱（> 32 MB），只保留尾部 1 MB。
        var file = new LogFile(YyPaths.LogPath);

        Log.Sink += (lv, msg) => file.Append(lv, msg);
    }

    // ── 开机自启 ─────────────────────────────────────────

    private void AlignAutoStart()
    {
        try
        {
            if (_settings.AutoStart)
            {
                // 每次启动都重写：确保自启项带 --autostart，且指向当前 exe。
                AutoStart.SetEnabled(true);
            }
            else if (AutoStart.IsEnabled())
            {
                // 只在"注册表里有、设置里没有"时才删，避免每次启动都打一条"已关闭开机自启"。
                AutoStart.SetEnabled(false);
            }
        }
        catch (Exception ex)
        {
            Log.Warn("自启项对齐失败：" + ex.GetType().Name);
        }
    }

    // ── 托盘 ─────────────────────────────────────────────

    private void SetupTray()
    {
        try
        {
            _tray = new TrayIcon();

            // ⚠️ 必须订阅 MenuRequested 弹自己的菜单：没人订阅时 TrayIcon 会退回 Win32 兜底菜单，
            //    那个菜单里有「显示/隐藏悬浮球」—— YY 没有悬浮球。
            _tray.MenuRequested += () => Dispatcher.BeginInvoke(new Action(ShowTrayMenu));

            // 左键单击也弹同一个菜单：YY 没有窗口可开，点了没反应会让人以为程序没跑。
            _tray.Clicked += () => Dispatcher.BeginInvoke(new Action(ShowTrayMenu));

            // 兜底：万一走了 Win32 菜单的"退出"，也要能退。
            _tray.ExitRequested += () => Dispatcher.BeginInvoke(new Action(ExitApp));

            if (!_tray.Show(TrayTooltip))
            {
                Log.Warn("托盘图标添加失败（语音热键仍然可用）");
            }
        }
        catch (Exception ex)
        {
            Log.Warn("托盘初始化失败：" + ex.GetType().Name + "：" + ex.Message);
        }
    }

    /// <summary>
    /// 在光标处弹出托盘菜单。
    ///
    /// ── 为什么不用 Win32 TrackPopupMenu ────────────────
    /// TrayIcon 自带一个兜底菜单，但里面的项是别的形态的（悬浮球 / 设置窗），YY 都没有。
    /// WPF 的 ContextMenu 自己带弹出窗口，不需要宿主窗口，项也完全由我们决定。
    /// </summary>
    private void ShowTrayMenu()
    {
        _trayMenu ??= BuildTrayMenu();

        // 菜单打开时刷新一次「上次同步 / 可否撤销」（helper 只读状态，不加载词库）
        _ = RefreshDictStatusAsync();

        if (_speechToggle is not null)
        {
            _speechToggle.IsChecked = _settings.SpeechEnabled;
        }

        if (_autoStartToggle is not null)
        {
            _autoStartToggle.IsChecked = _settings.AutoStart;
        }

        if (_dictAutoToggle is not null)
        {
            _dictAutoToggle.IsChecked = _settings.SpeechAutoDictSync;
        }

        // ⚠️ 必须**延后一拍**再打开。
        // ContextMenu 是在处理"右键抬起"这条消息的过程中打开的；如果同步 IsOpen，
        // 同一次抬起会被弹出的窗口当成点击，落到光标下的那一项上 ——
        // 实测就撞到了「退出」：右键一次，进程直接没了。
        // 丢到 Background 优先级之后，这次鼠标抬起早已分发完，菜单才真正出现。
        Dispatcher.BeginInvoke(new Action(() =>
        {
            if (_trayMenu is null)
            {
                return;
            }

            _trayMenu.Placement = PlacementMode.MousePoint;
            _trayMenu.IsOpen = true;
        }), DispatcherPriority.Background);
    }

    private ContextMenu BuildTrayMenu()
    {
        var menu = new ContextMenu();

        // 顶部一行状态提示（不可点）：装完就知道怎么说话
        menu.Items.Add(new MenuItem
        {
            Header = "按住 " + _settings.SpeechHotKey + " 说话",
            IsEnabled = false,
            Icon = IconOf(MicGeometry),
        });

        menu.Items.Add(new Separator());

        _speechToggle = new MenuItem
        {
            Header = "语音输入",
            IsCheckable = true,
            IsChecked = _settings.SpeechEnabled,
            Icon = IconOf(MicGeometry),
        };

        _speechToggle.Click += (_, _) => ToggleSpeech();
        menu.Items.Add(_speechToggle);

        menu.Items.Add(new Separator());

        _dictSyncStatus = new MenuItem
        {
            Header = "语音词库：检查中…",
            IsEnabled = false,
        };
        menu.Items.Add(_dictSyncStatus);

        _dictSyncNow = NewMenuItem("立即同步语音词库", () => _ = MaybeSyncVoiceDictAsync(false));
        menu.Items.Add(_dictSyncNow);

        _dictUndo = NewMenuItem("撤销上次语音学习", () => _ = UndoVoiceDictAsync());
        _dictUndo.IsEnabled = false;
        menu.Items.Add(_dictUndo);

        _dictAutoToggle = new MenuItem
        {
            Header = "自动同步语音词库",
            IsCheckable = true,
            IsChecked = _settings.SpeechAutoDictSync,
        };
        _dictAutoToggle.Click += (_, _) => ToggleDictAutoSync();
        menu.Items.Add(_dictAutoToggle);

        _dictPendingItem = NewMenuItem("待确认新词", OpenPendingWords);
        _dictPendingItem.IsEnabled = false;
        menu.Items.Add(_dictPendingItem);

        menu.Items.Add(new Separator());

        _autoStartToggle = new MenuItem
        {
            Header = "开机自启",
            IsCheckable = true,
            IsChecked = _settings.AutoStart,
            Icon = IconOf(PowerGeometry),
        };

        _autoStartToggle.Click += (_, _) => ToggleAutoStart();
        menu.Items.Add(_autoStartToggle);

        menu.Items.Add(new Separator());
        menu.Items.Add(NewMenuItem("打开数据目录", OpenDataDir, FolderGeometry));
        menu.Items.Add(NewMenuItem("退出", ExitApp, ExitGeometry));

        return menu;
    }

    private static MenuItem NewMenuItem(string header, Action action, string? geometry = null)
    {
        var item = new MenuItem { Header = header };

        if (geometry is not null)
        {
            item.Icon = IconOf(geometry);
        }

        item.Click += (_, _) => action();
        return item;
    }

    // ── 菜单图标：内联矢量，不依赖图片资源（20×20 坐标系，按 16px 渲染）──

    private const string MicGeometry =
        "M8 2 C6.9 2 6 2.9 6 4 L6 8 C6 10.2 7.8 12 10 12 C12.2 12 14 10.2 14 8 L14 4 C14 2.9 13.1 2 12 2 Z "
        + "M4 8 C4 11.3 6.7 14 10 14 C13.3 14 16 11.3 16 8 M10 14 L10 17 M7 17 L13 17";

    private const string PowerGeometry =
        "M10 3 L10 9 M5.5 6 C3.6 7.4 2.5 9.5 2.5 11.8 C2.5 15.8 5.9 19 10 19 C14.1 19 17.5 15.8 17.5 11.8 "
        + "C17.5 9.5 16.4 7.4 14.5 6";

    private const string FolderGeometry = "M2 5 L8 5 L10 7 L18 7 L18 16 L2 16 Z";

    private const string ExitGeometry = "M7 4 L3 4 L3 16 L7 16 M11 6 L15 10 L11 14 M15 10 L6 10";

    private static UIElement IconOf(string geometry) => new System.Windows.Shapes.Path
    {
        Data = Geometry.Parse(geometry),
        Stroke = new SolidColorBrush(Color.FromRgb(0x40, 0x40, 0x40)),
        StrokeThickness = 1.4,
        StrokeStartLineCap = PenLineCap.Round,
        StrokeEndLineCap = PenLineCap.Round,
        Width = 16,
        Height = 16,
        Stretch = Stretch.Uniform,
    };

    /// <summary>托盘菜单切开机自启：注册表与 settings.json 一起改（App 每次启动会按设置对齐注册表）。</summary>
    private void ToggleAutoStart()
    {
        var want = !_settings.AutoStart;

        if (!AutoStart.SetEnabled(want, Environment.ProcessPath))
        {
            Log.Warn("写自启项失败");
            return;
        }

        _settings.AutoStart = want;

        if (!YySettingsStore.Save(_settings))
        {
            Log.Warn("自启已改注册表，但设置保存失败（下次启动会被对齐回去）");
        }

        Log.Info("开机自启已" + (want ? "开启" : "关闭") + "（托盘菜单）");

        if (_autoStartToggle is not null)
        {
            _autoStartToggle.IsChecked = want;
        }
    }

    /// <summary>托盘菜单切语音开关：改设置 → 存盘 → 重建 SpeechInput（热键要跟着注册/注销）。</summary>
    private void ToggleSpeech()
    {
        _settings.SpeechEnabled = !_settings.SpeechEnabled;

        if (!YySettingsStore.Save(_settings))
        {
            Log.Warn("设置保存失败（SpeechEnabled=" + _settings.SpeechEnabled + "）");
        }

        Log.Info("语音输入已" + (_settings.SpeechEnabled ? "开启" : "关闭") + "（托盘菜单）");

        SetupSpeech();

        if (_speechToggle is not null)
        {
            _speechToggle.IsChecked = _settings.SpeechEnabled;
        }
    }

    private void OpenDataDir()
    {
        try
        {
            Directory.CreateDirectory(YyPaths.RootDir);

            Process.Start(new ProcessStartInfo("explorer.exe", "\"" + YyPaths.RootDir + "\"")
            {
                UseShellExecute = true,
            });
        }
        catch (Exception ex)
        {
            Log.Warn("打开数据目录失败：" + ex.GetType().Name + "：" + ex.Message);
        }
    }

    // ── 语音 ─────────────────────────────────────────────

    /// <summary>
    /// 接线语音模块。可重复调用：托盘菜单切开关时先拆掉旧的再重建
    /// （热键 / 钩子 / 本地识别器都跟着换）。
    /// </summary>
    private void SetupSpeech()
    {
        TeardownSpeech();

        if (!_settings.SpeechEnabled)
        {
            Log.Info("语音输入已关闭（settings.json 里 SpeechEnabled=false）");
            return;
        }

        // 浮层默认开；settings.json 里 SpeechOverlay=false 可以关掉（纯后台形态）。
        if (_settings.SpeechOverlay)
        {
            _overlay ??= new SpeechOverlay();
            _speechUi = new OverlaySpeechUi(_overlay, Dispatcher);
        }
        else
        {
            // 极简形态：没有浮层，但注入失败时用托盘气泡把文本给用户（瞬时、不落日志）
            _speechUi = new TraySpeechUi(_tray, Dispatcher);
        }

        // 本地流式：off = 完全不用；否则后台预热（模型加载要 2 秒级，不能挡录音）。
        IStreamingAsr localAsr;

        if (string.Equals(_settings.SpeechLocalAsr, "off", StringComparison.OrdinalIgnoreCase))
        {
            localAsr = NullStreamingAsr.Instance;
            _localSherpa = null;
        }
        else
        {
            // 从 MoIME 个人词库生成热词表。没有热词时 Build 返回 null，
            // 识别器保持原来的 greedy_search；有热词则用 modified_beam_search。
            var hotwords = HotwordList.Build();
            var sherpa = new SherpaStreamingAsr(hotwords);
            _localSherpa = sherpa;
            _ = sherpa.WarmUpAsync();
            localAsr = sherpa;
            Log.Info("语音热词：" + (hotwords is null
                ? "无（greedy_search）"
                : "已加载 " + hotwords));
        }

        var speech = new SpeechInput(
            _settings,
            localAsr,
            _speechUi,
            Dispatcher,
            () => YySecretStore.Load().FirstKey());

        speech.Status += status => Log.Info("语音：" + status);
        _speech = speech;

        if (!speech.Register())
        {
            // 热键被占用是常见情况（中文输入法尤其爱抢 Ctrl+Alt+Space）：
            // 不是致命错误，只是没有入口 —— 只能记日志，让用户去改 settings.json 的 SpeechHotKey。
            Log.Warn("语音输入热键注册失败：" + _settings.SpeechHotKey
                     + "（被其它程序占用，可改 settings.json 的 SpeechHotKey）");
            return;
        }

        Log.Info("语音输入已就绪：" + _settings.SpeechHotKey);
    }

    private void TeardownSpeech()
    {
        if (_speech is null)
        {
            return;
        }

        try
        {
            // SpeechInput.Dispose 会一并释放它持有的热键 / 钩子 / 采集 / 本地识别器。
            _speech.Dispose();
        }
        catch (Exception ex)
        {
            Log.Warn("释放语音模块失败：" + ex.GetType().Name);
        }

        _speech = null;
        _localSherpa = null;
    }

    /// <summary>启动自检：本地模型与云端 Key 是否就位。**只记有无，绝不记 Key 原文**。</summary>
    private void LogStartupState()
    {
        var modelDir = ModelLocator.Find();

        Log.Info("语音：本地流式识别=" + _settings.SpeechLocalAsr
                 + "，模型=" + (modelDir is { } dir
                     ? "已就位（" + dir + "），后台加载中"
                     : "未安装（" + YyPaths.ModelsDir + "，仅云端）"));

        // 连 MaskKey 都不用 —— 它会露出 Key 的前 6 位。
        var hasKey = YySecretStore.Load().FirstKey() is { Length: > 0 };

        Log.Info("语音：云端 Key " + (hasKey ? "已配置" : "未配置（云端识别不可用，会退回本地）"));

        Log.Info("语音：浮层=" + (_settings.SpeechOverlay ? "开" : "关")
                 + "，热键=" + _settings.SpeechHotKey
                 + "，自启=" + (_settings.AutoStart ? "开" : "关"));
    }

    private void ShowStartupHint()
    {
        if (_tray is null || _speech is null || !_speech.IsAvailable)
        {
            return;
        }

        _tray.ShowBalloon(TrayTooltip,
            "按住 " + _settings.SpeechHotKey + " 说话，松开后识别结果写入当前输入框。");
    }

    // ── 语音词库同步 ─────────────────────────────────────
    //
    // 五件事：定时检查（新短语才跑）、托盘立即同步、托盘显示上次结果、
    // 撤销上一次、同步后把新词库重新生成热词表喂给本地识别。
    // 真正的词库合并/锁/原子写在 mo_dict_sync.exe（见 src/userdict/store.cpp）。

    private void StartDictSync()
    {
        _dictSyncTimer ??= new DispatcherTimer(DispatcherPriority.Background, Dispatcher)
        {
            Interval = TimeSpan.FromMinutes(5),
        };
        _dictSyncTimer.Tick -= OnDictSyncTick;
        _dictSyncTimer.Tick += OnDictSyncTick;
        _dictSyncTimer.Start();

        if (_dictSyncNow is not null)
        {
            _dictSyncNow.IsEnabled = VoiceDictSync.FindHelper() is not null;
        }

        _ = RefreshDictStatusAsync();
        _ = MaybeSyncVoiceDictAsync(automatic: true);
    }

    private void OnDictSyncTick(object? sender, EventArgs e)
    {
        // 打字新学 / 手工 --add 改的是 user.mo，不一定伴随新的 phrases；
        // 每 5 分钟顺手检查热词表是否落后，追上后下一次说话就不用临场重载模型。
        RefreshHotwordsIfStale();
        _ = MaybeSyncVoiceDictAsync(automatic: true);
    }

    private void RefreshHotwordsIfStale()
    {
        if (!HotwordList.IsStale()) return;
        RefreshVoiceHotwords();
    }

    /// <summary>
    /// 同步一次语音短语到个人词库。automatic=true 时先看 NeedsSync（新短语是否比
    /// 状态文件新），避免每 5 分钟白起一次进程、白加载 40 万词库。
    /// </summary>
    private async Task MaybeSyncVoiceDictAsync(bool automatic)
    {
        if (_dictSyncRunning) return;
        if (automatic && !_settings.SpeechAutoDictSync) return;
        if (automatic && !VoiceDictSync.NeedsSync()) return;

        _dictSyncRunning = true;
        try
        {
            var r = await VoiceDictSync.SyncAsync();
            if (!r.Ok)
            {
                Log.Warn("语音词库同步失败：" + (r.Error ?? "未知错误"));
                if (!automatic)
                {
                    _tray?.ShowBalloon("语音词库同步失败", r.Error ?? "未知错误", warning: true);
                }
                return;
            }

            Log.Info("语音词库同步：短语 " + r.Phrases + "，新增 " + r.Added + "，加权 "
                     + r.Updated + "，跳过 " + r.Skipped + (automatic ? "（自动）" : "（手动）"));

            if (r.Changed)
            {
                RefreshVoiceHotwords();
                if (!automatic)
                {
                    _tray?.ShowBalloon("语音词库已同步",
                        "新增 " + r.Added + " 个词，加权 " + r.Updated + " 个；重复同步不会重复加权。");
                }
            }
            await RefreshDictStatusAsync();
        }
        catch (Exception ex)
        {
            Log.Warn("语音词库同步异常：" + ex.GetType().Name + "：" + ex.Message);
        }
        finally
        {
            _dictSyncRunning = false;
        }
    }

    private async Task UndoVoiceDictAsync()
    {
        if (_dictSyncRunning) return;
        _dictSyncRunning = true;
        try
        {
            var r = await VoiceDictSync.UndoAsync();
            if (!r.Ok)
            {
                Log.Warn("撤销语音词库失败：" + (r.Error ?? "未知错误"));
                _tray?.ShowBalloon("撤销失败", r.Error ?? "没有可撤销的同步", warning: true);
                return;
            }

            Log.Info("已撤销上一次语音词库同步");
            RefreshVoiceHotwords();
            await RefreshDictStatusAsync();
            _tray?.ShowBalloon("已撤销", "user.mo 已恢复到上一次语音同步前的状态。");
        }
        catch (Exception ex)
        {
            Log.Warn("撤销语音词库异常：" + ex.GetType().Name + "：" + ex.Message);
        }
        finally
        {
            _dictSyncRunning = false;
        }
    }

    /// <summary>词库变化后重新生成热词表，并告诉本地识别器下一轮换新热词。</summary>
    private void RefreshVoiceHotwords()
    {
        var hotwords = HotwordList.Build();
        if (_localSherpa is not null)
        {
            _localSherpa.SetHotwords(hotwords);

            // 空闲时立刻在后台重建 recognizer；如果正在说话，等下一轮
            // 开始前 RefreshConfiguration 再换，避免打断当前识别。
            if (_localSherpa.IsReadyAndIdle)
            {
                _localSherpa.RefreshConfiguration();
                _ = _localSherpa.WarmUpAsync();
            }
        }
        Log.Info("语音热词已刷新：" + (hotwords is null ? "无（greedy_search）" : hotwords));
    }

    private async Task RefreshDictStatusAsync()
    {
        var st = await VoiceDictSync.StatusAsync();
        var pending = VoiceDictSync.PendingCount();
        _ = Dispatcher.BeginInvoke(new Action(() =>
        {
            if (_dictSyncStatus is null) return;

            if (_dictPendingItem is not null)
            {
                _dictPendingItem.IsEnabled = pending > 0;
                _dictPendingItem.Header = pending > 0 ? "待确认新词 " + pending + " 个" : "待确认新词（无）";
            }

            if (!st.Ok)
            {
                _dictSyncStatus.Header = "语音词库：同步工具不可用";
                if (_dictUndo is not null) _dictUndo.IsEnabled = false;
                return;
            }

            if (string.IsNullOrEmpty(st.LastSync))
            {
                _dictSyncStatus.Header = "语音词库：尚未同步";
            }
            else
            {
                var when = st.LastSync.Length >= 16
                    ? st.LastSync[..16].Replace('T', ' ')
                    : st.LastSync;
                _dictSyncStatus.Header = "语音词库：" + when + " · " + CompactResult(st.LastResult);
            }
            if (_dictUndo is not null) _dictUndo.IsEnabled = st.Undo;
            if (_dictSyncNow is not null) _dictSyncNow.IsEnabled = VoiceDictSync.FindHelper() is not null;
        }));
    }

    private void ToggleDictAutoSync()
    {
        _settings.SpeechAutoDictSync = !_settings.SpeechAutoDictSync;
        if (!YySettingsStore.Save(_settings))
        {
            Log.Warn("设置保存失败（SpeechAutoDictSync=" + _settings.SpeechAutoDictSync + "）");
        }

        if (_dictAutoToggle is not null)
        {
            _dictAutoToggle.IsChecked = _settings.SpeechAutoDictSync;
        }

        Log.Info("自动同步语音词库已" + (_settings.SpeechAutoDictSync ? "开启" : "关闭")
                 + "（托盘菜单；手动同步仍可用）");

        if (_settings.SpeechAutoDictSync)
        {
            _ = MaybeSyncVoiceDictAsync(automatic: true);
        }
    }

    private void OpenPendingWords()
    {
        var path = VoiceDictSync.PendingPath;
        if (!File.Exists(path))
        {
            _tray?.ShowBalloon("待确认新词", "当前没有待确认的新词。");
            return;
        }
        try
        {
            Process.Start(new ProcessStartInfo(path) { UseShellExecute = true });
        }
        catch (Exception ex)
        {
            Log.Warn("打开待确认新词失败：" + ex.GetType().Name + "：" + ex.Message);
            _tray?.ShowBalloon("打开失败", "待确认新词：" + path, warning: true);
        }
    }

    private static string CompactResult(string result)
    {
        if (string.IsNullOrEmpty(result)) return "已同步";
        var add = "0";
        var upd = "0";
        foreach (var part in result.Split(',', StringSplitOptions.RemoveEmptyEntries))
        {
            var kv = part.Split('=', 2);
            if (kv.Length != 2) continue;
            if (kv[0] == "add") add = kv[1];
            else if (kv[0] == "update") upd = kv[1];
        }
        return "新增 " + add + " / 加权 " + upd;
    }

    // ── 转发 / 退出 ──────────────────────────────────────

    /// <summary>
    /// 第二个实例转发过来的命令行。YY 没有窗口可弹，
    /// 只能靠气泡告诉用户"已经在跑了"（否则双击 exe 什么反应都没有）。
    /// </summary>
    private void HandleForwardedArgs(string[] args)
    {
        Log.Info("收到第二个实例转发的命令行：" + (args.Length == 0 ? "（无参数）" : string.Join(" ", args)));

        if (args.Any(a => a.Equals("--autostart", StringComparison.OrdinalIgnoreCase)))
        {
            return;
        }

        _tray?.ShowBalloon(TrayTooltip, "已经在运行（托盘图标在右下角）。");
    }

    private void ExitApp()
    {
        Log.Info("YY 退出（托盘菜单）");

        Cleanup();
        Shutdown();
    }

    /// <summary>释放语音 / 托盘 / 浮层 / 单实例。幂等：托盘菜单与 OnExit 都会走一遍。</summary>
    private void Cleanup()
    {
        if (_dictSyncTimer is not null)
        {
            _dictSyncTimer.Stop();
            _dictSyncTimer = null;
        }

        TeardownSpeech();

        if (_tray is not null)
        {
            try
            {
                _tray.Dispose();
            }
            catch (Exception ex)
            {
                Log.Warn("释放托盘失败：" + ex.GetType().Name);
            }

            _tray = null;
        }

        if (_overlay is not null)
        {
            try
            {
                _overlay.Close();
            }
            catch (Exception ex)
            {
                Log.Warn("关闭浮层失败：" + ex.GetType().Name);
            }

            _overlay = null;
        }

        try
        {
            SingleInstance.Shutdown();
        }
        catch (Exception ex)
        {
            Log.Warn("释放单实例失败：" + ex.GetType().Name);
        }
    }
}
