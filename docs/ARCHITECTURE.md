# 语脉输入法 —— 架构设计

一个完全自主的 Windows 拼音输入法：TSF 前端、拼音引擎、词库系统、候选窗全部自写，
只保留一个可替换的 AI 重排层（业务逻辑复用 `third_party/srf/logic`，通过 `SessionHost` 接口接入）。

## 为什么要自己写

早期 SRF 项目跑在小狼毫（Weasel，Rime 的 Windows 前端）上。小狼毫是第三方框架，
它的代码、配置格式、词库格式都不属于我们。要自主可控，需要自己实现：

| 层 | 现在 | 目标 |
|---|---|---|
| 输入法前端 | 小狼毫 | 自写 TSF 组件 |
| 输入引擎 | librime | 自写拼音引擎 |
| 词库 | 雾凇（GPL-3.0） | 自有二进制格式（当前数据来自白霜 + CC-CEDICT，见下文） |
| 候选窗 | 小狼毫 | 自写 Direct2D 渲染 |
| 配置 | weasel.yaml / schema.yaml | 自有格式 |
| AI 重排 | ✅ 自有（SRF） | 复用 |

## 分层与依赖方向

```
              ┌─────────────────┐
              │   tsf/          │  COM 组件：注册、按键拦截、组合串
              └────────┬────────┘
                       │ Session（一次输入过程的状态）
              ┌────────▼────────┐
              │   engine/       │  拼音切分、词库查询、候选生成与排序
              └────────┬────────┘
                       │
        ┌──────────────┼──────────────┐
        ▼              ▼              ▼
   ┌────────┐    ┌──────────┐   ┌─────────┐
   │ lexicon│    │   ui/    │   │   ai/   │
   │ 词库   │    │ 候选窗   │   │ 重排    │
   └────────┘    └──────────┘   └─────────┘
```

**下层不依赖上层。** `engine/` 不知道 TSF 存在，`ui/` 只消费候选数据，
`ai/` 通过 `SessionHost` 抽象接入（与 SRF 相同接口），可以整个拔掉而不影响打字。

## 各层职责

### tsf/ —— 输入法前端

TSF（Text Services Framework）是 Windows 的输入法接口。要实现的接口：

| 接口 | 职责 |
|---|---|
| `ITfTextInputProcessor` | 激活/停用输入法 |
| `ITfTextInputProcessorEx` | 激活时确认输入法可用 |
| `ITfKeyEventSink` | 拦截按键，转成引擎输入 |
| `ITfCompositionView` | 组合串（预编辑）显示 |
| `ITfTextEditSink` | 光标位置变化 |
| `ITfThreadFocusSink` | 焦点切换 |

另外要处理：输入法注册与注销（`ITfInputProcessorProfiles`）、候选窗位置跟踪、
多显示器与 DPI 缩放、输入上下文切换（`ITfDocumentMgr`）。

**这是整个项目里 Windows API 最密集的一块**，COM 引用计数、STA 线程模型、
`ITfContext` 的生命周期都要小心。

### engine/ —— 拼音引擎

| 模块 | 职责 |
|---|---|
| `syllable` | 拼音音节表、合法性判断、切分（贪心 + 全排列 + 前缀）、容错切分 |
| `lexicon` | 按音节串组织的前缀树、前缀/模糊音/简拼查询、用户词与多音词 |
| `cand` | 候选生成（单段）与整句 DP 排序；两套评分口径 |
| `trigger` / `symbols_data` | 日期/时间/星期等触发词，`v` 模式符号表 |

**核心是切分与排序。** 单字、双字、多字词的权重怎么组合，歧义怎么消，
直接决定打字手感。这块要反复调。

### lexicon/ —— 词库系统

| 项 | 当前实现 |
|---|---|
| 内存结构 | 按**拼音音节序列**组织的前缀树；同音/同前缀词挂在对应节点 |
| 子节点容器 | 按音节排序的 `vector<Child>`，二分查找（v10；替代每个节点的 `unordered_map`） |
| 词条容器 | `std::deque<Entry>`，运行时追加用户词不会让已有指针失效 |
| 存储格式 | 自有二进制 `.mo`（`MOLX`，`mo_dict` 编译） |
| 用户词库 | 单独保存 `user.mo`（含被学习改过的词库词），按「词 + 拼音」覆盖加载 |
| 加载方式 | 启动时整文件读入内存并建树，当前**未使用 mmap 或双数组 Trie** |

**当前开销**：约 39 万词组 + 7,887 单字的 `word.mo` / `mo.mo` 在每个宿主进程
首次激活时都要读入。两份基础词库读取已改为「只解析词条、全部合并后只建一次树」，
不再为每份临时词库各建一棵大前缀树；本机日志中 `word.mo` 解析约 **60–80ms**。
v10 把节点子容器从 `unordered_map` 换成排序 vector 后，`mo_cli` 建树由约
**391–469ms 降到 346–363ms**，进程常驻由约 **365MB 降到 244MB**；首次激活合计
约 **0.4s**（旧路径约 1s）。

这是后续性能优化的主要空间：把词库索引预构建进 `.mo`、进程间共享或延迟加载。
正确性优先阶段仍保持每进程内存自建树。

### userdict/ —— 用户词库安全层（v10）

同一份 `user.mo` 有多个潜在写入方：每个加载输入法 DLL 的宿主进程、语音同步工具
`mo_dict_sync.exe`、以及手动运行的 Python 脚本。`src/userdict/store.cpp` 统一处理：

| 问题 | 做法 |
|---|---|
| 多进程后写覆盖先写 | `user.mo.lock` 第 0 字节跨进程锁（C++ `LockFileEx` / Python `msvcrt.locking`）；写前读磁盘最新 |
| 增量丢失 | Lexicon 记住「基线」（上次读/写的磁盘内容）+ 未落盘 `pending_delta`；保存时叠加增量，不是整份覆盖 |
| 写一半损坏 | 临时文件 + `FlushFileBuffers` + `MoveFileEx(REPLACE_EXISTING|WRITE_THROUGH)`；旧文件保留 `.bak` |
| 运行中看不到新词 | TextService 在焦点变化/组词前按 `mtime+size` 检查，增量调用 `reload_into`（不重建基础词库） |
| flags 被写坏 | flags bit0=user、bit1=touched 全链路保留；touched-only 不再被当成用户词 |
| 语音同步幂等 | `voice_sync.state` 记每词已计语音信用；写的是「目标信用 − 已计信用」 |
| 可撤销 | 写前快照 `user.mo.voice.undo` / `voice_sync.state.voice.undo` |
| 崩溃恢复 | 写前落 `user.mo.txn` / `state.txn`；下次发现 user.mo 已应用就补写状态，避免重复计增量 |
| 新词入口 | DP 未覆盖的 2–4 字片段写入待确认表；`--add 词 [--pinyin]` 人工确认（单字唯一读音可自动推导） |

语音联动分三条：

1. **语音 → 拼音**：`mo_dict_sync.exe` 读 `%LOCALAPPDATA%\YY\phrases`，
   用基础词库做 DP 分词，按跨句重复阈值加权；YY 托盘定时触发，也可立即同步/撤销。
   **权重与打字同尺度**：一句已确认且跨句重复的语音 ≈ 3 次选词（+24），
   单词语音信用上限 30 次选词（+240）；新词建条 1200。
2. **语音 → 拼音上下文**：TSF 在没有宿主光标上文时，取最近 30 分钟、同进程注入的
   3 条已确认短语，作为 AI 重排的补充 `host_context`（`src/tsf/voice_context.cpp`）。
3. **拼音 → 语音**：个人词库的 user 词 + `phrases.txt` 生成
   `%LOCALAPPDATA%\YY\hotwords.txt`。内容没变不重写，只刷新检查时间让 `IsStale` 收敛；
   内容变化则临时文件 + 原子替换，识别器不会读到半个文件。YY 每 5 分钟检查，
   识别器空闲时在后台预重建；正在识别则等下一轮开始前用
   `modified_beam_search` 切换。千帆云端 `vop_asr` 未暴露热词字段，暂不参与。

> 注意：识别器内部用 `mtime + size` 判断热词表是否变化，所以即使内容没变，
> 刷新检查时间也会改变指纹。当前靠「空闲预重建」把这次重载移出录音路径，
> 而不是完全避免重载。若以后要省掉这次空闲重载，可把指纹改成内容哈希。
> 本地 14M 模型预热后的首字实测约 **220–232ms**（SAPI 合成句、100ms 块回放，
> 热词/无热词差异在噪声内）；App 约 1.3 秒首字包含 300ms 长按阈值与音频累积。
> 复测用 `yy asr local --no-hotwords` 及首字/预热计时。

`tests/test_tools.py` 覆盖 flags/幂等/损坏保护/`--since`/原生同步/撤销；
`tests/test_userdict.cpp` 覆盖锁、合并、热重载、pending 增量、删除不复活。

### ui/ —— 候选窗

Direct2D 渲染（比 GDI 抗锯齿好，高 DPI 友好）：

- 候选横排/竖排布局
- 翻页、鼠标点击选词
- 主题（颜色、字体、圆角）从配置读
- 跟随光标定位，跨显示器不越界
- 只在需要时创建窗口，不用时销毁（省内存）

### ai/ —— 重排层（✅ 已接通，默认开启）

**直接复用 `third_party/srf/logic`**。那一层（14k 行 C++）通过 `SessionHost`
纯虚接口工作，零 librime 依赖。我们实现一个 `MoHost : SessionHost`，
把 TSF/引擎的状态翻译成接口调用。

现状：

- `mo_ime` 和 `mo_cli` 都链接 `mo_ai` + `suzu_runtime`，RerankFilter 在每次候选更新后运行；
- 上文优先读 TSF 同进程的 `ITfContext`（光标前最多 64 字），读不到再回退 UIA / 本次上屏历史；
- `models/yumai/` 随项目提供模型（`yumai.gguf` + `yumai.vocab.txt`；权重来自 Suzu-UER6-PG200 的再分发）；
- v4 起 `ai_rerank` 默认开启；可在 `settings.ini` 写 `ai_rerank = 0` 关闭，调试时 `MO_NO_RERANK=1` 优先级最高；
- 送进 SRF 打分的只有均衡挑出的前 10 个（避免长词被大量单字挤出打分池）；
  其余候选不丢，按引擎原顺序接在后面，最终最多展示 100 个（`kVisibleCandidateLimit`，
  TSF 含触发词/符号候选后统一截断，CLI 同口径）；无模型、超时或映射失败时退回原顺序；
- 覆盖度安全阀 `guard_top_coverage`：重排后若首位覆盖音节数少于原首位，恢复原首位（同覆盖度仍允许模型换词），防止「啊」这类单字抢走整句首位；
- 候选生成与两阶段拼接尚未接入。

v100–v112 的误排实验与修复见 `docs/STATUS.md`；默认开启的前提是宿主上文已经接通。

## 词库来源

| 文件 | 来源 | 当前规模 |
|---|---|---|
| `data/char.tsv` | Unihan + 字频归一（`tools/gen_char.py`） | 7,887 条 |
| `data/word.tsv` | 白霜（rime-frost）base + CC-CEDICT 补全（迁移记录见 `个人词库与使用记录.md` v83） | 394,081 行，编译后 393,419 条 |
| `src/engine/seed.cpp` | 自写高频口语/虚词/否定搭配兜底 | 与词库按「词 + 拼音」去重合并 |

**编译**：`word.tsv` 中的 662 条儿化词注音含单独 `r`，不是合法音节，`mo_dict`
编译时跳过；所以源码行数比 `word.mo` 多 662。`data/word.mo` 与当前
`word.tsv` 重新编译的结果一致（393,419 条）。

**为什么不直接照搬原始词典**：CC-CEDICT 是词典不是词频表；仅按构成字
几何平均推算权重时，「已经」和「一经」等同音组合分不开，高频虚词和
「X不」类动补否定式需要 `seed` 显式兜底。

**许可说明**：白霜上游仓库为 GPL-3.0，CC-CEDICT 为 CC BY-SA 4.0；
`data/CC-CEDICT-LICENSE.txt` 只覆盖 CC-CEDICT 部分。GPL-3.0 全文已放入
`LICENSES/GPL-3.0.txt`，第三方组件与数据归属见 `THIRD_PARTY_NOTICES.md`；
项目整体采用 GPL-3.0，全文见根目录 [LICENSE](../LICENSE)。

## 旧项目处置（已定）

**停用小狼毫版，全力做新的。**

- 小狼毫已卸载，SRF 的 `rime_llm.dll` 不再部署
- `third_party/srf/logic`（14k 行 C++）作为 AI 重排层**代码复用**，不重新写
- 模型已随项目保存在 `models/yumai/`，不依赖外部 `E:\SRF`
- SRF 的 `golden` 快照（605 步）继续作为 AI 层的回归基线

## 目标（已定）

**带 AI 重排的完整版**，不是最小可用。M1-M6 全部做完。

## 里程碑

> 状态更新于 2026-12-22（仓库 v12）。原表是**规划**，下面是**实际进度**。

| 阶段 | 目标 | 状态 |
|---|---|---|
| **M0** | 设计文档 + 项目骨架 | ✅ |
| **M1** | 引擎：音节切分 + 最小词库 + 候选生成 | ✅ 简拼 / 整句 / 容错切分可用 |
| **M2** | 词库：完整格式 + 用户词频 + 造词 | ✅ 词组 393419 + 单字 7887 + seed / 个人词 |
| **M3** | TSF 前端：注册 + 按键 + 预编辑 | ✅ 真机可用 |
| **M4** | 候选窗：渲染 + 选词 + 翻页 | ✅ 真机验证，22 项离屏自测 |
| **M5** | AI 重排接入 | ✅ 已接通 TSF 上文，默认开启，模型随项目提供 |
| **M6** | 配置系统 + 安装/卸载 | ✅ `settings.ini` + 安装/注销工具 |

**M1 到现在仍在调**：引擎决定手感，候选质量是持续活。最近一轮修了三个
连环 bug（整句 DP 从不执行、末尾半音节塌成单字、Test/Down 答案不一致），
都在 `STATUS.md` 的「吞字与吞键」节。

**M2 多做了两件规划外的事**：

- 词频从「按字数硬编码」改成「字频几何平均」（`gen_cedict.cpp`）
- `entries_` 从 `vector` 换 `deque` —— 用户词会在运行时 `push_back`，
  vector 扩容会让前缀树的 `&entries_[id]` 全变野指针

**M5 的历史**：v88–v100 曾因无可靠上文时误排而默认关闭；v107–v112 接通
TSF 同进程宿主上文后，v4 起改为默认开启（见本文件 `ai/` 节与 `STATUS.md`）。

## 不做什么

- 不做输入法同步/云词库（隐私）
- 不做统计上报
- 不做皮肤商店
- 不做 macOS / Android 版本（先把 Windows 做扎实）
