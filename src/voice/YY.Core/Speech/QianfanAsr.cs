using System.Net.Http;
using System.Net.Http.Headers;
using System.Text.Json;

namespace YY.Core.Speech;

/// <summary>
/// 千帆「语音识别」接口（<c>POST /v2/app/instance/vop_asr</c>）。
///
/// ── 这条才是能用现有 Key 调通的那一条 ────────────────
/// 千帆文档里有两个语音识别：
/// ① <c>aip.baidubce.com</c> 的实时/一句话识别（语音技术产品，需要单独开通服务，
///    否则回 -3004 —— 实测两台账号都卡在这里）；
/// ② <c>qianfan.baidubce.com/v2/app/instance/vop_asr</c>（应用实例接口，
///    **只要是大模型 Key 就能调**，一次上传整段音频，同步返回文本，自带标点）。
/// 我们走 ②：不需要控制台开通任何服务，不需要 Secret Key。
///
/// ── 实测要点（2026-12-01）──────────────────────
/// · 鉴权：<c>Authorization: Bearer &lt;API Key&gt;</c>；
/// · 表单：multipart，必填 <c>app_id</c> 与 <c>file</c>；
/// · <c>file</c> 必须是**裸 PCM**（不带 WAV 头）。传 WAV 会被拒：
///   "文件必须为amr格式"（其实是在说"不是我要的裸流"）；
/// · <c>app_id</c> 用 /v2/apps 里任意一个应用 id 都能工作。
/// </summary>
public sealed class QianfanAsr : IDisposable
{
    private const string Host = "https://qianfan.baidubce.com";
    private const string AsrPath = "/v2/app/instance/vop_asr";
    private const string AppsPath = "/v2/apps";

    /// <summary>
    /// 进程级共享的连接池。
    ///
    /// ── 2026-12-02：从「每次识别新建 HttpClient」改成共享 ──────────
    /// 原来是 <c>new QianfanAsr(key)</c> 每句新建一个 HttpClient，
    /// 于是**每说一句都要重付一遍 DNS + TCP + TLS 握手**。
    /// 实测同一进程内连续请求 <c>qianfan.baidubce.com</c>：
    /// 首个请求 **102 ms**，复用连接后 **24 ms** —— 每句白扔约 78 ms，
    /// 在「松手后约 970 ms 才出字」里占比不小。
    ///
    /// 这也是 YY 的做法：进程内共享一个连接池，而不是每次请求新建一个。
    ///
    /// **注意：不能给共享实例设 DefaultRequestHeaders.Authorization。**
    /// 连接池是共用的、Key 是每个实例各自的（密钥池会换 Key），
    /// 请求头必须逐请求带，否则会串用别人的 Key。
    /// </summary>
    private static readonly HttpClient Shared = CreateShared();

    private readonly string _apiKey;
    private readonly TimeSpan _timeout;

    private static HttpClient CreateShared()
    {
        var handler = new SocketsHttpHandler
        {
            // 连接最长复用 5 分钟：DNS 变了能自己换，避免拿着死连接重试。
            PooledConnectionLifetime = TimeSpan.FromMinutes(5),
            ConnectTimeout = TimeSpan.FromSeconds(10),
            MaxConnectionsPerServer = 4,
        };

        // 超时交给每次请求的 CTS（见 WithTimeoutAsync）。
        // 共享实例只能有一个 Timeout，而调用方需要能各自指定超时。
        return new HttpClient(handler) { Timeout = Timeout.InfiniteTimeSpan };
    }

    public QianfanAsr(string apiKey, TimeSpan? timeout = null)
    {
        if (string.IsNullOrWhiteSpace(apiKey))
        {
            throw new ArgumentException("需要千帆 API Key", nameof(apiKey));
        }

        _apiKey = apiKey;
        _timeout = timeout ?? TimeSpan.FromSeconds(30);
    }

    private HttpRequestMessage NewRequest(HttpMethod method, string path)
    {
        var request = new HttpRequestMessage(method, Host + path);
        request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", _apiKey);
        return request;
    }

    /// <summary>按本实例的超时执行一次请求；要能区分「调用方取消」和「我们自己超时」。</summary>
    private async Task<TOut> WithTimeoutAsync<TOut>(
        Func<CancellationToken, Task<TOut>> body,
        CancellationToken ct)
    {
        using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        cts.CancelAfter(_timeout);

        try
        {
            return await body(cts.Token).ConfigureAwait(false);
        }
        catch (OperationCanceledException) when (!ct.IsCancellationRequested)
        {
            throw new TimeoutException("千帆语音识别超时（" + (int)_timeout.TotalSeconds + " 秒）");
        }
    }

    /// <summary>列出账号下可用的应用（拿 app_id 用）。</summary>
    public async Task<IReadOnlyList<(string Id, string Name)>> ListAppsAsync(CancellationToken ct = default)
    {
        var json = await WithTimeoutAsync(
            async token =>
            {
                using var request = NewRequest(HttpMethod.Get, AppsPath);
                using var response = await Shared.SendAsync(request, token).ConfigureAwait(false);
                return await response.Content.ReadAsStringAsync(token).ConfigureAwait(false);
            },
            ct).ConfigureAwait(false);

        using var doc = ParseJson(json);
        var list = new List<(string, string)>();

        if (doc.RootElement.TryGetProperty("data", out var data) && data.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in data.EnumerateArray())
            {
                var id = item.TryGetProperty("id", out var idNode) ? Str(idNode) : "";
                var name = item.TryGetProperty("name", out var nameNode) ? Str(nameNode) : "";

                if (id.Length > 0)
                {
                    list.Add((id, name));
                }
            }
        }

        return list;
    }

    /// <summary>
    /// 识别一段 **16 kHz / 16 bit / 单声道裸 PCM**（不带 WAV 头）。
    /// 失败抛异常，由调用方降级到本地引擎。
    /// </summary>
    public async Task<string> TranscribeAsync(string appId, byte[] pcm, CancellationToken ct = default)
    {
        if (string.IsNullOrWhiteSpace(appId))
        {
            throw new ArgumentException("缺少 app_id", nameof(appId));
        }

        if (pcm is null || pcm.Length == 0)
        {
            return string.Empty;
        }

        var body = await WithTimeoutAsync(
            async token =>
            {
                using var form = new MultipartFormDataContent();
                var file = new ByteArrayContent(pcm);
                file.Headers.ContentType = new MediaTypeHeaderValue("application/octet-stream");

                // 文件名后缀给 .pcm：服务端看起来会参考名字判断"这是不是裸流"
                form.Add(file, "file", "speech.pcm");
                form.Add(new StringContent(appId), "app_id");
                form.Add(new StringContent(string.Empty), "agent_code");

                using var request = NewRequest(HttpMethod.Post, AsrPath);
                request.Content = form;

                using var response = await Shared.SendAsync(request, token).ConfigureAwait(false);
                return await response.Content.ReadAsStringAsync(token).ConfigureAwait(false);
            },
            ct).ConfigureAwait(false);

        using var doc = ParseJson(body);
        var root = doc.RootElement;

        // ⚠️ `code` 可能是**数字**（错误码）也可能是字符串（"success"）。
        // 直接 GetString() 会在数字上抛 "The requested operation requires an element of type 'String'"，
        // 把真正的错误信息整个盖掉（实测 Key 无效时就是这样）。
        var code = root.TryGetProperty("code", out var codeNode) ? Str(codeNode) : "";

        if (!string.Equals(code, "success", StringComparison.OrdinalIgnoreCase))
        {
            var message = root.TryGetProperty("message", out var m) ? Str(m) : "";
            throw new InvalidOperationException("千帆语音识别失败：" + (message.Length > 0 ? message : code));
        }

        return root.TryGetProperty("result", out var result) ? Str(result).Trim() : string.Empty;
    }

    /// <summary>把任意 JSON 值安全地读成字符串（数字/布尔也照原样给文本）。</summary>
    private static string Str(JsonElement node) => node.ValueKind switch
    {
        JsonValueKind.String => node.GetString() ?? string.Empty,
        JsonValueKind.Number => node.GetRawText(),
        JsonValueKind.True => "true",
        JsonValueKind.False => "false",
        JsonValueKind.Null => string.Empty,
        _ => node.GetRawText(),
    };

    /// <summary>解析响应体；不是 JSON（比如网关回了 HTML 错误页）时给一句人话。</summary>
    private static JsonDocument ParseJson(string body)
    {
        try
        {
            return JsonDocument.Parse(body);
        }
        catch (JsonException)
        {
            var s = body ?? string.Empty;
            throw new InvalidOperationException(
                "千帆语音识别返回的不是 JSON：" + (s.Length <= 200 ? s : s[..200] + "…"));
        }
    }

    /// <summary>
    /// 有意留空：连接池是进程级共享的，这里 Dispose 会把别的实例正在用的连接一起关掉。
    /// 保留 <see cref="IDisposable"/> 只是为了不动调用方（<c>using var asr = new QianfanAsr(...)</c>）。
    /// </summary>
    public void Dispose()
    {
    }
}
