namespace YY.Core.Speech;

/// <summary>文本相似度工具（识别结果对照、一致率统计）。纯函数，无依赖。</summary>
public static class TextMetrics
{
    /// <summary>
    /// Levenshtein 编辑距离。识别出来的句子都很短（几十字），O(n·m) 的两行滚动数组足够。
    /// </summary>
    public static int EditDistance(string a, string b)
    {
        if (a.Length == 0)
        {
            return b.Length;
        }

        if (b.Length == 0)
        {
            return a.Length;
        }

        var prev = new int[b.Length + 1];
        var cur = new int[b.Length + 1];

        for (var j = 0; j <= b.Length; j++)
        {
            prev[j] = j;
        }

        for (var i = 1; i <= a.Length; i++)
        {
            cur[0] = i;

            for (var j = 1; j <= b.Length; j++)
            {
                var cost = a[i - 1] == b[j - 1] ? 0 : 1;
                cur[j] = Math.Min(Math.Min(cur[j - 1] + 1, prev[j] + 1), prev[j - 1] + cost);
            }

            (prev, cur) = (cur, prev);
        }

        return prev[b.Length];
    }

    /// <summary>一致率 = 1 − 编辑距离 / 较长一方的长度（两边都空时记 100%）。</summary>
    public static double Agreement(string a, string b)
    {
        var longest = Math.Max(a.Length, b.Length);

        return longest == 0 ? 1.0 : 1.0 - (double)EditDistance(a, b) / longest;
    }
}
