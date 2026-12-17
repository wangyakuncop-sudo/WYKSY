using YY.Core.Speech;

namespace YY.Core.Tests;

/// <summary>
/// 多句识别结果的拼接（AsrTextComposer）。
///
/// 三条真实约束（都在线上出现过）：
/// ① 同一句会先来若干 MID_TEXT 再 FIN_TEXT，草稿必须被定稿清掉；
/// ② 超过 30 s 被服务端强制切割时，相邻两句首尾重叠，重叠部分只能出现一次；
/// ③ 某句报错（-3005）只影响这一句，其余句照常拼接。
/// </summary>
[TestGroup("语音文本拼接")]
public class AsrTextComposerTests
{
    private static AsrEvent Mid(string text) => new(AsrEventKind.Partial, text);

    private static AsrEvent Fin(string text) => new(AsrEventKind.Final, text, 0, 1000);

    private static AsrEvent ErrorFinal(string message = "本句识别失败")
        => new(AsrEventKind.Final, "", 0, 0, -3005, message);

    private static AsrTextComposer ComposerWith(params AsrEvent[] events)
    {
        var c = new AsrTextComposer();

        foreach (var e in events)
        {
            c.Apply(e);
        }

        return c;
    }

    /// <summary>同一句会推多次 MID_TEXT，只能保留最新的一次，否则字会叠起来。</summary>
    [Test]
    public void ConsecutiveMidTextKeepsOnlyLatest()
    {
        var c = ComposerWith(Mid("北"), Mid("北京"), Mid("北京天气"), Mid("北京天气怎么样"));

        Assert.Equal("北京天气怎么样", c.Partial);
        Assert.Equal("", c.Finalized, "草稿不能混进已定稿文本");
        Assert.Equal(0, c.SentenceCount);
    }

    [Test]
    public void FinalClearsPartial()
    {
        var c = ComposerWith(Mid("北京天气怎么"), Fin("北京天气怎么样"));

        Assert.Equal("", c.Partial, "定稿后草稿必须清空，否则屏幕上是「草稿+定稿」两份同样的字");
        Assert.Equal("北京天气怎么样", c.Finalized);
        Assert.Equal(1, c.SentenceCount);
    }

    [Test]
    public void FullCombinesFinalizedAndPartial()
    {
        var c = ComposerWith(Fin("北京天气怎么样"), Mid("明天"));

        Assert.Equal("北京天气怎么样", c.Finalized);
        Assert.Equal("明天", c.Partial);
        Assert.Equal("北京天气怎么样明天", c.Full);
    }

    [Test]
    public void FullEqualsFinalizedWithoutPartial()
    {
        var c = ComposerWith(Fin("北京天气怎么样"));

        Assert.Equal("北京天气怎么样", c.Full);
    }

    [Test]
    public void TwoSentencesConcatenate()
    {
        var c = ComposerWith(Fin("北京天气怎么样"), Fin("明天会下雨吗"));

        Assert.Equal("北京天气怎么样明天会下雨吗", c.Finalized);
        Assert.Equal(2, c.SentenceCount);
        Assert.False(c.HasSentenceError);
    }

    /// <summary>
    /// 30 s 强制切割点可能落在词中间：上一句以「怎么样」结尾、下一句又以「怎么样」开头。
    /// 不去重就会得到「北京天气怎么样怎么样明天会下雨吗」。
    /// </summary>
    [Test]
    public void AdjacentSentencesOverlapIsDeduped()
    {
        var c = ComposerWith(Fin("北京天气怎么样"), Fin("怎么样明天会下雨吗"));

        Assert.Equal("北京天气怎么样明天会下雨吗", c.Finalized);
        Assert.DoesNotContain("怎么样怎么样", c.Finalized);
        Assert.Equal(2, c.SentenceCount, "去重不影响句数统计");
    }

    [Test]
    public void OverlapOfOneCharacterIsDeduped()
    {
        var c = ComposerWith(Fin("北京"), Fin("京烤鸭很好吃"));

        Assert.Equal("北京烤鸭很好吃", c.Finalized);
    }

    /// <summary>去重窗口上限 6 字：整 6 字重叠要去掉。</summary>
    [Test]
    public void OverlapOfSixCharactersIsDeduped()
    {
        var c = ComposerWith(Fin("一二三四五六七八"), Fin("三四五六七八九十"));

        Assert.Equal("一二三四五六七八九十", c.Finalized);
        Assert.Equal(2, c.SentenceCount);
    }

    [Test]
    public void NoOverlapAppendsWholeSentence()
    {
        var c = ComposerWith(Fin("今天天气不错。"), Fin("明天可能有雨。"));

        Assert.Equal("今天天气不错。明天可能有雨。", c.Finalized);
    }

    /// <summary>整句报错只标记状态：已定稿文本不能被改动，否则前面识别好的内容会凭空消失。</summary>
    [Test]
    public void ErrorFinalKeepsFinalizedText()
    {
        var c = ComposerWith(Fin("第一句没问题"), Mid("第二句草稿"), ErrorFinal());

        Assert.True(c.HasSentenceError, "出现过整句失败就要能被 UI 看到");
        Assert.Equal("第一句没问题", c.Finalized);
        Assert.Equal(1, c.SentenceCount, "报错的句子不算定稿");
    }

    [Test]
    public void ErrorFinalClearsPartial()
    {
        var c = ComposerWith(Mid("第二句草稿"), ErrorFinal());

        Assert.Equal("", c.Partial, "报错句的草稿要丢掉，不能留在屏幕上");
        Assert.Equal("", c.Finalized, "这句话整体报错，已定稿文本应为空");
        Assert.Equal("", c.Full);
    }

    [Test]
    public void ErrorOnlyAffectsItsOwnSentence()
    {
        var c = ComposerWith(Fin("第一句"), ErrorFinal(), Fin("第三句"));

        Assert.True(c.HasSentenceError);
        Assert.Equal("第一句第三句", c.Finalized, "报错句留空，其余句照常拼接");
        Assert.Equal(2, c.SentenceCount);
    }

    [Test]
    public void EmptyFinalIsIgnored()
    {
        var c = ComposerWith(Fin("第一句"), Fin(""), Fin("   "));

        Assert.Equal("第一句", c.Finalized);
        Assert.Equal(1, c.SentenceCount, "空定稿不能算一句");
    }

    [Test]
    public void FinalTextIsTrimmed()
    {
        var c = ComposerWith(Fin("  第一句  "));

        Assert.Equal("第一句", c.Finalized);
    }

    [Test]
    public void ClosedClearsPartialButKeepsFinalized()
    {
        var c = ComposerWith(Fin("第一句"), Mid("没定稿的半句"));
        c.Apply(new AsrEvent(AsrEventKind.Closed));

        Assert.Equal("", c.Partial);
        Assert.Equal("第一句", c.Finalized);
    }

    [Test]
    public void ClearResetsAllState()
    {
        var c = ComposerWith(Fin("第一句"), Fin("第二句"), Mid("草稿"), ErrorFinal());

        Assert.True(c.HasSentenceError, "前置条件：确实进入过报错状态");

        c.Clear();

        Assert.Equal("", c.Finalized);
        Assert.Equal("", c.Partial);
        Assert.Equal("", c.Full);
        Assert.Equal(0, c.SentenceCount);
        Assert.False(c.HasSentenceError);

        // 复位后必须能直接再用（下一轮识别）。
        c.Apply(Fin("重新开始"));

        Assert.Equal("重新开始", c.Finalized);
        Assert.Equal(1, c.SentenceCount);
    }
}
