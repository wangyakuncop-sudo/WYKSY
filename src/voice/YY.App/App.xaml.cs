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

        // ⑩ 自检：本地模型是否就位、云端 Key 是否已配置（只记有无，绝不记原文）。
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

        if (_speechToggle is not null)
        {
            _speechToggle.IsChecked = _settings.SpeechEnabled;
        }

        if (_autoStartToggle is not null)
        {
            _autoStartToggle.IsChecked = _settings.AutoStart;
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
        }
        else
        {
            var sherpa = new SherpaStreamingAsr();
            _ = sherpa.WarmUpAsync();
            localAsr = sherpa;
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
