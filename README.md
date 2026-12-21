# 语脉（Yumai）

Windows 中文输入法 + 全局语音输入，两者合二为一。
**语音说的词自动进输入法的个人词库** —— 说过的词，打字更靠前。

> **当前状态（2026-12-22）**：当前安装版本为 v12；输入法、语音输入、双向词库联动、
> 热词刷新与本地识别均已跑通，候选池上限恢复为 100。测试共 **782 项全绿**
>（C++ 681 + Python 10 + C# 91）。

## 先看哪里

| 想了解 | 文档 |
|---|---|
| 功能、当前进度与历史坑 | [docs/STATUS.md](docs/STATUS.md) |
| 分层、词库格式、语音联动链路 | [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) |
| 安装、重启生效、排障 | [docs/INSTALL.md](docs/INSTALL.md) |
| 从迁移到 v10 的完整工程记录 | [docs/个人词库与使用记录.md](docs/个人词库与使用记录.md) |
| 第三方组件、词库与模型许可 | [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) |

## 名字

**语脉** = 语音 + 文字两条脉络。口说为语、手打为文，同属一条输入之路；
英文代号 `Yumai`。沿用「脉点」的「脉」字。

## 是什么

| 形态 | 程序 | 作用 |
|---|---|---|
| TSF 输入法 | `mo_ime_vNN.dll`（`build/`） | 拼音输入：整句输入、简拼、模糊音、个人词库、AI 重排（默认开启）、语言栏 |
| 语音输入 | `YY.exe`（`dist/`） | **长按 ↑ 说话**，识别结果写进当前焦点输入框，任何应用都可用 |
| CLI | `mo_cli.exe` / `yy.exe` | 自检、调试、与真机同构的输入回放 |

输入法切到语脉后，用 `Shift` 在中/英模式间切换；上次模式会记在 `settings.ini` 的
`last_ascii`（1=英文，0=中文）。首次使用若敲字母仍是原文，先按一次 `Shift`。

## 融合点（为什么合在一起）

```
长按 ↑ 说话 ──► YY 识别 ──► %LOCALAPPDATA%\YY\phrases\YYYY-MM-DD.txt
                                    │
                                    ▼  YY 托盘/定时 → mo_dict_sync.exe（原生，幂等）
                    %APPDATA%\MoIME\user.mo（个人词库；加锁合并 + 原子写）
                                    │
                    ┌───────────────┴───────────────┐
                    ▼                               ▼
        运行中的输入法增量热重载          本地语音识别热词表
        （下一次按键即可用新词）          （个人词库 → sherpa hotwords）
```

- **语音不接管注入**：注入仍走 YY 的 UIA/EM_REPLACESEL（覆盖全窗口、三级降级）。
  不把 TSF 注入接进来 —— 浏览器/Electron/游戏不吃 TSF，接进来会让语音变弱。
- **同步是单点、幂等、加锁的**：由一个原生工具 `mo_dict_sync.exe` 统一读写合并
  user.mo（跨进程锁 + 读最新 + 增量合并 + 原子替换）；YY 托盘/定时自动触发，
  也可手动同步/撤销。Python 脚本仍保留作离线备用，读写 flags 与锁协议一致。
  不能把「读短语→写词库」放进 DLL 里 —— 每个输入框应用各有一份 DLL 实例。
- **运行中的输入法会热重载**：别的进程改了 user.mo，正在运行的 TSF 实例在焦点变化
  或下一次组词前增量合并新词/新权重，不必重启应用。
- **只收确认写入的**：phrases 目录只在「已成功写进输入框」之后才记 —— 识别出来
  但没写进输入框的，不算说过。
- **词库外的新词先待人确认**：DP 分词没覆盖的 2–4 字片段（人名/术语）不直接进
  `user.mo`，而是写入 `voice_sync.state.pending`；能用单字唯一读音推导的给出拼音，
  多音字标 `?`。确认后运行 `mo_dict_sync.exe --add 词`（或带 `--pinyin`）加入。
- **自动同步可暂停**：YY 托盘「自动同步语音词库」开关（`settings.json` 的
  `SpeechAutoDictSync`，默认开）；关掉后手动同步/撤销仍然可用。
- **同步有事务保护**：写 user.mo 前落 `.txn` 快照，若在 user.mo 与状态之间崩溃，
  下一次自动恢复，不会把同批语音增量算两次。
- **热键保持 YY 的 `长按 ↑`**：`%LOCALAPPDATA%\YY\settings.json` 的
  `SpeechHotKey` 不动（`Shift+↑` 等组合键放行，不影响 Puck）。
- **语音信用与打字同一尺度**：打字一次上屏 `+8`；一句已确认且跨句重复的语音
  ≈ 3 次选词 `+24`，单个词上限 30 次选词 `+240`（旧值是 300/3000）。新词建条
  两种来源都用 `1200`。
- **云端热词**：千帆 `vop_asr` 目前只接受 `app_id/file/agent_code`，没有热词或
  n-best 字段；客户端不猜未文档化参数，热词只作用于本地 sherpa。

## 语音热词与识别速度

- 个人词库或短语比热词表新时，YY 每 5 分钟检查一次并在识别器空闲时后台预重建；
  正在说话则在下一轮开始前切换，不打断当前识别。
- 热词表内容没变不重写；内容变化时用临时文件原子替换，避免识别器读到半个文件。
  识别器按 `mtime + size` 判断变化，所以刷新检查时间仍会触发重载；YY 用空闲预重建
  把这次重载移出录音路径。
- 本地 14M 模型预热后，首字约 **220–232ms**（SAPI 合成句按 100ms 块回放）。
  热词模式与无热词模式差异在测量噪声内；App 里约 1.3 秒的首字主要是
  300ms 长按阈值 + 音频累积，不是模型解码耗时。
- 复测入口：`yy asr local`（其中 `--no-hotwords` 可关热词对比）。

## 目录

```
src/
  engine/      拼音引擎：音节、切分、词库查询、候选、整句 DP（C++，纯函数）
  tsf/         TSF 前端：按键拦截、组合串、语言栏、编辑 sink（C++/COM）
  ai/          AI 重排：接 SRF 业务层 + TSF 读上文（C++）
  ui/          Direct2D 候选窗（C++）
  userdict/    user.mo 的跨进程锁 / 增量合并 / 原子写（C++，TSF 与同步工具共用）
  voice/       语音输入（C# / .NET）：
    YY.Core            纯逻辑：VAD、ASR 协议、结束判定、WAV、设置、热词表
    YY.Interop         Win32/COM：WASAPI 采集、热键、UIA 文本注入、托盘、词库同步封装
    YY.Speech.Local    本地流式识别（sherpa-onnx，支持热词重载）
    YY.App             托盘宿主（长按 ↑ 说话）
    YY.Cli             命令行自检（mic / asr / voice / dict）
third_party/
  srf/          AI 重排业务层（SRF core 的 model/runtime/logic 及必要构建文件，已内嵌）
  llama.cpp     Suzu 推理所用 llama.cpp 源码（保留构建所需源码与文档，无模型文件）
models/
  yumai/        AI 重排模型（yumai.gguf + yumai.vocab.txt；权重来自 Suzu-UER6-PG200）
data/           词库源数据（mo.mo / word.mo / *.tsv）
tests/          输入法 C++ 测试（681 项）+ 工具脚本测试（10 项）+ 语音 C# 测试（91 项）
tools/          mo_cli / mo_reg / build_dict / mo_dict_sync / voice_to_dict.py / mine_usage.py 等
reference/      WI TSF 文本服务的只读参考（不构建、不注册）
docs/           STATUS / ARCHITECTURE / INSTALL / 个人词库与使用记录（含全部踩坑）
LICENSE         项目整体许可（GPL-3.0）
LICENSES/       第三方许可证全文（GPL-3.0）
THIRD_PARTY_NOTICES.md   第三方组件、词库与模型来源/许可说明
```

## 根目录脚本

| 脚本 | 用途 |
|---|---|
| `build.py` | 输入法一键构建：编译、DLL 新鲜度校验、测试、生成 `install_vN.bat` |
| `build.cmd` | 调用本机 .NET SDK：`build.cmd build/run ...`（YY 与 C# 测试） |
| `publish.cmd` | 发布 YY 到 `dist/` |
| `install_v12.bat` | 当前版本的注册脚本；每次 `build.py` 会生成对应的 `install_vN.bat` |
| `check_lock.ps1` | 检查 DLL 是否被占用并列出持有进程：`-Dll <路径>` |
| `reload_ime.ps1` | 列出已加载 `mo_ime*.dll` 的进程；`-RestartHosts` 重启输入法宿主 |
| `emergency-fix.bat` | 紧急注销输入法，系统异常时先止损 |
| `panic-stop.bat` | 紧急停止吃键：清理注册并结束持有 DLL 的进程 |
| `cleanup-all.bat` | 彻底清理所有注册痕迹，之后注销重登 |
| `uninstall.bat` | 正常注销当前 DLL 并清理残留键 |

> 排障时优先用 `mo_reg.exe list vN` 看谁还挂着旧 DLL；紧急脚本会改系统注册表，按文档用完后再恢复正常安装。

## 构建

```bat
python build.py                    :: 输入法（Release，CMake + Ninja + MSVC），691 项测试（C++ 681 + 脚本 10）
build.cmd build YY.sln -c Release  :: 语音（.NET 10）
build.cmd run --project tests\YY.Core.Tests -c Release   :: 语音 91 项测试
```

- **只支持 Windows**：MSVC + Windows SDK + Ninja（build.py 已自动定位）。
- 输入法：`python build.py`，默认 Release、版本号取已有最大 +1；可加 `--ver N` 指定、`--debug` 调试。产物 `build/mo_ime_vN.dll` + `install_vN.bat`。
- 语音：`build.cmd build YY.sln -c Release`，产物 `src\voice\YY.App\bin\x64\Release\net10.0-windows\YY.dll`
  和 `YY.Cli`（`yy.dll`），发布用 `publish.cmd`。

## 自测

| 套件 | 项数 | 覆盖 |
|---|---|---|
| `mo_engine_test` | 326 | 音节 / 词库 / 候选 / 整句 / 用户词 / 索引 |
| `mo_userdict_test` | 61 | user.mo flags / 跨进程合并 / 热重载 / 锁 / 语音上文 |
| `mo_selftest` | 17 | 真实 DLL 加载 / COM 类工厂 / 导出函数 / TSF 接口查询 |
| `mo_key_safety` | 149 | 按键安全阀 / Test-Down 一致 / 小键盘 / 预编辑不缩水 |
| `mo_test` | 73 | 词库加载 / 拼音切分 |
| `mo_candwin_test` | 22 | 候选窗离屏渲染 |
| `mo_ai_test` | 21 | AI 重排（含覆盖度安全阀、候选池保留回归） |
| `mo_lang_bar_test` | 12 | 语言栏 |
| 工具脚本 | 10 | flags 保留 / 幂等 / 损坏保护 / --since / 同步撤销 / 事务恢复 / 待确认新词 / 手工加词 |
| `YY.Core.Tests` | 91 | VAD / ASR 协议 / 文本拼接 / WAV / 设置 / 热词表 / 架构约束 |

> `tests/data/regression.tsv` 已在 v10 重建（95 条高频词基线），回归集恢复运行；
> 输入法实际跑到的检查项为 691 项（C++ 681 + Python 10）；另有语音 C# 91 项，见上表。

## 数据目录（**没改名**）

| 数据 | 路径 | 说明 |
|---|---|---|
| 输入法设置 | `%APPDATA%\MoIME\settings.ini` | `ai_rerank` / `page_size` 等 |
| 个人词库 | `%APPDATA%\MoIME\user.mo`（+`.bak` / `.voice.undo`） | 打字学到的词 + 语音喂的词；flags bit0=user、bit1=touched |
| 语音同步状态 | `%APPDATA%\MoIME\voice_sync.state` | 每词已计语音信用 + 上次同步结果 |
| 输入法日志 | `build\mo_ime.log` | 运行时日志 |
| 语音设置 | `%LOCALAPPDATA%\YY\settings.json` | `SpeechHotKey: Up`（**不改**） |
| 语音短语 | `%LOCALAPPDATA%\YY\phrases\YYYY-MM-DD.txt` | **只收已成功写进输入框的**；带目标进程 |
| 语音热词表 | `%LOCALAPPDATA%\YY\hotwords.txt` | 从个人词库生成，供本地识别 |
| 待确认新词 | `%APPDATA%\MoIME\voice_sync.state.pending` | 词库外新词候选 + 推导拼音 + 出现句数 |

> 目录沿用 `MoIME` / `YY`，是为了不丢你已攒的词库与设置 —— **改的是显示名称（语脉），
> 不是数据目录**。CLSID 也没改，因此注册表不需要重注册。

## 词库构建

v10 把前缀树节点的 `unordered_map` 子节点改成**按音节排序的 vector**（二分查找）。
本机 `mo_cli` 建树从约 391–469ms 降到 346–363ms，进程常驻从约 365MB 降到 244MB。
10 万级节点不再各自持有哈希桶数组，查询仍走同一棵前缀树，语义不变。

## AI 重排（默认开启）

- 模型随项目放在 `models/yumai/`（`yumai.gguf` + `yumai.vocab.txt`，权重来自 Suzu-UER6-PG200 的再分发）；无模型时自动退回纯引擎排序。
- 默认读取 TSF 同进程的光标上文，读不到时回退 UIA / 本次上屏历史。
- 覆盖度安全阀：模型不能把只覆盖末音节的单字提到完整整句候选前面（`guard_top_coverage`）。
- 候选池保留：模型只对前 10 个候选打分并调整顺序，其余候选按引擎原顺序接在后面；
  最终最多展示 **100 个**（`kVisibleCandidateLimit`），不会因为 AI 开启只剩 10 个。
- 想关闭：在 `%APPDATA%\MoIME\settings.ini` 写 `ai_rerank = 0`；调试可用 `MO_NO_RERANK=1` 强制关（优先级最高）。

## 已知尚未做的（可选）

- SRF 的「候选生成」「两阶段」还没接（简拼/混合输入的收益主要在这）。
- 词库合并来源包含白霜（GPL-3.0）与 CC-CEDICT（CC BY-SA 4.0）；第三方 GPL-3.0 文本已补到 `LICENSES/GPL-3.0.txt`，组件归属见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)，项目整体采用 GPL-3.0（见根目录 [LICENSE](LICENSE)）。
