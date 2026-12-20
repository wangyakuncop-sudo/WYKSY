using System.Text;
using YY.Core.Speech;

namespace YY.Core.Tests.Speech;

/// <summary>
/// 个人词库 → 语音热词表。这里最容易出的错是把 flags=2（只被学习加权）的
/// 普通词也当热词，或者把带英文/数字/符号的短语塞给 cjkchar 模型。
/// </summary>
[TestGroup("语音热词")]
public sealed class HotwordListTests
{
    [Test]
    public void BuildFiltersFlagsAndDeduplicates()
    {
        var dir = Path.Combine(Path.GetTempPath(), "yy_hotword_test_" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            var user = Path.Combine(dir, "user.mo");
            WriteUserMo(user, new (string, int, double)[]
            {
                ("词库优化", 1, 3000),
                ("学习词", 2, 9999),     // touched-only：不能当热词
                ("密码", 3, 1500),
                ("hello", 1, 5000),     // 非纯汉字
                ("单", 1, 4000),        // 单字
            });
            var phrases = Path.Combine(dir, "phrases.txt");
            File.WriteAllText(phrases,
                "# 注释\n我的邮箱\two de you xiang\n微信\twei xin\n词库优化\tci ku you hua\n", Encoding.UTF8);
            var outPath = Path.Combine(dir, "hotwords.txt");

            var path = HotwordList.Build(user, phrases, outPath, maxWords: 100);
            Assert.Equal(outPath, path);
            var lines = File.ReadAllLines(outPath);
            var set = lines.ToHashSet();
            Assert.True(set.Contains("词库优化"), "user=true 的词应入选");
            Assert.True(set.Contains("密码"), "user=true + touched 应入选");
            Assert.True(set.Contains("微信"), "phrases.txt 中的自定义短语应入选");
            Assert.True(set.Contains("我的邮箱"), "多字短语应入选（纯汉字）");
            Assert.False(set.Contains("学习词"), "只被学习加权的词不应当热词");
            Assert.False(set.Contains("hello"), "非纯汉字不进 cjkchar 热词表");
            Assert.False(set.Contains("单"), "单字不应当热词");
            Assert.Equal(lines.Length, set.Count, "不能有重复行");
        }
        finally
        {
            try { Directory.Delete(dir, recursive: true); } catch { }
        }
    }

    [Test]
    public void IsStaleTracksUserDictionaryChanges()
    {
        var dir = Path.Combine(Path.GetTempPath(), "yy_hotword_test_" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            var user = Path.Combine(dir, "user.mo");
            var phrases = Path.Combine(dir, "phrases.txt");
            var outPath = Path.Combine(dir, "hotwords.txt");
            WriteUserMo(user, new (string, int, double)[] { ("词库优化", 1, 3000) });
            File.WriteAllText(phrases, "微信\twei xin\n", Encoding.UTF8);

            var path = HotwordList.Build(user, phrases, outPath);
            Assert.Equal(outPath, path);
            Assert.False(HotwordList.IsStale(user, phrases, outPath), "刚生成不应过期");

            // 模拟 user.mo 比热词表新（打字新学 / 手工 --add）。
            File.SetLastWriteTimeUtc(outPath, DateTime.UtcNow.AddMinutes(-2));
            File.SetLastWriteTimeUtc(user, DateTime.UtcNow.AddMinutes(-1));
            Assert.True(HotwordList.IsStale(user, phrases, outPath));

            // 内容没变时 Build 不重写内容，但会把 mtime 刷新到当前，IsStale 随之变假。
            var again = HotwordList.Build(user, phrases, outPath);
            Assert.Equal(outPath, again);
            Assert.False(HotwordList.IsStale(user, phrases, outPath));
        }
        finally
        {
            try { Directory.Delete(dir, recursive: true); } catch { }
        }
    }

    [Test]
    public void EmptyResultDeletesStaleFile()
    {
        var dir = Path.Combine(Path.GetTempPath(), "yy_hotword_test_" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            var outPath = Path.Combine(dir, "hotwords.txt");
            File.WriteAllText(outPath, "旧热词\n");
            var path = HotwordList.Build(Path.Combine(dir, "missing.mo"),
                                         Path.Combine(dir, "missing.txt"), outPath);
            Assert.True(path is null);
            Assert.False(File.Exists(outPath), "没有热词时必须删掉旧文件，避免继续用旧偏置");
        }
        finally
        {
            try { Directory.Delete(dir, recursive: true); } catch { }
        }
    }

    private static void WriteUserMo(string path, (string Word, int Flags, double Weight)[] entries)
    {
        using var fs = File.Create(path);
        using var bw = new BinaryWriter(fs, Encoding.UTF8, leaveOpen: false);
        bw.Write(Encoding.ASCII.GetBytes("MOLX"));
        bw.Write((uint)1);
        bw.Write((uint)entries.Length);
        foreach (var (word, flags, weight) in entries)
        {
            var wb = Encoding.UTF8.GetBytes(word);
            bw.Write((uint)wb.Length);
            bw.Write(wb);
            bw.Write((uint)1);
            var py = Encoding.UTF8.GetBytes("test");
            bw.Write((uint)py.Length);
            bw.Write(py);
            bw.Write(weight);
            bw.Write((byte)flags);
        }
    }
}