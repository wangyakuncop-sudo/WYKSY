using YY.Core.Config;

namespace YY.Core.Speech;

/// <summary>
/// 把 MoIME 的个人词库变成语音识别热词表。
///
/// 数据来源：
///   · <c>%APPDATA%\MoIME\user.mo</c> 里 flags bit0=user 的词（用户自造/确认过的词）；
///   · <c>%APPDATA%\MoIME\phrases.txt</c> 第一列的自定义短语。
///
/// 只收 2 个及以上纯汉字词：本地 zipformer 是 cjkchar 模型，带英文/数字/符号
/// 的短语按 cjkchar 分词会失真；而被「学习加权」的普通词库词（flags bit1）
/// 本来就是常见词，不需要再当热词偏置。
///
/// 输出给 sherpa-onnx 的 hotwords 文件：一行一个词，UTF-8 无 BOM。
/// 没有可用词时删掉旧文件（让识别器退回 greedy_search，而不是拿旧热词继续偏置）。
/// </summary>
public static class HotwordList
{
    private const int DefaultMaxWords = 200;
    private const int MaxWordChars = 8;

    /// <summary>默认输出路径：<c>%LOCALAPPDATA%\YY\hotwords.txt</c>。</summary>
    public static string DefaultPath => YyPaths.HotwordsPath;

    /// <summary>
    /// 源文件（user.mo / phrases.txt）是否比当前热词表新。用于 YY 定时检查：
    /// 手动加词或打字新学一个词后，不用等下一次语音同步也能刷新热词。
    /// </summary>
    public static bool IsStale(string? userMoPath = null, string? phrasesTxtPath = null,
                               string? outPath = null)
    {
        try
        {
            var appdata = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
            userMoPath ??= Path.Combine(appdata, "MoIME", "user.mo");
            phrasesTxtPath ??= Path.Combine(appdata, "MoIME", "phrases.txt");
            outPath ??= DefaultPath;

            var sources = false;
            var newest = DateTime.MinValue;
            if (File.Exists(userMoPath))
            {
                sources = true;
                newest = File.GetLastWriteTimeUtc(userMoPath);
            }
            if (File.Exists(phrasesTxtPath))
            {
                sources = true;
                var t = File.GetLastWriteTimeUtc(phrasesTxtPath);
                if (t > newest) newest = t;
            }
            if (!File.Exists(outPath)) return sources;
            if (!sources) return true;
            return newest > File.GetLastWriteTimeUtc(outPath);
        }
        catch
        {
            return false;
        }
    }

    /// <summary>
    /// 生成热词表。返回实际路径；没有热词时返回 null（并删掉旧文件）。
    /// 所有 IO 失败都返回 null，不抛 —— 热词是增强项，不能影响语音主流程。
    /// </summary>
    public static string? Build(string? userMoPath = null, string? phrasesTxtPath = null,
                                string? outPath = null, int maxWords = DefaultMaxWords)
    {
        try
        {
            var appdata = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
            userMoPath ??= Path.Combine(appdata, "MoIME", "user.mo");
            phrasesTxtPath ??= Path.Combine(appdata, "MoIME", "phrases.txt");
            outPath ??= DefaultPath;

            var words = new List<(string Word, double Weight)>();

            if (File.Exists(userMoPath))
            {
                foreach (var (word, user, weight) in ReadUserEntries(userMoPath))
                {
                    if (user) words.Add((word, weight));
                }
            }

            // 用户词按权重高的优先纳入（词表有上限时先保留最常用的）。
            words.Sort((a, b) => b.Weight.CompareTo(a.Weight));

            var picked = new List<string>();
            var seen = new HashSet<string>(StringComparer.Ordinal);

            void Add(string? w)
            {
                var s = (w ?? string.Empty).Trim();
                if (s.Length < 2 || s.Length > MaxWordChars) return;
                if (!IsCjkWord(s)) return;
                if (!seen.Add(s)) return;
                picked.Add(s);
            }

            foreach (var (w, _) in words)
            {
                Add(w);
                if (picked.Count >= maxWords) break;
            }

            if (picked.Count < maxWords && File.Exists(phrasesTxtPath))
            {
                foreach (var line in File.ReadLines(phrasesTxtPath))
                {
                    if (line.Length == 0 || line[0] == '#') continue;
                    var tab = line.IndexOf('\t');
                    if (tab <= 0) continue;
                    Add(line[..tab]);
                    if (picked.Count >= maxWords) break;
                }
            }

            if (picked.Count == 0)
            {
                if (File.Exists(outPath)) File.Delete(outPath);
                return null;
            }

            var text = string.Join("\n", picked) + "\n";
            if (File.Exists(outPath))
            {
                // 内容没变时不重写，只把 mtime 刷新到当前，表示这份内容已经检查过
                // （IsStale 不会再触发）。注意识别器用 mtime+size 判变化，指纹仍会变；
                // 重载由 YY 在识别器空闲时预重建，避免拖到下一次录音。
                if (File.ReadAllText(outPath) == text)
                {
                    try { File.SetLastWriteTimeUtc(outPath, DateTime.UtcNow); } catch { }
                    return outPath;
                }
            }

            var dir = Path.GetDirectoryName(outPath);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            var tmp = outPath + ".tmp." + Guid.NewGuid().ToString("N");
            try
            {
                File.WriteAllText(tmp, text, new System.Text.UTF8Encoding(false));
                File.Move(tmp, outPath, true);   // 同卷原子替换，识别器不会读到半个文件
            }
            finally
            {
                try { if (File.Exists(tmp)) File.Delete(tmp); } catch { }
            }
            return outPath;
        }
        catch
        {
            return null;
        }
    }

    /// <summary>读 user.mo，返回 (词, 是否用户词, 权重)。损坏/不存在返回空，不抛。</summary>
    private static IEnumerable<(string Word, bool User, double Weight)> ReadUserEntries(string path)
    {
        var list = new List<(string, bool, double)>();
        try
        {
            using var fs = File.OpenRead(path);
            using var br = new BinaryReader(fs, System.Text.Encoding.UTF8, leaveOpen: false);
            var magic = br.ReadBytes(4);
            if (magic.Length != 4 || magic[0] != (byte)'M' || magic[1] != (byte)'O' ||
                magic[2] != (byte)'L' || magic[3] != (byte)'X') return list;
            var ver = br.ReadUInt32();
            var count = br.ReadUInt32();
            if (ver != 1 || count > 100_000) return list;

            for (uint i = 0; i < count; i++)
            {
                var wl = br.ReadUInt32();
                if (wl > 512) break;
                var wb = br.ReadBytes((int)wl);
                if (wb.Length != wl) break;
                var word = System.Text.Encoding.UTF8.GetString(wb);

                var pn = br.ReadUInt32();
                if (pn > 64) break;
                for (uint j = 0; j < pn; j++)
                {
                    var sl = br.ReadUInt32();
                    if (sl > 64) return list;
                    if (br.ReadBytes((int)sl).Length != sl) return list;
                }

                var weight = br.ReadDouble();
                var flags = br.ReadByte();
                list.Add((word, (flags & 1) != 0, weight));
            }
        }
        catch
        {
            // 截断/IO 错误：Return 已读到的部分；热词表不要求原子性。
        }
        return list;
    }

    private static bool IsCjkWord(string s)
    {
        foreach (var c in s)
        {
            if (c < '\u4e00' || c > '\u9fff') return false;
        }
        return true;
    }
}