# WI.Speech.Tsf · TSF 文本服务（S1 spike）

> ⚠️ **已停用，不要注册。** 2026-12-02 实测：TIP 会被加载进每一个使用文本服务的进程
> （explorer / Edge / 各客户端都在内），一次“吞 Alt 抬键”的 bug 直接打瘫了整个桌面的
> 右键菜单、Alt 快捷键与截图热键。现行方案改用纯外部注入（UIA + SendInput），
> 见 [docs/SPEECH-GLOBAL.md](../../docs/SPEECH-GLOBAL.md) 第 15 节。
> 本目录保留仅为技术记录与将来重写时的参考。

把一段文本**直接写进焦点编辑上下文**（`ITfRange::SetText`），不经过剪贴板、不合成按键。

> 2026-12-02：已接入主程序。`SpeechScope=global`（默认）时，WI 在按住说话期间临时把输入配置切到本 TIP，
> 识别完成后经命名管道 `WI.Speech.Tsf.v2` 把文本交给它写入。自检命令：
> `wi speech tsf-status` / `wi speech tsf-write "文本" [--pid N]`（见 `tools/WI.Cli/SpeechCommand.cs`）。
这是方案 v4（`docs/SPEECH-GLOBAL.md`）里"上屏层"的唯一正解，目前处于 **S1 spike** 阶段：
只验证"能不能被激活 + 能不能写进目标应用"，**还没有接语音**。

## 目录

| 文件 | 作用 |
|---|---|
| `src/SpeechTsf.cpp` | TIP 本体：`ITfTextInputProcessorEx` + 键事件/焦点 sink + 编辑会话写入 + 管道线程 |
| `src/DllMain.cpp` | `DllGetClassObject` / `DllRegisterServer` / `DllUnregisterServer` |
| `src/SpeechTsf.h` | CLSID、profile GUID、LANGID、管道名 |
| `build.cmd` | 编译 x64 + x86（**ASCII only**，cmd 按 OEM 代码页解析） |
| `install.ps1` | **推荐入口**：把 DLL 装到 `%LOCALAPPDATA%\WI\tsf\<stamp>\` 稳定路径并注册（自动提权，保留 3 个版本） |
| `register.cmd` / `unregister.cmd` | 旧入口：直接从 `build\` 目录注册/反注册，**需要管理员** |
| `test/tsf-switch.ps1` | 查/切当前输入配置（`status` / `on` / `off`） |
| `test/feed-text.ps1` | 管道服务端：连上后发一行文本，打印 TIP 回执 |

身份常量（发布后不要改）：

- CLSID `{7A0F2C11-3B7D-4E52-9A61-1D2E4F8C7B90}`
- Profile `{6B1E9A74-2C58-4F03-8D6B-3A9F5E7C1D42}`，LANGID `0x0804`
- 管道 `\\.\pipe\WI.Speech.Tsf.v1`

## S1 步骤

```cmd
:: 1. 编译（无需管理员）
src\WI.Speech.Tsf\build.cmd

:: 2. 注册（必须是管理员终端）
src\WI.Speech.Tsf\register.cmd

:: 3. 看当前输入配置
powershell -ExecutionPolicy Bypass -File src\WI.Speech.Tsf\test\tsf-switch.ps1 status

:: 4. 切到我们的 profile（会话级）
powershell -ExecutionPolicy Bypass -File src\WI.Speech.Tsf\test\tsf-switch.ps1 on

:: 5. 在目标应用里点一个输入框，然后发一段文本
powershell -ExecutionPolicy Bypass -File src\WI.Speech.Tsf\test\feed-text.ps1 -Text "test 123"
```

回执含义：

| 回执 | 含义 |
|---|---|
| `OK <ms> <l> <t> <r> <b>` | 写入成功，末尾四个数是插入点的屏幕矩形（浮层锚点用） |
| `FAIL hr=0x........` | 编辑会话失败（只读文档、上下文被锁、应用不认 TSF） |
| `FAIL timeout` | 消息投递后 3 s 没有回执（宿主进程卡住） |
| `FAIL post` / `FAIL oom` | 内部错误 |

## 铁律（改动前必读）

这个 DLL 会被加载进**每一个**接受 TSF 输入的应用进程，它崩了会带走那个应用（用户丢未保存的工作）。所以：

1. 不联网、不录音、不建可见窗口、不写日志文件；
2. 所有 COM 调用包异常，**永不跨边界抛**；
3. `DllMain` 里不做有副作用的事；
4. 写入走一次编辑会话，耗时 < 5 ms；
5. 32/64 位各编一份（32 位应用只加载 32 位 TIP）。

## 已知限制

- 管理员权限运行的应用不会加载我们的 TIP（UIPI），与 Win+H 的边界相同；
- 密码框、锁屏、UAC 提示不可用；
- 未签名 DLL 在部分策略下会被拒绝加载。
