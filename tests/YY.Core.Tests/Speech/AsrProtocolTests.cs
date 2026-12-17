using System.Text;
using System.Text.Json;
using YY.Core.Speech;

namespace YY.Core.Tests;

/// <summary>
/// 实时语音识别的帧协议（AsrProtocol）。
///
/// fixture 用的是官方文档里的原样 JSON（文档：
/// https://cloud.baidu.com/doc/qianfan-api/s/Emwk3ygvi）：
///   {"type":"MID_TEXT","result":"今天天气"}
///   {"type":"FIN_TEXT","err_no":0,"err_msg":"OK","result":"今天天气不错。","start_time":0,"end_time":2300}
///   {"type":"FIN_TEXT","err_no":-3004,"err_msg":"asr authentication failed","result":""}
/// 这里只验「帧 → 对象」的纯变换，不碰网络。
/// </summary>
[TestGroup("语音识别协议")]
public class AsrProtocolTests
{
    private const string MidTextJson = "{\"type\":\"MID_TEXT\",\"result\":\"今天天气\"}";

    private const string FinTextJson =
        "{\"type\":\"FIN_TEXT\",\"err_no\":0,\"err_msg\":\"OK\",\"result\":\"今天天气不错。\",\"start_time\":0,\"end_time\":2300}";

    private const string FinTextSecondJson =
        "{\"type\":\"FIN_TEXT\",\"err_no\":0,\"err_msg\":\"OK\",\"result\":\"明天会下雨吗\",\"start_time\":2300,\"end_time\":4100}";

    private const string FinTextErrorJson =
        "{\"type\":\"FIN_TEXT\",\"err_no\":-3004,\"err_msg\":\"asr authentication failed\",\"result\":\"\"}";

    [Test]
    public void MidTextBecomesPartial()
    {
        var e = AsrProtocol.Parse(MidTextJson)!;

        Assert.Equal(AsrEventKind.Partial, e.Kind);
        Assert.Equal("今天天气", e.Text);
        Assert.False(e.IsError, "MID_TEXT 没有 err_no，应视为成功");
    }

    [Test]
    public void MidTextHasNoTimestamps()
    {
        var e = AsrProtocol.Parse(MidTextJson)!;

        Assert.Equal(0L, e.StartMs);
        Assert.Equal(0L, e.EndMs);
    }

    [Test]
    public void FinTextBecomesFinal()
    {
        var e = AsrProtocol.Parse(FinTextJson)!;

        Assert.Equal(AsrEventKind.Final, e.Kind);
        Assert.Equal("今天天气不错。", e.Text);
        Assert.False(e.IsError);
        Assert.Equal(0, e.ErrorCode);
    }

    [Test]
    public void FinTextParsesStartAndEndTime()
    {
        var first = AsrProtocol.Parse(FinTextJson)!;

        Assert.Equal(0L, first.StartMs);
        Assert.Equal(2300L, first.EndMs);

        var second = AsrProtocol.Parse(FinTextSecondJson)!;

        Assert.Equal(2300L, second.StartMs, "第二句的起点接在第一句终点上");
        Assert.Equal(4100L, second.EndMs);
    }

    /// <summary>文档里的鉴权失败回包：err_no 非 0，result 为空。</summary>
    [Test]
    public void FinTextWithErrorCodeIsError()
    {
        var e = AsrProtocol.Parse(FinTextErrorJson)!;

        Assert.Equal(AsrEventKind.Final, e.Kind);
        Assert.True(e.IsError, "err_no=-3004 必须被识别为整句报错");
        Assert.Equal(-3004, e.ErrorCode);
        Assert.Equal("asr authentication failed", e.ErrorMessage);
        Assert.Equal("", e.Text);
    }

    [Test]
    public void MissingErrNoMeansSuccess()
    {
        var e = AsrProtocol.Parse("{\"type\":\"MID_TEXT\",\"result\":\"嗯\"}")!;

        Assert.Equal(0, e.ErrorCode);
        Assert.False(e.IsError);
    }

    [Test]
    public void MissingResultBecomesEmptyText()
    {
        var e = AsrProtocol.Parse("{\"type\":\"FIN_TEXT\",\"err_no\":0}")!;

        Assert.Equal("", e.Text, "缺 result 字段不能抛异常");
    }

    [Test]
    public void NullResultBecomesEmptyText()
    {
        var e = AsrProtocol.Parse("{\"type\":\"FIN_TEXT\",\"result\":null}")!;

        Assert.Equal("", e.Text);
    }

    [Test]
    public void InvalidJsonReturnsNull()
    {
        Assert.True(AsrProtocol.Parse("这不是 JSON") is null, "非法 JSON 应返回 null 而不是抛异常");
    }

    [Test]
    public void EmptyStringReturnsNull()
    {
        Assert.True(AsrProtocol.Parse("") is null);
    }

    [Test]
    public void WhitespaceReturnsNull()
    {
        Assert.True(AsrProtocol.Parse("   \r\n\t ") is null);
    }

    [Test]
    public void MissingTypeReturnsNull()
    {
        Assert.True(AsrProtocol.Parse("{\"result\":\"今天天气\"}") is null);
    }

    [Test]
    public void UnknownTypeReturnsNull()
    {
        Assert.True(AsrProtocol.Parse("{\"type\":\"HEARTBEAT\",\"result\":\"\"}") is null);
        Assert.True(AsrProtocol.Parse("{\"type\":\"mid_text\",\"result\":\"大小写不同\"}") is null,
            "type 区分大小写，小写不是协议值");
    }

    /// <summary>收包循环里会先 Parse 再判空，所以 FINISH/CANCEL/START 这类控制帧必须安静地返回 null。</summary>
    [Test]
    public void ControlFramesReturnNull()
    {
        Assert.True(AsrProtocol.Parse(AsrProtocol.FinishFrame) is null);
        Assert.True(AsrProtocol.Parse(AsrProtocol.CancelFrame) is null);
        Assert.True(AsrProtocol.Parse(AsrProtocol.StartFrame()) is null);
    }

    [Test]
    public void DescribeSuccessIsChinese()
    {
        Assert.Equal("成功", AsrProtocol.Describe(0));
    }

    [Test]
    public void DescribeAuthFailureIsChinese()
    {
        var text = AsrProtocol.Describe(-3004);

        Assert.Contains("鉴权", text);
        Assert.DoesNotContain("authentication failed", text, "不能把原始英文报错甩给用户");
    }

    [Test]
    public void DescribeSentenceFailureMentionsSentenceScope()
    {
        var text = AsrProtocol.Describe(-3005);

        Assert.Contains("本句", text);
        Assert.Contains("其它句", text, "要让用户知道报错只影响这一句");
    }

    [Test]
    public void DescribeEmptyAudio()
    {
        Assert.Contains("音频为空", AsrProtocol.Describe(2000));
    }

    [Test]
    public void DescribeUnknownCodeEchoesNumber()
    {
        var text = AsrProtocol.Describe(4321);

        Assert.Contains("识别失败", text);
        Assert.Contains("4321", text, "未知码要原样回显，便于现场查文档");

        Assert.Contains("-1234", AsrProtocol.Describe(-1234));
    }

    [Test]
    public void DescribeAlwaysHasChineseAndNoEnglishWords()
    {
        int[] codes = { 0, -3005, 2000, 216100, 4321, -1234 };

        foreach (var code in codes)
        {
            var text = AsrProtocol.Describe(code);

            Assert.True(HasChinese(text), "错误码 " + code + " 的说明应为中文：" + text);
            Assert.False(text.Any(char.IsAsciiLetter), "错误码 " + code + " 的说明不应含英文：" + text);
        }

        // -3004 是唯一的例外：文案里的 "Key" 是产品术语（API Key），保留它比硬翻成"密钥"更贴近用户实际看到的界面。
        var auth = AsrProtocol.Describe(-3004);

        Assert.True(HasChinese(auth), "鉴权失败说明应为中文");
        Assert.DoesNotContain("failed", auth);
    }

    [Test]
    public void DescribeCodesAreDistinct()
    {
        int[] codes = { 0, -3004, -3005, 2000, 4321 };
        var texts = codes.Select(AsrProtocol.Describe).ToList();

        Assert.Equal(codes.Length, texts.Distinct().Count(), "不同错误码不能给出同一句话");
    }

    [Test]
    public void BuildUrlCarriesSnOnDocumentedEndpoint()
    {
        var url = AsrProtocol.BuildUrl("abc123");

        Assert.Contains(AsrProtocol.WsUrl, url);
        Assert.Contains("sn=abc123", url);
        Assert.True(url.StartsWith("wss://", StringComparison.Ordinal), "必须是 wss");
    }

    [Test]
    public void BuildUrlEscapesSpecialCharacters()
    {
        var url = AsrProtocol.BuildUrl("a b&c=1");

        Assert.Contains("sn=a%20b%26c%3D1", url, "sn 里的空格/&/= 必须转义，否则 URL 结构会被打断");
        Assert.DoesNotContain("a b&c=1", url);
    }

    [Test]
    public void BuildUrlWithClientIdAppendsClientId()
    {
        var url = AsrProtocol.BuildUrl("sn-1", "key&2");

        Assert.Contains("sn=sn-1", url);
        Assert.Contains("&client_id=key%262", url, "client_id 也走转义，且不能覆盖 sn 参数");
    }

    [Test]
    public void StartFrameCarriesModelFormatAndRate()
    {
        var frame = AsrProtocol.StartFrame();

        Assert.Contains("\"type\":\"START\"", frame);
        Assert.Contains(AsrProtocol.Model, frame);
        Assert.Contains("\"format\":\"pcm\"", frame);
        Assert.Contains("\"sample\":16000", frame);

        using var doc = JsonDocument.Parse(frame);
        Assert.Equal("START", doc.RootElement.GetProperty("type").GetString());
        Assert.Equal("pcm", doc.RootElement.GetProperty("data").GetProperty("format").GetString());
        Assert.Equal(16000, doc.RootElement.GetProperty("data").GetProperty("sample").GetInt32());
    }

    [Test]
    public void StartFrameHonoursCustomRate()
    {
        Assert.Contains("\"sample\":8000", AsrProtocol.StartFrame(8000));
    }

    [Test]
    public void ProtocolConstantsMatchDocumentation()
    {
        Assert.Equal("qianfan-asr-v1", AsrProtocol.Model);
        Assert.Equal("wss://aip.baidubce.com/ws/2.0/speech/publiccloudspeech/v1/asr", AsrProtocol.WsUrl);
        Assert.Equal("{\"type\":\"FINISH\"}", AsrProtocol.FinishFrame);
        Assert.Equal("{\"type\":\"CANCEL\"}", AsrProtocol.CancelFrame);
        Assert.Equal(16000, AsrProtocol.DefaultSampleRate);
        Assert.Equal(20, AsrProtocol.MinFrameMs);
        Assert.Equal(200, AsrProtocol.MaxFrameMs);
        Assert.Equal(30000, AsrProtocol.MaxSentenceMs);
    }

    [Test]
    public void ControlFramesAreValidJson()
    {
        foreach (var frame in new[] { AsrProtocol.FinishFrame, AsrProtocol.CancelFrame })
        {
            using var doc = JsonDocument.Parse(frame);
            Assert.Equal("type", doc.RootElement.EnumerateObject().First().Name);
            Assert.Equal(1, doc.RootElement.EnumerateObject().Count(), "控制帧只该有 type 一个字段");
        }
    }

    private static bool HasChinese(string text) => text.Any(c => c >= 0x4E00 && c <= 0x9FFF);
}
