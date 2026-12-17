using System.Diagnostics;
using System.Net.Http.Headers;
using System.Text;
using YY.Core.Config;
using YY.Core.Diagnostics;
using YY.Core.Speech;
using YY.Interop;
using YY.Speech.Local;

namespace YY.Cli;

/// <summary>
/// 语音识别链路验证：千帆 POST /v2/app/instance/vop_asr 整段识别 —— 与 YY.App 的主通道同一条。
///
/// 存在的理由：只看代码看不出来的事有三处 ——
/// ① 这把 Key 到底能不能调语音接口；
/// ② 账号下有没有可用的 app_id（留空时自动取第一个）；
/// ③ 真实音频送上去要多久、返回什么文本。
/// 所以先用 yy mic --out 录一段，再拿这段 WAV 把这三件事一次问清楚。
/// </summary>
internal static class AsrCommand
{
    public static int Run(string[] args)
    {
        Console.OutputEncoding = Encoding.UTF8;

        var positional = CliArgs.Positionals(args);
        var sub = positional.FirstOrDefault();

        return sub switch
        {
            "qa" => RunAsync(() => QianfanAsync(args, positional.Skip(1).FirstOrDefault())).GetAwaiter().GetResult(),
            "diag" => RunAsync(() => DiagAsync(args)).GetAwaiter().GetResult(),
            _ => Usage(),
        };
    }

    private static int Usage()
    {
        Console.Error.WriteLine("用法：");
        Console.Error.WriteLine("  yy asr qa <wav> [--app <app_id>] [--key K]");
        Console.Error.WriteLine("      整段识别一段 WAV，打印耗时与文本");
        Console.Error.WriteLine("  yy asr diag [--key K] [--app <app_id>] [--wav <wav>]");
        Console.Error.WriteLine("      体检：Key 是否有效 / 账号下有没有应用 / 语音接口能否调通");
        Console.Error.WriteLine("Key 来源（依次）：--key → 环境变量 YY_ASR_KEY → " + YyPaths.SecretsPath);
        return 2;
    }

    private static async Task<int> RunAsync(Func<Task<int>> body)
    {
        try
        {
            return await body().ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine("异常：" + ex.Message);
            return 1;
        }
    }

    /// <summary>yy asr qa &lt;wav&gt; —— 走千帆 vop_asr 整段识别（与 YY.App 主通道一致）。</summary>
    private static async Task<int> QianfanAsync(string[] args, string? path)
    {
        if (path is null || !File.Exists(path))
        {
            Console.Error.WriteLine("找不到 WAV：" + (path ?? "(未给出)") + "（用法：yy asr qa <wav> [--app <app_id>] [--key K]）");
            return 2;
        }

        if (!TryGetKey(args, out var key))
        {
            return 2;
        }

        WavPcm wav;

        try
        {
            wav = WavPcm.Load(path).ToRealtimeFormat();
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine("读 WAV 失败：" + ex.Message);
            return 2;
        }

        var pcm = wav.Pcm16;
        Console.WriteLine("音频：" + path);
        Console.WriteLine("PCM：" + pcm.Length + " 字节（" + wav.SampleRate + " Hz，" + wav.DurationMs + " ms）");

        using var asr = new QianfanAsr(key);

        string? appId;

        try
        {
            appId = await ResolveAppIdAsync(asr, args).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine("取 app_id 失败：" + ex.Message);

            if (!await ReportKeyInvalidAsync(key).ConfigureAwait(false))
            {
                Console.Error.WriteLine("（先跑 yy asr diag 看是 Key、应用还是接口的问题）");
            }

            return 1;
        }

        if (string.IsNullOrWhiteSpace(appId))
        {
            // /v2/apps 回空列表有两种成因：Key 无效（服务端回错误体）与账号下真的没有应用。
            if (await ReportKeyInvalidAsync(key).ConfigureAwait(false))
            {
                return 2;
            }

            Console.Error.WriteLine("账号下没有可用应用（/v2/apps 为空），用 --app 指定一个 app_id");
            return 2;
        }

        var sw = Stopwatch.StartNew();
        string text;

        try
        {
            text = await asr.TranscribeAsync(appId, pcm).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            // Key 无效时服务端回的错误体不是识别结果，上面的异常信息可能只是 JSON 解析失败，
            // 所以再打一次 /v2/apps 的状态码，把"Key 无效"和"识别本身失败"分开。
            Console.Error.WriteLine("识别失败：" + ex.Message);

            if (!await ReportKeyInvalidAsync(key).ConfigureAwait(false))
            {
                Console.Error.WriteLine("（先跑 yy asr diag 看是 Key、应用还是接口的问题）");
            }

            return 1;
        }

        sw.Stop();

        Console.WriteLine("耗时：" + sw.ElapsedMilliseconds + " ms");
        Console.WriteLine("文本：" + (text.Length > 0 ? text : "（空）"));

        return text.Length > 0 ? 0 : 1;
    }

    /// <summary>
    /// 诊断这把 Key 到底卡在哪一层：**能调大模型 ≠ 能调语音**。
    ///
    /// 三步：① Key 本身有没有效（GET /v2/apps 的状态码）→ ② 账号下有没有可用应用
    /// → ③ 语音接口能不能调通（默认送 1 秒静音样本；给了 --wav 就送真实录音）。
    /// 每一步失败的原因不同，处理方式也不同，所以分开打。
    /// </summary>
    private static async Task<int> DiagAsync(string[] args)
    {
        if (!TryGetKey(args, out var key))
        {
            return 2;
        }

        Console.WriteLine();

        // ① 这把 Key 本身有没有效：打一次 /v2/apps，只看状态码（绝不打印 Key）。
        var keyStatus = await ProbeKeyStatusAsync(key).ConfigureAwait(false);
        var keyInvalid = keyStatus.StartsWith("401") || keyStatus.StartsWith("403");
        var keyReachable = keyStatus.StartsWith("2");
        Console.WriteLine("① Key 有效性（GET /v2/apps）：" + keyStatus);

        using var asr = new QianfanAsr(key);

        // ② 账号下有没有可用应用
        IReadOnlyList<(string Id, string Name)> apps = Array.Empty<(string, string)>();
        string? appsError = null;

        if (keyInvalid)
        {
            Console.WriteLine("② 应用列表（/v2/apps）：跳过（Key 无效）");
        }
        else
        {
            try
            {
                apps = await asr.ListAppsAsync().ConfigureAwait(false);
                Console.WriteLine("② 应用列表（/v2/apps）：" + apps.Count + " 个");

                foreach (var (id, name) in apps.Take(5))
                {
                    Console.WriteLine("     " + id + "  " + name);
                }
            }
            catch (Exception ex)
            {
                appsError = ex.Message;
                Console.WriteLine("② 应用列表（/v2/apps）：失败 —— " + ex.Message);
            }
        }

        var appId = CliArgs.Value(args, "--app");
        var appSource = "--app";

        if (string.IsNullOrWhiteSpace(appId))
        {
            appId = YySettingsStore.Load().SpeechAppId;
            appSource = "settings.json 的 SpeechAppId";
        }

        if (string.IsNullOrWhiteSpace(appId))
        {
            appId = apps.FirstOrDefault().Id;
            appSource = "/v2/apps 第一个";
        }

        var appOk = appId is not null;
        Console.WriteLine("   app_id：" + (appOk ? appId : "（没有）") + "（来源：" + (appOk ? appSource : "无") + "）");

        // ③ 语音接口能不能调通：默认送 1 秒静音样本；给了 --wav 就送真实录音（更有说服力）。
        var asrOk = false;
        var asrDetail = "跳过（前置步骤没过）";
        var sample = "—";

        if (keyInvalid || appId is null)
        {
            // 前置步骤没过，不再往下打
        }
        else
        {
            var wavPath = CliArgs.Value(args, "--wav");
            byte[] pcm;

            if (!string.IsNullOrWhiteSpace(wavPath) && File.Exists(wavPath))
            {
                var wav = WavPcm.Load(wavPath).ToRealtimeFormat();
                pcm = wav.Pcm16;
                sample = wavPath + "（" + wav.DurationMs + " ms）";
            }
            else
            {
                if (!string.IsNullOrWhiteSpace(wavPath))
                {
                    Console.Error.WriteLine("找不到 --wav 指定的文件：" + wavPath + "（改用静音样本）");
                }

                pcm = new byte[AsrProtocol.DefaultSampleRate * 2];
                sample = "1 秒静音样本（用 --wav 传真实录音更有说服力）";
            }

            var sw = Stopwatch.StartNew();

            try
            {
                var text = await asr.TranscribeAsync(appId, pcm).ConfigureAwait(false);
                sw.Stop();
                asrOk = true;
                asrDetail = "成功（" + sw.ElapsedMilliseconds + " ms），文本：" + (text.Length > 0 ? text : "（空）");
            }
            catch (Exception ex)
            {
                sw.Stop();
                asrDetail = "失败（" + sw.ElapsedMilliseconds + " ms）—— " + ex.Message;
            }
        }

        Console.WriteLine("③ 语音接口（POST /v2/app/instance/vop_asr，样本：" + sample + "）：" + asrDetail);

        // ④ 本地流式模型（可选）：只影响 YY.App 的预览/兜底，与云端识别无关
        var modelDir = ModelLocator.Find();
        Console.WriteLine("④ 本地流式模型（可选）：" + (modelDir is null
            ? "未就绪（" + ModelLocator.DefaultDir + " 缺文件）"
            : "已就绪（" + modelDir + "）"));

        Console.WriteLine();
        Console.WriteLine("── 结论 ──");

        if (keyInvalid)
        {
            Console.WriteLine("  Key 本身失效 / 被吊销 / 不属于本账号 → 换一把 Key（--key、环境变量 YY_ASR_KEY，或写进 secrets.bin）。");
            return 1;
        }

        if (!keyReachable)
        {
            Console.WriteLine("  千帆接口没有正常应答（" + keyStatus + "）→ 先查网络 / 代理，再重试。");
            return 1;
        }

        if (!appOk)
        {
            Console.WriteLine(appsError is null
                ? "  Key 有效，但账号下没有可用应用 → 去千帆控制台建一个应用，或用 --app 指定已有的 app_id。"
                : "  Key 有效，但取应用列表失败（" + appsError + "）→ 稍后重试，或用 --app 直接指定 app_id。");
            return 1;
        }

        if (!asrOk)
        {
            Console.WriteLine("  Key 有效、应用也在，但语音接口没调通：");
            Console.WriteLine("  · 样本是静音/过短被拒属正常 —— 用 yy mic 5 --out mic.wav 录一段，再跑 yy asr diag --wav mic.wav。");
            Console.WriteLine("  · 真实录音也报错：去控制台确认该应用已开通「语音识别」能力（vop_asr）。");
            return 1;
        }

        Console.WriteLine("  全部通过，可以直接跑 yy asr qa <wav>。");
        return 0;
    }

    /// <summary>只取状态码：401/403 = Key 本身无效；200 = Key 有效。</summary>
    private static async Task<string> ProbeKeyStatusAsync(string key)
    {
        try
        {
            using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(20) };
            using var request = new HttpRequestMessage(HttpMethod.Get, "https://qianfan.baidubce.com/v2/apps");
            request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", key);

            using var response = await http.SendAsync(request).ConfigureAwait(false);
            return (int)response.StatusCode + " " + response.StatusCode;
        }
        catch (Exception ex)
        {
            return "请求失败：" + ex.Message;
        }
    }

    /// <summary>失败时补一句"是不是 Key 的问题"：只打状态码，不打 Key。Key 无效返回 true。</summary>
    private static async Task<bool> ReportKeyInvalidAsync(string key)
    {
        var status = await ProbeKeyStatusAsync(key).ConfigureAwait(false);

        if (!status.StartsWith("401") && !status.StartsWith("403"))
        {
            return false;
        }

        Console.Error.WriteLine("原因：Key 无效（GET /v2/apps 返回 " + status + "）。");
        return true;
    }

    /// <summary>app_id：--app → settings.json 的 SpeechAppId → /v2/apps 第一个。</summary>
    private static async Task<string?> ResolveAppIdAsync(QianfanAsr asr, string[] args)
    {
        var explicitApp = CliArgs.Value(args, "--app");

        if (!string.IsNullOrWhiteSpace(explicitApp))
        {
            Console.WriteLine("app_id：" + explicitApp + "（来源：--app）");
            return explicitApp;
        }

        var settingsApp = YySettingsStore.Load().SpeechAppId;

        if (!string.IsNullOrWhiteSpace(settingsApp))
        {
            Console.WriteLine("app_id：" + settingsApp + "（来源：settings.json 的 SpeechAppId）");
            return settingsApp;
        }

        var apps = await asr.ListAppsAsync().ConfigureAwait(false);
        Console.WriteLine("应用数：" + apps.Count + "（来源：/v2/apps）");

        foreach (var (id, name) in apps.Take(5))
        {
            Console.WriteLine("  " + id + "  " + name);
        }

        var first = apps.FirstOrDefault().Id;

        if (string.IsNullOrWhiteSpace(first))
        {
            return null;
        }

        Console.WriteLine("app_id：" + first + "（来源：/v2/apps 第一个）");
        return first;
    }

    /// <summary>取 Key 并打印来源（只打掩码，绝不打印原文）。取不到返回 false。</summary>
    private static bool TryGetKey(string[] args, out string key)
    {
        var (resolved, source) = ResolveKey(CliArgs.Value(args, "--key"));

        if (resolved is null)
        {
            key = string.Empty;
            Console.Error.WriteLine("没有可用的 API Key（依次尝试：--key → 环境变量 YY_ASR_KEY → " + YyPaths.SecretsPath + "）");
            return false;
        }

        key = resolved;
        Console.WriteLine("Key ：" + Log.MaskKey(key) + "（来源：" + source + "）");
        return true;
    }

    /// <summary>Key 来源：显式 --key → 环境变量 YY_ASR_KEY → <see cref="YySecretStore"/>。</summary>
    private static (string? Key, string Source) ResolveKey(string? explicitKey)
    {
        if (!string.IsNullOrWhiteSpace(explicitKey))
        {
            return (explicitKey.Trim(), "--key");
        }

        var env = Environment.GetEnvironmentVariable("YY_ASR_KEY");

        if (!string.IsNullOrWhiteSpace(env))
        {
            return (env.Trim(), "环境变量 YY_ASR_KEY");
        }

        try
        {
            // Core 不引用 Win32：DPAPI 由宿主注入（与 YY.App 同一套装配）。
            YySecretStore.Protect = plain => CryptProtect.Protect(Encoding.UTF8.GetString(plain));
            YySecretStore.Unprotect = cipher => Encoding.UTF8.GetBytes(CryptProtect.Unprotect(cipher) ?? string.Empty);

            var key = YySecretStore.Load().FirstKey();

            return string.IsNullOrWhiteSpace(key)
                ? (null, "YySecretStore（未配置）")
                : (key, "YySecretStore（" + YyPaths.SecretsPath + "）");
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine("读取已保存密钥失败：" + ex.GetType().Name);
            return (null, "YySecretStore（读取失败）");
        }
    }
}
