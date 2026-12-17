using System.Text;

namespace YY.Core.Diagnostics;

/// <summary>
/// 日志文件写入器：**带字节上限**，超了就滚动成 <c>.1</c>。
///
/// ── 为什么必须有上限 ────────────────────────────────────
/// WI 曾经是纯 append、永不裁剪：同一个异常在每次布局重试里都打一遍，
/// 半天就把日志写到 **849 MB**。两个后果都很实际：
///   · 磁盘白占近 1 GB；
///   · 查问题时 tail 出来全是同一条异常的堆栈尾巴，**异常标题被挤出窗口**。
///
/// ── 三条行为约定 ───────────────────────────────────────
/// 1. 追加前先看当前大小，超过 <c>maxBytes</c> 就把主文件改名成 <c>&lt;path&gt;.1</c>
///    （覆盖上一份备份），再从空的开始写 —— 只保留一份备份，不会无限增殖；
/// 2. **自愈**：启动时如果发现历史文件已经大得离谱（&gt; 4 × maxBytes），
///    只保留尾部 <c>trimKeepsBytes</c>（默认 1 MB，从行首对齐）并重写；
/// 3. 永不抛异常：日志实现出错绝不能拖垮主流程。
/// </summary>
public sealed class LogFile
{
    private readonly string _path;
    private readonly long _maxBytes;
    private readonly long _trimKeepsBytes;

    private readonly object _gate = new();

    /// <summary>已经写进主文件的字节数（UTF-8 计）。用于避免每次写都去 stat 文件。</summary>
    private long _written;

    public LogFile(string path, long maxBytes = 8L * 1024 * 1024, long trimKeepsBytes = 1L * 1024 * 1024)
    {
        _path = path;
        _maxBytes = maxBytes <= 0 ? 8L * 1024 * 1024 : maxBytes;
        _trimKeepsBytes = Math.Max(0, Math.Min(trimKeepsBytes, _maxBytes));

        lock (_gate)
        {
            try
            {
                Open();
            }
            catch
            {
                // 连打开都失败也不能挡启动
                _written = FaceValue();
            }
        }
    }

    public string Path => _path;

    public long MaxBytes => _maxBytes;

    /// <summary>当前主文件字节数（测试与自检用）。</summary>
    public long WrittenBytes
    {
        get
        {
            lock (_gate)
            {
                return _written;
            }
        }
    }

    /// <summary>追加一行。格式 <c>HH:mm:ss.fff [Level] 消息</c>。</summary>
    public void Append(LogLevel level, string msg)
    {
        lock (_gate)
        {
            try
            {
                if (_written >= _maxBytes)
                {
                    Rotate();
                }

                var line = DateTime.Now.ToString("HH:mm:ss.fff")
                           + " [" + level + "] " + msg
                           + Environment.NewLine;

                File.AppendAllText(_path, line);

                _written += Encoding.UTF8.GetByteCount(line);
            }
            catch
            {
                // 日志失败不影响主流程
            }
        }
    }

    // ── 内部 ──

    private void Open()
    {
        var dir = System.IO.Path.GetDirectoryName(_path);

        if (!string.IsNullOrEmpty(dir))
        {
            Directory.CreateDirectory(dir);
        }

        if (!File.Exists(_path))
        {
            File.WriteAllText(_path, string.Empty);
            _written = 0;
            return;
        }

        var len = new FileInfo(_path).Length;

        // 自愈：历史遗留的超大文件只留尾部
        if (len > _maxBytes * 4)
        {
            TrimTail();
            len = new FileInfo(_path).Length;
        }

        _written = len;
    }

    /// <summary>滚动：主文件 → <c>.1</c>（覆盖上一份），然后重新开始。</summary>
    private void Rotate()
    {
        try
        {
            if (File.Exists(_path))
            {
                File.Move(_path, _path + ".1", overwrite: true);
            }

            File.WriteAllText(_path, string.Empty);
        }
        catch
        {
            // 滚动失败就把计数清零继续写 —— 宁可文件大一点，也不要丢掉后续日志
        }

        _written = FaceValue();
    }

    /// <summary>只保留尾部若干字节（从行首对齐），并原地重写。</summary>
    private void TrimTail()
    {
        try
        {
            var len = new FileInfo(_path).Length;
            var keep = (int)Math.Min(_trimKeepsBytes, len);
            var start = Math.Max(0, len - keep);

            string tail;

            using (var fs = new FileStream(_path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            {
                fs.Seek(start, SeekOrigin.Begin);

                var buf = new byte[keep];
                var read = fs.Read(buf, 0, keep);
                tail = Encoding.UTF8.GetString(buf, 0, read);
            }

            // 起点可能落在某个多字节字符/一行的中间：跳到第一个换行之后
            if (start > 0)
            {
                var nl = tail.IndexOf('\n');
                tail = nl >= 0 && nl + 1 < tail.Length ? tail[(nl + 1)..] : string.Empty;
            }

            File.WriteAllText(_path, tail);
        }
        catch
        {
            // 自愈失败就继续用原文件（等下一次滚动处理）
        }
    }

    private long FaceValue()
    {
        try
        {
            return File.Exists(_path) ? new FileInfo(_path).Length : 0;
        }
        catch
        {
            return 0;
        }
    }
}
