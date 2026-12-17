using System.Text;

namespace YY.Core.Speech;

/// <summary>
/// 把「多句、交错、会反复改写」的识别事件拼成一段完整文本。
///
/// ── 三个必须处理的实际情况 ──────────────────────
/// ① 同一句会先来若干 MID_TEXT 再 FIN_TEXT：中间态只能当草稿，定稿后必须清空草稿，
///    否则屏幕上会出现「草稿 + 定稿」两份同样的字。
/// ② 一句话超过 30 s 时服务端会强制切割，切割点可能在词中间，于是相邻两句首尾重叠。
///    这里对重叠部分做一次去重（最长公共前后缀，上限 6 字），避免「北京天气怎么样北京天气」。
/// ③ 某一句报错（-3005）不代表整段失败：该句留空，其余句照常拼接。
/// </summary>
public sealed class AsrTextComposer
{
    /// <summary>相邻句去重时允许的最大重叠字数。</summary>
    private const int MaxOverlap = 6;

    private readonly StringBuilder _finalized = new();
    private string _partial = string.Empty;

    /// <summary>已定稿的文本。</summary>
    public string Finalized => _finalized.ToString();

    /// <summary>当前句的临时结果（未定稿）。</summary>
    public string Partial => _partial;

    /// <summary>定稿 + 草稿。UI 用这个做整体展示，但渲染要分两段。</summary>
    public string Full => _partial.Length == 0 ? Finalized : Finalized + _partial;

    /// <summary>本轮识别中是否出现过「整句失败」。</summary>
    public bool HasSentenceError { get; private set; }

    /// <summary>已经定稿的句数。</summary>
    public int SentenceCount { get; private set; }

    public void Apply(AsrEvent e)
    {
        switch (e.Kind)
        {
            case AsrEventKind.Partial:
                _partial = e.Text;
                break;

            case AsrEventKind.Final:
                if (e.IsError)
                {
                    HasSentenceError = true;
                    _partial = string.Empty;
                    break;
                }

                AppendFinal(e.Text);
                _partial = string.Empty;
                break;

            case AsrEventKind.Closed:
                _partial = string.Empty;
                break;
        }
    }

    public void Clear()
    {
        _finalized.Clear();
        _partial = string.Empty;
        HasSentenceError = false;
        SentenceCount = 0;
    }

    private void AppendFinal(string sentence)
    {
        var text = (sentence ?? string.Empty).Trim();

        if (text.Length == 0)
        {
            return;
        }

        if (_finalized.Length == 0)
        {
            _finalized.Append(text);
            SentenceCount = 1;
            return;
        }

        var overlap = FindOverlap(_finalized.ToString(), text);
        _finalized.Append(text.AsSpan(overlap));
        SentenceCount++;
    }

    /// <summary>已有文本的结尾 与 新句开头 的最长公共部分（不超过 6 字）。</summary>
    private static int FindOverlap(string existing, string next)
    {
        var max = Math.Min(MaxOverlap, Math.Min(existing.Length, next.Length));

        for (var len = max; len > 0; len--)
        {
            if (existing.AsSpan(existing.Length - len, len).SequenceEqual(next.AsSpan(0, len)))
            {
                return len;
            }
        }

        return 0;
    }
}
