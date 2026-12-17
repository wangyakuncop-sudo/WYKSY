# 语脉（Yumai）

Windows 中文输入法 + 全局语音输入，两者合二为一。
**语音说的词自动进输入法的个人词库** —— 说过的词，打字更靠前。

## 名字

**语脉** = 语音 + 文字两条脉络。口说为语、手打为文，同属一条输入之路；
英文代号 `Yumai`。沿用「脉点」的「脉」字。

## 是什么

| 形态 | 程序 | 作用 |
|---|---|---|
| TSF 输入法 | `mo_ime_vNN.dll`（`build/`） | 拼音输入：整句输入、简拼、模糊音、个人词库、AI 重排、语言栏 |
| 语音输入 | `YY.exe`（`dist/`） | **长按 ↑ 说话**，识别结果写进当前焦点输入框，任何应用都可用 |
| CLI | `mo_cli.exe` / `yy.exe` | 自检、调试、与真机同构的输入回放 |

## 融合点（为什么合在一起）

```
长按 ↑ 说话 ──► YY 识别 ──► %LOCALAPPDATA%\YY\phrases\YYYY-MM-DD.txt
                                    │
                                    ▼  python tools/voice_to_dict.py
                    %APPDATA%\MoIME\user.mo（个人词库）
                                    │
                                    ▼
                         TSF 输入法加载 —— 说过的词打字更靠前
```

- **语音不接管注入**：注入仍走 YY 的 UIA/EM_REPLACESEL（覆盖全窗口、三级降级）。
  不把 TSF 注入接进来 —— 浏览器/Electron/游戏不吃 TSF，接进来会让语音变弱。
- **桥接脚本离线跑**：不能放 DLL 里（DLL 被加载进每个输入框应用，每个实例读日志
  写 user.mo 会重复加权 + 互相覆盖）。
- **只收确认写入的**：phrases 目录只在「已成功写进输入框」之后才记 —— 识别出来
  但没写进输入框的，不算说过。
- **热键保持 YY 的 `长按 ↑`**：`%LOCALAPPDATA%\YY\settings.json` 的
  `SpeechHotKey` 不动（`Shift+↑` 等组合键放行，不影响 Puck）。

## 目录

```
src/
  engine/      拼音引擎：音节、切分、词库查询、候选、整句 DP（C++，纯函数）
  tsf/         TSF 前端：按键拦截、组合串、语言栏、编辑 sink（C++/COM）
  ai/          AI 重排：接 SRF 业务层 + TSF 读上文（C++）
  ui/          Direct2D 候选窗（C++）
  voice/       语音输入（C# / .NET）：
    YY.Core            纯逻辑：VAD、ASR 协议、结束判定、WAV、设置
    YY.Interop         Win32/COM：WASAPI 采集、热键、UIA 文本注入、托盘
    YY.Speech.Local    本地流式识别（sherpa-onnx）
    YY.App             托盘宿主（长按 ↑ 说话）
    YY.Cli             命令行自检（mic / asr / voice）
third_party/
  srf/          AI 重排业务层（SRF core 的 model/runtime/logic，零 librime 依赖）
  llama.cpp     Suzu 推理的 llama.cpp 封装（已剔除 .git / models / docs）
data/           词库源数据（mo.mo / word.mo / *.tsv）
tests/          输入法 C++ 测试（596 项） + 语音 C# 测试（88 项）
tools/          mo_cli / mo_reg / build_dict / voice_to_dict.py 等
docs/           STATUS / ARCHITECTURE / 个人词库与使用记录（含全部踩坑）
```

## 构建

```bat
python build.py --ver 2            :: 输入法（CMake + Ninja + MSVC），596 项测试
build.cmd build YY.sln -c Release  :: 语音（.NET 10）
build.cmd run --project tests\YY.Core.Tests -c Release   :: 语音 88 项测试
```

- **只支持 Windows**：MSVC + Windows SDK + Ninja（build.py 已自动定位）。
- 输入法：`python build.py --ver N`，产物 `build/mo_ime_vN.dll` + `install_vN.bat`。
- 语音：`build.cmd build YY.sln -c Release`，产物 `src\voice\YY.App\bin\x64\Release\net10.0-windows\YY.dll`
  和 `YY.Cli`（`yy.dll`），发布用 `publish.cmd`。

## 自测

| 套件 | 项数 | 覆盖 |
|---|---|---|
| `mo_engine_test` | 324 | 音节 / 词库 / 候选 / 整句 / 用户词 / 索引 |
| `mo_key_safety` | 149 | 按键安全阀 / Test-Down 一致 / 小键盘 / 预编辑不缩水 |
| `mo_test` | 73 | 词库加载 / 拼音切分 |
| `mo_candwin_test` | 22 | 候选窗离屏渲染 |
| `mo_ai_test` | 16 | AI 重排 |
| `mo_lang_bar_test` | 12 | 语言栏 |
| `YY.Core.Tests` | 88 | VAD / ASR 协议 / 文本拼接 / WAV / 设置 / 架构约束 |

## 数据目录（**没改名**）

| 数据 | 路径 | 说明 |
|---|---|---|
| 输入法设置 | `%APPDATA%\MoIME\settings.ini` | `ai_rerank` / `page_size` 等 |
| 个人词库 | `%APPDATA%\MoIME\user.mo`（+`.bak`） | 打字学到的词 + 语音喂的词 |
| 输入法日志 | `build\mo_ime.log` | 运行时日志 |
| 语音设置 | `%LOCALAPPDATA%\YY\settings.json` | `SpeechHotKey: Up`（**不改**） |
| 语音短语 | `%LOCALAPPDATA%\YY\phrases\YYYY-MM-DD.txt` | **只收已成功写进输入框的** |

> 目录沿用 `MoIME` / `YY`，是为了不丢你已攒的词库与设置 —— **改的是显示名称（语脉），
> 不是数据目录**。CLSID 也没改，因此注册表不需要重注册。

## 已知尚未做的（可选）

- SRF 的「候选生成」「两阶段」还没接（简拼/混合输入的收益主要在这）。
- AI 重排默认开（`ai_rerank = 1`）—— 已接上 TSF 宿主上文（同进程读光标前 64 字），真机首选正确。
