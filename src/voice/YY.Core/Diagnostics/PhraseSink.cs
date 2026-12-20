using System;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading;
using YY.Core.Config;

namespace YY.Core.Diagnostics;

/// <summary>
/// 已成功的语音短语落盘，供下游（MoIME 的个人词库）消费。
///
/// <para>
/// 与 <see cref="Log"/> 的区别 —— 这个区别是本类存在的全部理由：
/// </para>
/// <list type="bullet">
/// <item>日志只记字数不记内容（口述内容进明文日志是隐私问题，见
/// SpeechInput 里「不落地」那段注释）。</item>
/// <item>这里存的是**内容**，因为它本来就是要给另一个程序读的。</item>
/// </list>
///
/// <para>
/// 三条设计约束：
/// </para>
/// <list type="number">
/// <item><b>只记写入成功的。</b>识别出来了但没写进输入框的，等于没说成 ——
/// 那种文本不该进词库。记录点放在注入成功之后，不是识别之后。</item>
/// <item><b>独立目录、可整体删除。</b>%LOCALAPPDATA%\YY\phrases\。
/// 删掉不影响 YY 的任何功能，下次说话自动重建。</item>
/// <item><b>按天分文件，只留最近若干天。</b>不设上限的话量会一直涨；
/// 而词库消费只关心最近说过什么。</item>
/// </list>
/// </summary>
public static class PhraseSink
{
    /// <summary>保留天数。超过的整天文件在写入时顺手删掉。</summary>
    private const int KeepDays = 30;

    private static readonly object Sync = new();

    /// <summary>短语目录，给诊断/下游工具用。</summary>
    public static string Dir => Path.Combine(YyPaths.RootDir, "phrases");

    /// <summary>
    /// 记一条已成功写入输入框的短语。**内容不进日志。**
    ///
    /// 失败静默：这是个附属功能，磁盘满 / 权限不足都不该影响语音主流程。
    /// </summary>
    public static void RecordConfirmed(string text, int targetPid = 0)
    {
        if (string.IsNullOrWhiteSpace(text)) return;

        try
        {
            lock (Sync)
            {
                Directory.CreateDirectory(Dir);
                var path = Path.Combine(Dir, DateTime.Now.ToString("yyyy-MM-dd") + ".txt");

                // 一行一条。文本里的换行/制表压成空格 —— 这两个字符会破坏
                // 行式格式（下游按行读、按 tab 分列）。
                var one = text.Replace('\r', ' ').Replace('\n', ' ').Replace('\t', ' ').Trim();
                if (one.Length == 0) return;

                // 带时间戳：下游能据此判断「最近说过什么」，也能去重。
                // 带上目标进程：拼音输入法的语音上文只取「注入进本进程」的
                // 短语，别的窗口说的内容不串进来。旧格式（没有后两列）仍可读。
                var line = DateTime.Now.ToString("HH:mm:ss") + "\t" + one;
                if (targetPid > 0)
                {
                    var app = "";
                    try { app = Process.GetProcessById(targetPid).ProcessName; }
                    catch { /* 进程可能已退出；名字不是必需的 */ }
                    line += "\t" + targetPid + "\t" + app;
                }
                line += "\n";
                File.AppendAllText(path, line, new UTF8Encoding(false));

                PruneOld();
            }
        }
        catch
        {
            // 故意吞掉。见方法注释。
        }
    }

    /// <summary>删掉超过 KeepDays 的整天文件。写入时顺带做，不额外起定时器。</summary>
    private static void PruneOld()
    {
        try
        {
            var cutoff = DateTime.Now.Date.AddDays(-KeepDays);
            foreach (var f in Directory.EnumerateFiles(Dir, "*.txt"))
            {
                var name = Path.GetFileNameWithoutExtension(f);
                if (DateTime.TryParse(name, out var day) && day < cutoff)
                {
                    try { File.Delete(f); } catch { /* 被占用就下次再删 */ }
                }
            }
        }
        catch
        {
            // 同上。
        }
    }
}