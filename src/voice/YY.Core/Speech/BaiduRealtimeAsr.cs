using System.Net.WebSockets;
using System.Text;

namespace YY.Core.Speech;

/// <summary>
/// 百度实时语音识别（大模型版）的 WebSocket 客户端。
///
/// ── 为什么自己写而不是找库 ──────────────────────
/// 只需要「连上 → 发 START → 推二进制帧 → 收 JSON → FINISH/CANCEL」这几步，
/// BCL 的 <see cref="ClientWebSocket"/> 已经够用；引第三方库反而多一层依赖和一层排查面。
///
/// ── 三条硬约束（都是踩过的类型）──────────────────
/// ① **每帧 20–200 ms**：太短请求爆炸，太长服务端会按它的节奏切，延迟变差。
/// ② **发送必须串行**：ClientWebSocket 不允许并发 SendAsync，多线程同时发会抛异常。
/// ③ **收到在途结果要按会话过滤**：CANCEL 之后服务端仍可能推来已排队的 FIN_TEXT，
///    调用方若不校验 sn，就会把上一条的话插到这一条里。
///
/// ── 保留说明 ──
/// 账号未开通百度实时语音时服务端回 -3004，宿主暂未调用这条链路；按需求保留备用。
/// </summary>
public sealed class BaiduRealtimeAsr : IAsyncDisposable
{
    private const int ReceiveBufferSize = 8192;

    private readonly ClientWebSocket _ws = new();
    private readonly SemaphoreSlim _sendLock = new(1, 1);
    private readonly int _sampleRate;

    private bool _disposed;

    public BaiduRealtimeAsr(string sn, int sampleRate = AsrProtocol.DefaultSampleRate)
    {
        Sn = string.IsNullOrWhiteSpace(sn) ? Guid.NewGuid().ToString("N") : sn;
        _sampleRate = sampleRate;
    }

    /// <summary>本次会话标识。服务端回包里的 sn 会带后缀，用它判断消息是否属于本次会话。</summary>
    public string Sn { get; }

    /// <summary>每收到一条中间/最终结果就触发一次（在线程池线程上）。</summary>
    public event Action<AsrEvent>? Message;

    /// <summary>连接关闭时触发一次。</summary>
    public event Action<AsrEvent>? Closed;

    public WebSocketState State => _ws.State;

    /// <summary>
    /// 鉴权方式。文档正文明说两种（Bearer / access_token），
    /// 但它的 Python demo 注释里又出现 "client_id=<API_KEY>"，
    /// 这里把几种变体都保留下来，便于现场定位 -3004 到底是「没开通」还是「传法不对」。
    /// </summary>
    public enum Auth
    {
        /// <summary>Authorization: Bearer {key}（文档正文写法）。</summary>
        Bearer,

        /// <summary>Bearer + URL 上的 client_id（demo 注释写法）。</summary>
        BearerWithClientId,

        /// <summary>Authorization: {key}（不带 Bearer 前缀）。</summary>
        Raw,

        /// <summary>URL 上带 access_token={key}（旧版换取式凭据）。</summary>
        AccessToken,
    }

    /// <summary>建立连接并发送 START 帧。失败会抛异常，调用方负责降级。</summary>
    public async Task ConnectAsync(string apiKey, CancellationToken ct = default) =>
        await ConnectAsync(apiKey, Auth.Bearer, ct).ConfigureAwait(false);

    public async Task ConnectAsync(string apiKey, Auth mode, CancellationToken ct = default)
    {
        if (string.IsNullOrWhiteSpace(apiKey))
        {
            throw new ArgumentException("语音识别需要 API Key", nameof(apiKey));
        }

        var url = mode switch
        {
            Auth.BearerWithClientId => AsrProtocol.BuildUrl(Sn, apiKey),
            Auth.AccessToken => AsrProtocol.BuildUrl(Sn) + "&access_token=" + Uri.EscapeDataString(apiKey),
            _ => AsrProtocol.BuildUrl(Sn),
        };

        if (mode is Auth.Bearer or Auth.BearerWithClientId)
        {
            _ws.Options.SetRequestHeader("Authorization", "Bearer " + apiKey);
        }
        else if (mode is Auth.Raw)
        {
            _ws.Options.SetRequestHeader("Authorization", apiKey);
        }

        _ws.Options.KeepAliveInterval = TimeSpan.FromSeconds(20);

        await _ws.ConnectAsync(new Uri(url), ct).ConfigureAwait(false);
        await SendTextAsync(AsrProtocol.StartFrame(_sampleRate), ct).ConfigureAwait(false);
    }

    /// <summary>发送一帧 PCM（16 bit 单声道小端）。</summary>
    public async Task SendPcmAsync(ReadOnlyMemory<byte> pcm, CancellationToken ct = default)
    {
        if (pcm.Length == 0)
        {
            return;
        }

        await _sendLock.WaitAsync(ct).ConfigureAwait(false);

        try
        {
            await _ws.SendAsync(pcm, WebSocketMessageType.Binary, true, ct).ConfigureAwait(false);
        }
        finally
        {
            _sendLock.Release();
        }
    }

    public Task FinishAsync(CancellationToken ct = default) =>
        SendTextAsync(AsrProtocol.FinishFrame, ct);

    /// <summary>立即取消本次识别（不等结果）。</summary>
    public Task CancelAsync(CancellationToken ct = default) =>
        SendTextAsync(AsrProtocol.CancelFrame, ct);

    /// <summary>
    /// 收包循环：直到服务端关闭或取消。**不要**在 UI 线程上 await 它。
    /// </summary>
    public async Task ReceiveLoopAsync(CancellationToken ct = default)
    {
        var buffer = new byte[ReceiveBufferSize];
        using var assembled = new MemoryStream();

        try
        {
            while (_ws.State == WebSocketState.Open && !ct.IsCancellationRequested)
            {
                var result = await _ws.ReceiveAsync(buffer, ct).ConfigureAwait(false);

                if (result.MessageType == WebSocketMessageType.Close)
                {
                    break;
                }

                assembled.Write(buffer, 0, result.Count);

                if (!result.EndOfMessage)
                {
                    continue;
                }

                var json = Encoding.UTF8.GetString(assembled.GetBuffer(), 0, (int)assembled.Length);
                assembled.SetLength(0);

                var evt = AsrProtocol.Parse(json);

                if (evt is not null)
                {
                    Message?.Invoke(evt);
                }
            }
        }
        catch (OperationCanceledException)
        {
            // 正常取消
        }
        catch (WebSocketException ex)
        {
            YY.Core.Diagnostics.Log.Warn("语音识别连接中断：" + ex.Message);
        }
        finally
        {
            Closed?.Invoke(new AsrEvent(AsrEventKind.Closed));
        }
    }

    /// <summary>优雅关闭（先 FINISH 由调用方决定，这里只关 socket）。</summary>
    public async Task CloseAsync(CancellationToken ct = default)
    {
        if (_ws.State is WebSocketState.Open or WebSocketState.CloseReceived)
        {
            try
            {
                await _ws.CloseAsync(WebSocketCloseStatus.NormalClosure, "done", ct).ConfigureAwait(false);
            }
            catch (WebSocketException)
            {
                // 对端已断开时关闭会抛，忽略
            }
        }
    }

    public async ValueTask DisposeAsync()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;

        try
        {
            await CloseAsync().ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            YY.Core.Diagnostics.Log.Warn("语音识别关闭异常：" + ex.GetType().Name);
        }

        _ws.Dispose();
        _sendLock.Dispose();
    }

    private async Task SendTextAsync(string text, CancellationToken ct)
    {
        if (_ws.State != WebSocketState.Open)
        {
            throw new InvalidOperationException("语音识别连接未就绪");
        }

        var bytes = Encoding.UTF8.GetBytes(text);

        await _sendLock.WaitAsync(ct).ConfigureAwait(false);

        try
        {
            await _ws.SendAsync(bytes, WebSocketMessageType.Text, true, ct).ConfigureAwait(false);
        }
        finally
        {
            _sendLock.Release();
        }
    }
}
