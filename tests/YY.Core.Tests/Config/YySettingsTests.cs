using YY.Core.Config;

namespace YY.Core.Tests.Config;

/// <summary>
/// YY 语音设置的归一化。这些值写坏了后果很实在：
/// 热键写成一个裸字母会让 RegisterHotKey 去全局注册「Q」，
/// 本地识别档位写错会让预览/兜底行为跑偏，所以必须有单测兜着。
/// </summary>
[TestGroup("语音设置")]
public sealed class YySettingsTests
{
    [Test]
    public void DefaultsMatchProduct()
    {
        var s = new YySettings();

        Assert.Equal("Up", s.SpeechHotKey, "默认长按 ↑（2026-12-12 起；带修饰键的方向键钩子放行，不与 Puck 的 Shift+↑ 冲突）");
        Assert.Equal(YySettings.DefaultSpeechHotKey, s.SpeechHotKey);
        Assert.Equal("preview", s.SpeechLocalAsr, "默认开预览（实现缺失时自动退回只有云端）");
        Assert.True(s.SpeechLocalPreview, "preview 档的预览开关应为真");
        Assert.True(s.SpeechSkipFullscreen, "全屏窗口默认跳过，否则切输入法会让游戏掉帧");
        Assert.True(s.SpeechEnabled);
        Assert.True(s.SpeechEchoCancellation, "默认开回声消除 + 噪声抑制");
        Assert.True(s.SpeechVoiceGate, "默认开语音活动门，底噪不送识别");
        Assert.True(s.SpeechOverlay, "默认显示浮层（按住说话时在光标旁弹出）");
        Assert.True(s.SpeechAutoDictSync, "默认自动同步语音词库（可在托盘关闭，手动同步仍可用）");
        Assert.False(s.AutoStart, "自启默认关，由用户自己开");
        Assert.Equal("", s.SpeechAppId, "留空 = 自动取 /v2/apps 里的第一个应用");
    }

    [Test]
    public void LocalAsrModeDefaultsToPreviewAndRejectsJunk()
    {
        var s = new YySettings();
        Assert.Equal("preview", s.SpeechLocalAsr, "默认开预览（实现缺失时自动退回只有云端）");

        s.SpeechLocalAsr = "OFF";
        s.Normalize();
        Assert.Equal("off", s.SpeechLocalAsr, "大小写不敏感");

        s.SpeechLocalAsr = "fallback";
        s.Normalize();
        Assert.Equal("fallback", s.SpeechLocalAsr);

        foreach (var junk in new[] { "", "  ", "on", "preview2", "本地" })
        {
            s.SpeechLocalAsr = junk;
            s.Normalize();
            Assert.Equal("preview", s.SpeechLocalAsr, "认不出的值必须回默认，不能原样落盘");
        }

        Assert.Equal("off", YySettings.NormalizeSpeechLocalAsr(" Off "), "静态入口同样大小写不敏感、去空白");
        Assert.Equal("preview", YySettings.NormalizeSpeechLocalAsr(null), "null 回默认");
    }

    [Test]
    public void LocalPreviewOnlyInPreviewMode()
    {
        Assert.True(new YySettings { SpeechLocalAsr = "preview" }.SpeechLocalPreview);
        Assert.False(new YySettings { SpeechLocalAsr = "fallback" }.SpeechLocalPreview, "fallback 只兜底、不预览");
        Assert.False(new YySettings { SpeechLocalAsr = "off" }.SpeechLocalPreview);
    }

    [Test]
    public void HoldKeyPresetsSurviveNormalize()
    {
        foreach (var preset in new[]
                 {
                     "Up", "ArrowUp", "Right", "Left", "ArrowRight", "ArrowLeft",
                     "RightShift", "LeftShift", "Shift",
                     "RightAlt", "LeftAlt", "Alt", "Ctrl", "Control",
                     "Ctrl+Alt+Space", "Ctrl+Shift+Space", "Ctrl+Alt+Y", "Alt+1",
                 })
        {
            var s = new YySettings { SpeechHotKey = preset };
            s.Normalize();

            Assert.Equal(preset, s.SpeechHotKey, "合法热键不应被改写");
        }
    }

    [Test]
    public void BareLetterHotKeyFallsBackToDefault()
    {
        foreach (var bad in new[] { "Q", "", "   ", "Shift+Q", "Win+X", "不是键" })
        {
            var s = new YySettings { SpeechHotKey = bad };
            s.Normalize();

            Assert.Equal(YySettings.DefaultSpeechHotKey, s.SpeechHotKey,
                "非法热键必须回落，否则会被当成裸键全局注册");
        }
    }

    [Test]
    public void NormalizeAppliesAllSpeechFields()
    {
        var s = new YySettings
        {
            SpeechHotKey = "RightAlt",
            SpeechLocalAsr = "FALLBACK",
            SpeechAppId = "  app-123  ",
        };

        s.Normalize();

        Assert.Equal("RightAlt", s.SpeechHotKey);
        Assert.Equal("fallback", s.SpeechLocalAsr);
        Assert.Equal("app-123", s.SpeechAppId, "app_id 前后空白要去掉");

        var broken = new YySettings
        {
            SpeechHotKey = "Q",
            SpeechLocalAsr = "nonsense",
            SpeechAppId = null!,
        };

        broken.Normalize();

        Assert.Equal(YySettings.DefaultSpeechHotKey, broken.SpeechHotKey);
        Assert.Equal(YySettings.DefaultSpeechLocalAsr, broken.SpeechLocalAsr);
        Assert.Equal("", broken.SpeechAppId, "null 要收敛成空串，不能原样落盘");
    }

    /// <summary>
    /// Save/Load 往返：Protect/Unprotect 注入恒等变换（明文 JSON 落盘）。
    ///
    /// ⚠️ 这条用例会临时读写 <c>%LOCALAPPDATA%\YY\secrets.bin</c>：
    /// 原文件先备份，finally 里原样还原（原本不存在就删掉），
    /// 绝不能把用户真实存着的密钥弄丢。用的是假 Key，不涉及任何真实凭据。
    /// </summary>
    [Test]
    public void SecretStoreRoundTripsWithIdentityProtect()
    {
        var path = YyPaths.SecretsPath;
        var existed = File.Exists(path);
        var backup = existed ? File.ReadAllBytes(path) : null;

        try
        {
            YySecretStore.Protect = b => b;
            YySecretStore.Unprotect = b => b;

            var store = new YySecretStore
            {
                AsrKeys = new List<string> { "", "   ", "fake-asr-key-b", "fake-asr-key-c" },
            };

            Assert.True(store.Save(), "注入了 Protect 就该写成功");
            Assert.True(File.Exists(path), "secrets.bin 应该已经落盘");

            var loaded = YySecretStore.Load();

            Assert.SequenceEqual(store.AsrKeys, loaded.AsrKeys, "恒等变换下往返必须逐条一致");
            Assert.Equal(4, loaded.AsrKeys.Count);
            Assert.Equal("fake-asr-key-b", loaded.FirstKey(), "FirstKey 取第一条**有效**（跳过空串与纯空白）");

            Assert.Equal("fake-asr-key-a",
                new YySecretStore { AsrKeys = new List<string> { "  fake-asr-key-a  " } }.FirstKey(),
                "FirstKey 要去前后空白");
            Assert.True(new YySecretStore().FirstKey() is null, "没有 Key 时返回 null");
        }
        finally
        {
            YySecretStore.Protect = null;
            YySecretStore.Unprotect = null;

            if (existed)
            {
                File.WriteAllBytes(path, backup!);
            }
            else if (File.Exists(path))
            {
                File.Delete(path);
            }

            var tmp = path + ".tmp";
            if (File.Exists(tmp))
            {
                File.Delete(tmp);
            }
        }
    }

    /// <summary>没注入加密实现时：拒绝写、回空读，且一个字节都不碰 secrets.bin。</summary>
    [Test]
    public void SecretStoreWithoutInjectedCryptoIsInert()
    {
        var path = YyPaths.SecretsPath;
        var before = File.Exists(path) ? new FileInfo(path).Length : -1;

        try
        {
            YySecretStore.Protect = null;
            YySecretStore.Unprotect = null;

            Assert.False(new YySecretStore { AsrKeys = new List<string> { "fake-asr-key" } }.Save(),
                "没注入 Protect 就必须拒绝写入（否则明文密钥会落盘）");

            var loaded = YySecretStore.Load();

            Assert.Equal(0, loaded.AsrKeys.Count, "没注入 Unprotect 就回空，不能去解密文件");
            Assert.True(loaded.FirstKey() is null);

            var after = File.Exists(path) ? new FileInfo(path).Length : -1;
            Assert.Equal(before, after, "这条用例不该碰 secrets.bin");
        }
        finally
        {
            YySecretStore.Protect = null;
            YySecretStore.Unprotect = null;
        }
    }

    [Test]
    public void YyPathsAllLiveUnderLocalAppDataYy()
    {
        var root = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "YY");

        Assert.Equal(root, YyPaths.RootDir);
        Assert.Equal("YY", Path.GetFileName(YyPaths.RootDir), "数据根目录名必须是 YY（与 WI 同机共存时互不覆盖）");
        Assert.True(Path.IsPathFullyQualified(YyPaths.RootDir), "必须是绝对路径");

        Assert.Equal(Path.Combine(root, "settings.json"), YyPaths.SettingsPath);
        Assert.Equal(Path.Combine(root, "secrets.bin"), YyPaths.SecretsPath);
        Assert.Equal(Path.Combine(root, "logs", "yy.log"), YyPaths.LogPath);
        Assert.Equal(Path.Combine(root, "models", "asr-zh"), YyPaths.ModelsDir);

        foreach (var p in new[] { YyPaths.SettingsPath, YyPaths.SecretsPath, YyPaths.LogPath, YyPaths.ModelsDir })
        {
            Assert.True(p.StartsWith(root + Path.DirectorySeparatorChar, StringComparison.Ordinal),
                "所有路径都必须落在 %LOCALAPPDATA%\\YY 之下：" + p);

            var relative = p[(root.Length + 1)..];
            var strayWi = relative
                .Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)
                .Any(seg => seg.Equals("WI", StringComparison.OrdinalIgnoreCase));

            Assert.False(strayWi, "隔离铁律：路径里不许出现 WI：" + p);
        }
    }
}
