using System.IO.Pipes;
using System.Text;
using System.Text.Json;
using YY.Core.Diagnostics;

namespace YY.Interop;

/// <summary>
/// 单实例：第二个实例把命令行转发给已经在跑的那个，然后自己退出。
///
/// ── 为什么必须做 ────────────────────────────────────────
/// 两个实例会各自持有一份 SettingsStore / ChatRunner / 设置窗 ViewModel：
///   · 两个设置窗各改各的，关窗时「后关的覆盖先关的」—— 经典丢配置；
///   · 两个实例同时对同一条会话落盘，后写覆盖先写，聊出来的内容会错乱；
///   · 全局热键 Alt+Q 第二次注册失败，日志里会降级成 Ctrl+Alt+Q。
/// 实测：连着启动三次，日志里出现三条「YY 启动」，热键被降级。
///
/// ── 为什么用命名管道而不是 WM_COPYDATA ──────────────────
/// WM_COPYDATA 需要一个隐藏窗口来接收，而本应用的主窗口是临时的
/// （悬浮球是裸 HWND，主界面/结果窗随时会关）。管道不依赖任何窗口，
/// 而且能直接把命令行当作 UTF-8 字符串传过来，不用自己封结构体。
///
/// ── 顺序约束 ─────────────────────────────────────────
/// 必须在**建任何窗口之前**判定。否则第二个实例已经把球窗画出来了再退出，
/// 屏幕上会闪一下。
/// </summary>
public static class SingleInstance
{
    private const string MutexName = @"Local\YY.SingleInstance.v1";

    private const string PipeName = "YY.SingleInstance.v1";

    private static Mutex? _mutex;
    private static CancellationTokenSource? _cts;

    /// <summary>
    /// 尝试成为唯一实例。false 表示已有别的实例在跑（调用方应转发参数后退出）。
    /// </summary>
    public static bool TryBecomePrimary()
    {
        try
        {
            _mutex = new Mutex(initiallyOwned: true, MutexName, out var createdNew);

            if (createdNew)
            {
                return true;
            }

            _mutex.Dispose();
            _mutex = null;
            return false;
        }
        catch (AbandonedMutexException)
        {
            // 上个实例被强杀，Mutex 还挂着。这里接管即可，不算冲突。
            Log.Warn("上一个实例没有正常退出（Mutex 被遗弃），本次直接接管");
            return true;
        }
        catch (Exception ex)
        {
            // 拿不到 Mutex 也不该让程序开不起来 —— 宁可多开一个，也不要打不开
            Log.Warn("单实例检测失败（按首个实例继续）：" + ex.GetType().Name);
            return true;
        }
    }

    /// <summary>
    /// 把本次命令行转发给已在运行的实例。成功返回 true。
    /// </summary>
    public static bool Forward(string[] args)
    {
        var payload = Encoding.UTF8.GetBytes(JsonSerializer.Serialize(args));

        // 首个实例的管道服务线程可能刚起来，重试几次比一次超时稳
        for (var attempt = 0; attempt < 6; attempt++)
        {
            try
            {
                using var client = new NamedPipeClientStream(".", PipeName, PipeDirection.Out, PipeOptions.None);

                client.Connect(400);
                client.Write(payload, 0, payload.Length);
                client.Flush();

                return true;
            }
            catch (TimeoutException)
            {
                Thread.Sleep(180);
            }
            catch (Exception ex)
            {
                Log.Warn("参数转发失败：" + ex.GetType().Name + "：" + ex.Message);
                return false;
            }
        }

        return false;
    }

    /// <summary>
    /// 启动管道服务线程，接收后来实例转发的命令行。
    /// 回调在**后台线程**上触发，调用方自己 Dispatcher 回主线程。
    /// </summary>
    public static void Listen(Action<string[]> onArgs)
    {
        _cts = new CancellationTokenSource();
        var token = _cts.Token;

        var thread = new Thread(() =>
        {
            while (!token.IsCancellationRequested)
            {
                try
                {
                    // 每次连接用一个新的管道实例；用完释放，循环再建
                    using var server = new NamedPipeServerStream(
                        PipeName,
                        PipeDirection.In,
                        1,
                        PipeTransmissionMode.Byte,
                        PipeOptions.None);

                    server.WaitForConnection();

                    using var reader = new StreamReader(server, Encoding.UTF8);
                    var json = reader.ReadToEnd();

                    if (string.IsNullOrWhiteSpace(json))
                    {
                        continue;
                    }

                    var args = JsonSerializer.Deserialize<string[]>(json) ?? Array.Empty<string>();
                    onArgs(args);
                }
                catch (Exception ex)
                {
                    if (token.IsCancellationRequested)
                    {
                        return;
                    }

                    Log.Warn("单实例管道异常：" + ex.GetType().Name);

                    // 避免异常时把 CPU 打满
                    Thread.Sleep(250);
                }
            }
        })
        {
            IsBackground = true,
            Name = "YY.SingleInstance",
        };

        thread.Start();
    }

    /// <summary>退出时调用：停掉服务线程并释放 Mutex。</summary>
    public static void Shutdown()
    {
        try
        {
            _cts?.Cancel();
            _cts?.Dispose();
            _cts = null;
        }
        catch
        {
            // 退出路径上的异常没有意义
        }

        try
        {
            _mutex?.ReleaseMutex();
        }
        catch
        {
            // 没持有就释放会抛，忽略
        }

        _mutex?.Dispose();
        _mutex = null;
    }
}
