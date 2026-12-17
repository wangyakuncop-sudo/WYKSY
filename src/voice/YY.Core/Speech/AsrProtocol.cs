using System.Text.Json;

namespace YY.Core.Speech;

/// <summary>实时语音识别的事件类型。</summary>
public enum AsrEventKind
{
    /// <summary>当前句的临时结果（会反复改写）。</summary>
    Partial,

    /// <summary>一句话的最终结果（或这句话的报错）。</summary>
    Final,

    /// <summary>连接关闭。</summary>
    Closed,
}

/// <summary>
/// 一次识别事件。中间结果没有时间戳，最终结果带句级 start/end。
///
/// ── 为什么要区分 Partial / Final ──────────────────
/// 服务端对同一句会先推若干 MID_TEXT（内容逐次增长/改写），再推一次 FIN_TEXT 定稿。
/// UI 必须把「已定稿」和「当前句草稿」分开渲染，否则文字会来回跳动。
/// </summary>
public sealed record AsrEvent(
    AsrEventKind Kind,
    string Text = "",
    long StartMs = 0,
    long EndMs = 0,
    int ErrorCode = 0,
    string ErrorMessage = "")
{
    /// <summary>这句识别失败。注意：**按句**报错，同一次会话里其它句仍然有效。</summary>
    public bool IsError => ErrorCode != 0;
}

/// <summary>
/// 百度实时语音识别（大模型版）的帧协议。
///
/// 文档：https://cloud.baidu.com/doc/qianfan-api/s/Emwk3ygvi
/// · 连接：wss://aip.baidubce.com/ws/2.0/speech/publiccloudspeech/v1/asr?sn={sn}
/// · 鉴权：握手头 Authorization: Bearer {api_key}
/// · 音频：16 kHz / 16 bit / 单声道 / 小端 PCM，每帧 20–200 ms
/// · 返回：MID_TEXT（中间）、FIN_TEXT（句级最终，带 start_time/end_time）
///
/// 这里只做「帧 → 对象」的纯变换，不碰网络，方便单测。
/// </summary>
public static class AsrProtocol
{
    public const string Model = "qianfan-asr-v1";

    public const string WsUrl = "wss://aip.baidubce.com/ws/2.0/speech/publiccloudspeech/v1/asr";

    public const string FinishFrame = "{\"type\":\"FINISH\"}";

    public const string CancelFrame = "{\"type\":\"CANCEL\"}";

    /// <summary>文档推荐 16 kHz；8 kHz 也支持，但准确率下降。</summary>
    public const int DefaultSampleRate = 16000;

    /// <summary>单帧音频时长下限（毫秒）——文档要求 20–200 ms。</summary>
    public const int MinFrameMs = 20;

    /// <summary>单帧音频时长上限。</summary>
    public const int MaxFrameMs = 200;

    /// <summary>一句话超过这个长度，服务端可能强制切割或降低准确率。</summary>
    public const int MaxSentenceMs = 30000;

    public static string BuildUrl(string sn) =>
        WsUrl + "?sn=" + Uri.EscapeDataString(sn);

    public static string BuildUrl(string sn, string clientId) =>
        BuildUrl(sn) + "&client_id=" + Uri.EscapeDataString(clientId);

    public static string StartFrame(int sampleRate = DefaultSampleRate) =>
        "{\"type\":\"START\",\"data\":{\"model\":\"" + Model
        + "\",\"format\":\"pcm\",\"sample\":" + sampleRate + "}}";

    /// <summary>把一帧服务端 JSON 解析成事件。无法识别的内容返回 null（调用方跳过）。</summary>
    public static AsrEvent? Parse(string json)
    {
        if (string.IsNullOrWhiteSpace(json))
        {
            return null;
        }

        JsonDocument doc;

        try
        {
            doc = JsonDocument.Parse(json);
        }
        catch (JsonException)
        {
            return null;
        }

        using (doc)
        {
            var root = doc.RootElement;

            if (!root.TryGetProperty("type", out var typeNode))
            {
                return null;
            }

            var type = typeNode.GetString() ?? string.Empty;

            if (type != "MID_TEXT" && type != "FIN_TEXT")
            {
                return null;
            }

            var text = root.TryGetProperty("result", out var resultNode)
                ? (resultNode.GetString() ?? string.Empty)
                : string.Empty;

            var code = root.TryGetProperty("err_no", out var codeNode) && codeNode.TryGetInt32(out var c) ? c : 0;

            var message = root.TryGetProperty("err_msg", out var msgNode)
                ? (msgNode.GetString() ?? string.Empty)
                : string.Empty;

            var start = root.TryGetProperty("start_time", out var sNode) && sNode.TryGetInt64(out var s) ? s : 0;
            var end = root.TryGetProperty("end_time", out var eNode) && eNode.TryGetInt64(out var e) ? e : 0;

            return new AsrEvent(
                type == "MID_TEXT" ? AsrEventKind.Partial : AsrEventKind.Final,
                text, start, end, code, message);
        }
    }

    /// <summary>把错误码翻译成能直接给用户看的中文。</summary>
    public static string Describe(int code) => code switch
    {
        0 => "成功",
        -3004 => "鉴权失败：语音服务未开通或 Key 无效",
        -3005 => "本句识别失败（其它句不受影响）",
        2000 => "音频为空",
        216100 => "请求参数错误",
        _ => "识别失败（错误码 " + code + "）",
    };
}
