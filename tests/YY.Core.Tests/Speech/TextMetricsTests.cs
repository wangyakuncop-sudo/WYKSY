using YY.Core.Speech;

namespace YY.Core.Tests.Speech;

[TestGroup("文本对照")]
public sealed class TextMetricsTests
{
    [Test]
    public void EditDistanceCornerCases()
    {
        Assert.Equal(0, TextMetrics.EditDistance("abc", "abc"), "相同为 0");
        Assert.Equal(1, TextMetrics.EditDistance("abc", "abd"), "一个替换");
        Assert.Equal(1, TextMetrics.EditDistance("abc", "ab"), "一个删除");
        Assert.Equal(3, TextMetrics.EditDistance("", "abc"), "空串 = 另一侧长度");
        Assert.Equal(0, TextMetrics.EditDistance("", ""), "两边都空");
    }

    [Test]
    public void AgreementIsFractionOfLongerSide()
    {
        Assert.Equal(1.0, TextMetrics.Agreement("今天天气怎么样", "今天天气怎么样"), "完全一致 = 100%");

        var rate = TextMetrics.Agreement("今天天气", "今天天气怎么样");   // 距离 3 / 较长 7
        Assert.True(Math.Abs(rate - (1.0 - 3.0 / 7)) < 1e-9, "按较长一方归一");

        Assert.Equal(1.0, TextMetrics.Agreement("", ""), "两边都空按 100% 算，避免除零");
    }
}
