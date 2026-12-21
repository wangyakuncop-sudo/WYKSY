# 语脉输入法 —— 现状说明（含历史记录）

> 最后更新：2026-12-22（当前仓库 v12）
>
> 迁移说明：本文件主体保留迁移前（v113 时代）的工程记录，文中 `vNN` 是旧版本号，
> 与当前仓库 `build.py` 的编号不连续；当前构建与测试状态以本节和 [README](../README.md) 为准。
> v4 起 AI 重排**默认开启**，旧章节中「默认关闭」是当时的历史决策。

## 一句话

**已真机可用。** v12 已安装；整句输入、候选质量、用户词学习、语音输入与双向词库联动全部跑通，
**学习成果能跨进程保留、有备份、坏不掉。**
**测试全绿：C++ 681 + Python 工具 10 + 语音 C# 91 = 782 项（C++ 历史版本曾记录 596 项）。**

> `tests/data/regression.tsv` 已在 v10 重建（95 条高频词基线），回归集恢复运行。

## 最近一轮（2026-12-20–22）

- **候选池恢复最高 100 个**：AI 只给前 10 个候选打分，之前直接返回这 10 个，导致真机候选只剩 10 条。
  现在模型没看过的候选按引擎原顺序接回，TSF 最终截到 `kVisibleCandidateLimit = 100`
  （含触发词/符号候选）；CLI 同步按 100 截断。`jintiantianqi` 从 10 → 100，`nihao` 受词库池限制为 50。
  新增 `mo_ai_test` 2 项候选池保留/截断回归，C++ 679 → 681。
- AI 重排模型改名为本项目分发名：`models/suzu/suzu.gguf` → `models/yumai/yumai.gguf`，
  配套词表同步改名；权重仍来自 Suzu-UER6-PG200，来源说明保留。构建 v11 并装入。
- 热词表内容不变不重写、变化时原子替换；YY 每 5 分钟检查 `IsStale`，识别器空闲时预重建，正在识别则不打断。
- 本地识别器加载期间若热词指纹变化会丢弃旧实例重试，避免把模型重载拖进第一次说话。
- 本地 14M 模型首字实测 **220–232ms**（SAPI 合成句、100ms 块回放）；App 的约 1.3 秒首字包含 300ms 长按阈值与音频累积。
- 热词模式 `modified_beam_search` 与无热词 `greedy_search` 的首字差异在测量噪声内。
- 新增 `yy asr local --no-hotwords` 与首字/预热计时；C# 测试 90 → 91。
- 同步的权重/事务/待确认新词链路在个人词库记录第三十、三十一节有完整说明。

## 能用的部分

| 模块 | 状态 | 验证 |
|---|---|---|
| 拼音音节表（462 个） | ✅ 完成 | 73 项（`mo_test`） |
| 拼音切分（贪心 + 全排列 + 前缀） | ✅ 完成 | 同上 |
| 词库引擎（音序检索、前缀查、模糊音、简拼） | ✅ 完成 | 326 项（`mo_engine_test`） |
| 词库构建性能 | ✅ v10 | 排序 vector 子节点；建树 391–469ms → 346–363ms，常驻 365MB → 244MB |
| 候选生成与排序（整词优先 + 整句搜索） | ✅ 完成 | 同上 |
| 简拼（纯声母 / 混合，任意词长） | ✅ 完成 | 见下节 |
| 词库编译工具 `mo_dict` | ✅ 完成 | build/dump/stat/merge |
| 用户词（上屏即学、跨重启保留、自动备份） | ✅ **完整闭环** | 见「用户词」节 |
| AI 重排（复用 SRF 业务层） | ✅ 接上 TSF 上文后可用 | 21 项测试 + 真机验证 |
| 按键安全阀 | ✅ 完成 | 149 项（`mo_key_safety`） |
| Direct2D 候选窗 | ✅ 真机验证通过 | 22 项 |
| **语音输入（YY）** | ✅ v10 | 91 项（`YY.Core.Tests`）+ CLI/真机冒烟 |
| **TSF 前端** | ✅ **真机可用** | — |

**测试总数：782 项，0 失败（C++ 681 + Python 工具脚本 10 + C# 91）。**

| 程序 | 项数 | 覆盖 |
|---|---|---|
| `mo_engine_test` | 326 | 音节 / 词库 / 候选 / 整句 / 用户词 / 索引 / 跨进程保留 |
| `mo_userdict_test` | 61 | user.mo flags / 跨进程合并 / 热重载 / 锁 / 语音上文 |
| `mo_selftest` | 17 | 真实 DLL 加载 / COM 类工厂 / 导出函数 / TSF 接口查询 |
| `mo_key_safety` | 149 | 按键安全阀 / Test-Down 一致性 / 小键盘 / 预编辑不缩水 |
| `mo_test` | 73 | 词库加载 / 拼音切分 |
| `mo_candwin_test` | 22 | 候选窗离屏渲染 |
| `mo_ai_test` | 21 | AI 重排（含覆盖度安全阀、候选池保留回归） |
| `mo_lang_bar_test` | 12 | 语言栏 |
| 工具脚本（Python） | 10 | flags 保留 / 幂等 / 损坏保护 / --since / 同步撤销 / 事务恢复 / 待确认新词 / 手工加词 |
| `YY.Core.Tests` | 91 | VAD / ASR 协议 / 文本拼接 / WAV / 设置 / 热词表 / 架构约束 |

## 简拼

输入串里每个位置可以是**一个完整音节**，也可以是**单个声母字母**，任意混合、任意词长。

| 输入 | 结果 | 说明 |
|---|---|---|
| `zg` | 子规 / 子宫 | 纯简拼 |
| `zguo` | 中国 | 混合：z + guo |
| `zgr` | 中国人 | 三字 |
| `zgrd` | 中国人大 | 四字 |
| `zgzz` | 中国制造 | 四字 |
| `bjdx` | 北京大学 | 四字 |
| `zhongguo` | 中国 | 全拼（不受影响） |
| `zho` / `zhon` | 中 | 全拼前缀（走前缀补全，不是简拼） |

### 实现方式

在词库的拼音前缀树上做**回溯搜索**，不是枚举音节组合。

- 每个输入字母有两条路：当简拼位（走 `by_initial` 首字母索引）、或解析成完整音节（走 `next` 索引，含模糊等价）
- 走不通立刻剪枝，搜索量由「树里真实存在的路径数」决定，跟音节组合数无关
- 所以词长不受限，四字五字和两字一样快

**旧版为什么不行**：以前是「把每个位置的候选音节做笛卡尔展开，再逐个查词库」。
`z`(23 音节) × `g`(19) = 437，四字就是 23×19×20×20 ≈ 17 万，撞上上限被整段跳过。
把上限从 512 提到 32768 只能救活两字词，本质不可扩展。

### 两个排序细节（都是踩过的坑）

1. **完全匹配必须压过前缀匹配**。`zguo` 里「中国」走 `z`+`guo` 吃光 4 个字符，
   「子规」只走 `z`+`g` 剩个 `uo` 没吃 —— 不惩罚的话后者会顶掉前者。
   实现上 `Hit::matched` 记录实际吃掉的字符数，剩余字符每个扣 0.8 分。
2. **同一个词可能经多条路径命中**（`zguo` 里「中国」既能走 `z`+`guo` 也能走 `z`+`g`）。
   去重时只保留吃掉字符更多的那个，否则完全匹配被短路径污染。

### 触发条件

简拼只在**两个条件同时成立**时启用：

1. 全拼切不出完整音节
2. 剩余尾巴也扩展不出任何音节（`syllables_with_prefix(tail)` 为空）

第 2 条不能省：敲 `zh` 的人要的是 zha/zhan/zhong，不是「z 开头 + h 开头」两字词的简拼。
只有 `zguo`/`zgrm`/`bjdx` 这种连音节前缀都凑不出来的串才走简拼。

单字母（`z`）也不算简拼 —— 简拼至少要两个字。

### 已知限制

- **性能**：全拼路径 40~130μs，简拼 1.0~1.1ms，单字母展开约 1.4ms。
  都远低于流畅阈值（16ms），但简拼路径仍有优化空间（候选量上千时排序是主要开销）。

## 怎么用
### 拼音查询器

```
build\mo_cli.exe nihao
```

输出：
```
词库: 401343 条（词组 393419 + 单字 7887 + seed 34 + 个人 14）
输入: nihao
候选: 168 个（第 1/9 页）
   1. 你好        拼音=ni hao                  分数=10.890
   2. 你          拼音=ni                      分数=4.320
   3. 好          拼音=hao                     分数=4.259
```

`--sentence` 走整句 DP（和输入法同一条路径）：

```
mo_cli.exe --sentence jintiantianqiz
   1. 今天天气     拼音=jin tian tian qi       分数=18.0xx
```

**验证候选质量时优先用 `--sentence`**：`generate`（单段）和 `generate_sentence`
（整句）是两套评分，日常打字走的是后者，只测 `generate` 会漏掉一半问题。

### 词库工具

```
mo_dict build <in.tsv> <out.mo>       从 TSV 编译
mo_dict dump  <in.mo>                 打印词条
mo_dict stat  <in.mo>                 统计
mo_dict merge <a.mo> <b.mo> <out.mo>  合并（权重取大）
```

TSV 格式：`词<TAB>拼音（空格分隔音节，ü 写 v）<TAB>权重`

### 诊断工具

| 工具 | 用途 |
|---|---|
| `mo_selftest` | 进程内加载 DLL 验证 COM 链路，**不需要注册** |
| `mo_enum_ime` | 枚举系统认得的输入法（验证注册是否生效） |
| `mo_diag_state` | 查 compartment / 前台文档 / DLL 加载情况 |
| `mo_key_safety` | 验证「吃不下就别吃」的按键安全阀 |

## 词库现状

| 来源 | 条数 | 许可 |
|---|---|---|
| `data/char.tsv`（Unicode 单字） | 7887 | BSD（Unicode 官方） |
| `data/word.tsv`（CC-CEDICT 双字/多字） | 393419 | CC BY-SA 4.0 |
| `src/engine/seed.cpp`（内置常用词） | 34 | 自写 |
| 个人词库 `user.mo` | 14 | 运行时学出来的 |
| **运行时合计** | **401343** | — |

> 数字以 `mo_cli` 启动时打印的为准（它和输入法走同一套加载逻辑）。
> 2026-12-11 之前文档记的是 130530 / seed 95，早已过时。

**seed 从 95 涨到 1315**，因为发现了两个系统性问题，都靠 seed 兜：

1. **CC-CEDICT 是词典不是词频表**。「已经」和「一经」的构成字完全相同
   （一、经都是高频字），字频推算分不开，只能显式给虚词高权重。
   补了 50 条高频虚词副词（已经 950 / 现在 950 / 一定 900…）。
2. **「X不」这类动补否定式全库只有 18 条**。词典收的是「打不过」「看不见」
   完整词条，「打不」「说不」这种动词+不的组合几乎没有，于是
   `dabuchulai` 拼不出「打不出来」。补了 17 条最常用的。

### 词频推算（2026-12-10 重做）

`gen_cedict.cpp` 原来按字数硬编码权重（双字 100 / 三字 120），
「帮助」112 和「绑住」113 只差 1 分，排序等同随机。

改成取构成字的**字频几何平均 × 长度系数**，字频来自 `data/char.tsv`
的 `kHanyuPinlu` 真实频次。顺手修了个 bug：多音字被低频读音覆盖
（助 zhu=547 被 chu=1 冲掉），「帮助」一度算成 23 分。

效果：帮助 557 / 绑住 485 / 名字 593 / 请问 634。

**局限**：几何平均对「虚字 + 虚字」的组合失效，这正是上面要补 seed 的原因。

分层：双字 60973、三字 23592、四字 18826，不同音节 399 个。

### 音节表修复（2026-12-08）

开口呼韵母集合里误含了 `o`，于是 zh/ch/sh/r/z/c/s/d/t/n/g/k/h/j/q/x 全部
凭空造出 `zho`、`cho`、`sho`、`do`、`to`、`zo` 等 17 个不存在的音节。

后果很直接：敲 `zho` 被当成一个完整音节切掉，永远补全不到 `zhong` ——
用户想打「中」必须敲够五个字母。

修法：`kOpen` 去掉 `o`，只给真正能接 `o` 的声母显式加回
（零声母「哦」、b/p/m 的 bo/po/mo、f 的 fo，以及 kExtra 里的 lo/yo）。

### 单字权重改为全局字频（2026-12-08）

`gen_char.py` 原来把每个字的读音在**字内部**归一到 1000，于是每个字最常用的读音都拿满分：
「的」de 是 1000，「丈」zhàng 也是 1000，跨字完全不可比。排序退化成 Unicode 码点，
敲 `z` 首项是「丈」而不是「在」，`zhuan` 首项是「主」。

改成两步：

1. **全局归一化**：所有字的所有读音按同一个最大值缩放，权重才跨字可比。
2. **log 缩放而非线性**：词频跨度太大（「的」75596，中位数只有 83），
   线性归一后除最前面几十个字，其余全挤在 1~2 分等于没区分
   —— 实测「债」(36) 和完全没词的「亝」同为 1 分，稀有字反而靠前。

无 `kHanyuPinlu` 词频的读音记 0，归一化后落到 1 分（17124 个罕见字）。

效果：`的` 1000 → `在` 879 → `主` 787 → `转` 609 → `丈` 421 → `债` 321 → 无词频 1。

配合的引擎改动：整串命中的加分从 `+0.5` 提到 `+3.0`。
权重拉开后「主」(zhu, 787) 会靠词频压过「转」(zhuan, 609)，
但敲 `zhuan` 时 `zhu` 只是它的前缀音节，必须让完整匹配赢 —— `+3.0` 才能覆盖这个差值。

### 词库扩充的阻碍

想用小狼毫的词库（`rime-ice`，55 万行），但**许可不可用**：

- 它聚合了腾讯词向量、华宇野风、THUOCL 等多个来源
- 合并后无法剥离单一来源
- 腾讯词向量与华宇野风条款不明

**结论：不能用。** 需要找许可清晰的数据源（如 THUOCL Apache-2.0，但本机网络取不到）。

### 候选评分：两套，别混用（2026-12-10）

`cand.cpp` 里有**两个**评分函数，用途完全相反：

| 函数 | 用在 | 特点 |
|---|---|---|
| `base_score(e, consume)` | `generate`（单段） | 单字不重罚 |
| `sentence_score(e, consume)` | `generate_sentence`（整句 DP） | 单字重罚，每词固定成本 |

**为什么必须分开**：

```
generate 单段：敲 jiao 就该出「叫」。
  单字要是重罚，「骥骜」(ji+ao) 这种生僻双字词会顶掉它。

sentence 整句：要成词，必须压住单字。
  不压的话「今天天气」会被切成「进 天天 起」。
```

共用一套分数就必然二选一 —— 这是之前单段和整句同时都不好看的根因。

**`sentence_score` 的三个关键取值**：

1. **音节线性奖励 `+c*2.2`，不是平方**。
   用平方时 4 音节词拿 `16×1.5=24` 的巨额奖励，seed 里的四字词「今天天气」
   会一次整词命中，DP 不再切分，分词候选「今天」「天气」全部消失。

2. **每词固定成本 `-3.0`**。
   每个词都累加 `log(weight)+c*2.2`，词越多分越高，「是」+「那里」两个词
   (20.1) 会压过「是哪里」整词 (13.4)，疑问句就出「那里」。
   扣 -3.0 后：是哪里 10.4 > 是+那里 8.1，同时 今天+天气 16.35 > 今天天气 12.0。

3. **单字重罚 `-6.0`**（仅整句）。
   试过降到 -1.0 想救「我 想 问 你 是 谁」这种全单字句子，结果
   `woxiangwennishui` 变成「我 香吻 泥水」—— 任何同音生僻词都能赢。
   **正确做法是补 seed 词（想问/是谁/问你），不是调参数。**

## TSF 前端说明

### 做到哪一步

- ✅ 注册链路完整（CLSID、CTF\TIP 树、类别、SortOrder 全部写成功）
- ✅ 系统能枚举到输入法，语言栏显示「Mo 输入法」
- ✅ 按键路由打通（`OnKeyDown` 能收到按键）
- ✅ 三个 TSF 必备组件已补齐（2026-12-08）
- ✅ 组合串 + 下划线真机验证通过（`nihao` 能看到带虚线的拼音）
- ✅ 词库加载已接入（2026-12-08，修前完全没有词库 → 无候选窗）
- ✅ 候选窗渲染已机器化验证（`mo_candwin_test`，17 项，见下节）
- ✅ **候选窗真机显示通过**（2026-12-10）
- ✅ **整句输入可用**（2026-12-11，修 `segs.size()` 判据）
- ✅ **用户词学习接通**（2026-12-11）
- ✅ **装机流程无黑窗**（2026-12-11，`mo_reg.exe`）
- ✅ **AI 重排接上 TSF 宿主上文，首选正确（v107–v112）**

### 候选窗为什么连续三次「有框没字」（2026-12-09）

这是本次最贵的教训。三次都表现为「窗口出现了、里面全空」，每次都靠人看截图，
一次编译一轮试错。**三个 bug 症状完全一样，靠肉眼分不出来。**

| # | 根因 | 后果 |
|---|---|---|
| 1 | `WS_EX_LAYERED` 但从不调 `SetLayeredWindowAttributes` | 分层窗口整窗 alpha 视为 0，D2D 画的内容全被合成器丢弃。看到的白框是 `DWMWCP_ROUND` 给的 DWM 装饰，不是我们画的 |
| 2 | `kUserData` 写成 `0` 而非 `GWLP_USERDATA`（-21） | `SetWindowLongPtrW(h,0,this)` 存进无效槽位，`GetWindowLongPtrW` 恒返 0 → `wnd_proc` 里 `self` 永远空 → `WM_PAINT` 直接 return，`paint()` 一次没跑 |
| 3 | HWND render target 没跟着窗口 resize | 窗口先用 10×10 建、`SetWindowPos` 拉到真实尺寸，但 RT 还是 10×10，文字全画在可视区外 |

**修法**：去掉 `WS_EX_LAYERED`（主题色 alpha 全是 `0xFF`，不需要分层）；
`kUserData = GWLP_USERDATA`；`paint()` 里比较 `rt_->GetPixelSize()` 和客户区，
不一致就 `Resize`。

**根本教训**：看到「窗口存在但内容全空」，**先查窗口样式和 RT 状态，再查绘制代码**。
`WS_EX_LAYERED`、`WS_EX_TRANSPARENT`、缺 `WS_VISIBLE`、RT 尺寸不匹配，
这几类问题症状一模一样——都是「代码跑了但没像素」。
当时审计了 `paint()` 的实现，逻辑挑不出毛病，因为错的地方根本不在那里。

### 候选窗渲染自测（`mo_candwin_test`）

为了不再靠人眼看截图，把「画出来没有」变成机器判据。

关键设计：**离屏渲染 + 逐像素判定**，不开窗口、不注册输入法：

```
set_state_for_test(预编辑, 候选, 页, 页大小, 高亮)
  → render_to_pixels(像素缓冲, 宽, 高)     ← D2D 画到 WIC 内存位图
  → 数颜色直方图 → 断言
```

6 条硬判据：

| 判据 | 阈值 | 证明什么 |
|---|---|---|
| 背景色匹配 | > 50% 像素 | `Clear()` 生效 |
| 纯白像素 | < 10% | 不是空白窗（旧 bug 的症状） |
| 正文文字色 | > 50 px | `DrawText()` 真画出了字 |
| 高亮文字色 | > 50 px | 首候选按高亮色画 |
| 高亮底色 | > 100 px | `FillRoundedRectangle` 生效 |
| 边框色 | > 50 px | `DrawRoundedRectangle` 生效 |

再加两条结构性检查：

- **宽度随内容变化**：5 候选宽 275 → 1 候选宽 89，证明 `layout()` 真的量了文字宽度
- **窗口样式无 `WS_EX_LAYERED`**：这是 bug #1 的精确回归守卫，离屏测不到合成层，只能查样式位

为了让自测和真机跑同一份代码，把绘制逻辑从 `paint()` 抽成 `draw(ID2D1RenderTarget*, w, h)`：

```
paint()             → BeginDraw + draw(rt_) + EndDraw      ← 真机路径
render_to_pixels()  → BeginDraw + draw(wic_rt) + EndDraw   ← 自测路径
```

两条路共用 `draw()`，自测验证的就是真机上跑的那份。

### 词库加载（2026-12-08）

真机第一次测试暴露了一个**从代码审计看不出来的洞**：整条 TSF 链路从来没加载过词库。

`lex_` 是个 `shared_ptr`，只有 `set_lexicon()` 能赋值，而这个方法**只在测试里被调用过**。
生产路径上 `lex_` 恒为空，于是：

```
update_candidates() 第一行 if (!lex_ ...) return  →  cands_ 恒空
空格 → if (!cands_.empty()) commit(...) else cancel_composition()
     →  走 else，组合串被取消，拼音原样留在屏幕上
```

真机现象就是三件事同时成立：**有下划线的拼音、没有候选窗、空格不上屏**。
之前审计看了 `update_candidates()` 的实现是对的，但没往上追一层问「`lex_` 谁填的」。

修法：`ActivateEx` 里首次激活时懒加载，从 DLL 同目录读 `word.mo` + `mo.mo`：

- **为什么 DLL 同目录**：发布时 DLL 和词库一起拷，路径最可控，不依赖注册表也不依赖工作目录
- **为什么懒加载**：DllMain 里做 5MB 磁盘 IO 会死锁（`LoadLibrary` 期间持 loader lock）
- **失败不崩**：读不到就记日志放行，表现为「没有候选窗」，比崩溃好排查

### 三个组件（已补齐）

| 组件 | 实现 | 解决什么 |
|---|---|---|
| `ITfThreadMgrEventSink` | `TextService::OnSetFocus` | 焦点换文档时结束组合串并换 `context_`。不补的话焦点跑到别的窗口后，组合串继续往已失效的 range 上写 → **光标乱跳** |
| `ITfCompartmentEventSink` | 独立类 `CompartmentEventSink` | 监听 `GUID_COMPARTMENT_KEYBOARD_OPENCLOSE`，用户切英文时收掉组合串，状态不再分叉 |
| `ITfDisplayAttributeProvider` | `DisplayAttributeInfo` + `DisplayAttributeEnumerator` | 组合串挂点线下划线（`TF_LS_DOT` + `TF_ATTR_INPUT`），颜色留给应用默认色，深色主题不会翻车 |

显示属性不是给个 GUID 就完事，要三步打通：

1. `ITfCategoryMgr::RegisterGUID` 把自定义 GUID 换成一个 `TfGuidAtom`
2. 写组合串时 `context->GetProperty(GUID_PROP_ATTRIBUTE)` 取属性对象
3. `prop->SetValue(ec, range, atom)` 挂到那段 range 上

`CompartmentEventSink` 单独成类而不是让 `TextService` 直接继承，是因为
一个 `OnChange` 只能挂一个 compartment，独立类可以按需挂多个。

### 为什么要独立成文件

```
src/tsf/display_attribute.h/.cpp   ITfDisplayAttributeInfo + 枚举器
src/tsf/compartment_sink.h/.cpp    ITfCompartmentEventSink
src/tsf/text_service.h/.cpp        主类，装/卸三个 sink
```

`text_service.cpp` 已经 1190 行了，再往里塞三个 COM 实现会变成没法读的一坨。

### 已修复的 bug（记录备查）

| # | 问题 | 教训 |
|---|---|---|
| 1 | `ITfTextInputProcessor` 重复继承 | `ITfTextInputProcessorEx` 已继承它，再写会造成两个 IUnknown 槽 |
| 2 | `TF_IAS_NOQUERY` 却要 range | 标志与返回值矛盾 → `E_INVALIDARG`；正确是 `TF_IAS_QUERYONLY` |
| 3 | `SetValue` 包在编辑会话里 | 小狼毫直接调，不包 |
| 4 | category 只注册 3 个 | 需 18 个（含 `GUID_TFCAT_CATEGORY_OF_TIP`） |
| 5 | 用 `TF_INVALID_EDIT_COOKIE` 建组合串 | 只读令牌写不了，永远失败 |
| 6 | `state_` 先设 Composing 再建组合串 | 建不成却吞键 → 键盘失灵事故 |
| 7 | 枚举器类名 `EnumDisplayAttributeInfo` 与 `TextService` 的同名方法冲突 | C2061，改成 `DisplayAttributeEnumerator` |
| 8 | 自测写死加载 `mo_ime.dll` | 实际产物叫 `mo_ime_final.dll`（见 `MO_IME_OUT`），按优先级探测 |
| 9 | **TSF 链路从没加载词库** | `lex_` 只靠 `set_lexicon()` 注入，只有测试调过；生产路径恒为空 → `update_candidates()` 首行 return → 无候选窗、空格走 `cancel_composition()` 留下拼音 |
| 10 | `!test_only` 拆开了 Test/Down 的答案 | 见「吞字与吞键」 |
| 11 | 整句判据写成 `segs.size() >= 2` | 判的是**切分方案数**，不是音节数。唯一一种切法时恒为 1 → 整句 DP 从没执行过。见「吞字与吞键」 |
| 12 | `entries_` 是 `vector`，`add_user` 扩容搬内存 | 前缀树存的 `&entries_[id]` 全变野指针。改 `deque` |
| 13 | 输入法不加载 seed | `mo_cli` 有、`text_service` 没有，两边结果不一致，补的词在真机上不存在 |
| 14 | **小键盘 1-9 变成 abcd**（v89） | `VK_NUMPAD1..9` = 0x61..0x69 = **97..105**，和 `'a'..'i'` 同值。`is_pinyin_key` 按字符区间判断，就把小键盘数字当字母吃进拼音串。**VK 码是按键编号，不是字符** —— 任何 `wp >= 'a'` 这类比较只对主键盘碰巧成立 |
| 15 | **学习永远学不进去：悬空引用**（v93） | `commit_candidate` 传 `cands_[i].text` 的引用，`commit()` 里 `cands_.clear()` 之后引用悬空，`learn_word` 收到空串。签名改**值传递** |
| 16 | 落盘门槛 16 太高（v90） | 一次会话打不到 16 个词，整晚学习全丢。降 3 + `Deactivate` 兜底 |
| 17 | 整句不计学习次数（v94） | 用户词固定 `+9`，追不上覆盖率奖励（每音 +2.2）；`log(1+weight)` 对权重极不敏感（加权 2000 次只涨 2.66 分）。改成随 `(weight-1200)/8` 线性加分，上限 18 |
| 18 | **词库词的加权重启就丢**（v97） | `save_user` 只写 `user=true`，`bump` 过的词库词全被跳过。加 `touched` 标志；`load_user` 改按「词+拼音」覆盖（原来只追加，加载后两条同名词，先命中旧的低权重 → 加权白做） |
| 19 | 日志无上限，一个下午 6.2MB（v96） | 加 4MB 上限 + 六类高频噪音 `MO_TRACE_NOISY` 开关 |
| 20 | 用户词库无备份（v98） | `save_user` 整个文件重写，写一半崩了就废了，而加载失败只静默退 legacy。加写前 `CopyFile` + 读时退 `.bak` |

### 诊断代码自己出过两次错（2026-12-15，值得记）

查「学习不生效」花了三轮，前两轮都是**诊断代码本身有 bug**：

| 轮次 | 失误 | 结果 |
|---|---|---|
| v90 | trace 写在 `if (han < 2) return;` **之后** | 恰好漏掉要查的分支，日志安静如鸡 |
| v91 | trace 用 `MO_TRACE_LEARN` 环境变量控制 | 真实应用进程里没这个变量，永远不打印 |
| v92 | 无条件打印 | 一次抓到 `text='' syl=4` |

**两条铁律**：

1. **诊断代码放在所有 `return` 之前**，否则会漏掉正好要查的那条分支
2. **不依赖运行时环境变量** —— 你测的是「用户在真实应用里打字」，那个进程不一定有你设的变量

**同一个坑连犯两次，代价是两轮编译 + 装机。**

### 吞字与吞键（2026-12-10/11，三个连环 bug）

这三个是同一个根：**TSF 里「测试」和「实际」两条路径的答案不一致，键就消失。**

**① 吞字：整句 DP 从没执行过**

```cpp
auto segs = segment(input_);
if (segs.size() >= 2) cands_ = generate_sentence(...);   // 判「切分方案数」
else                  cands_ = generate(...);
```

注释写的是「音节数」，代码判的是**切分方案数**。输入只有唯一一种切法时
`segs.size()` 恒等于 1，于是永远走 `generate`（单段）：

```
woyihui    → 唯一切法 wo/yi/hui     → 只生成「我」，yi/hui 没被覆盖
dabuchulai → 唯一切法 da/bu/chu/lai → 只出「大部」
```

用户看到的就是「吞字」。改成 `segs.front().size()`（音节数）后正常。

**诊断关键**：`mo_cli --sentence` 强制走整句时结果是对的（我一会 / 大部出来），
说明 DP 本身没问题 —— **是调用条件错，不是算法错**。

**② 吞键：英文模式下所有字母打不出来**

```cpp
if (!test_only && is_ascii_mode() && is_pinyin_key(wp)) return false;
```

`OnTestKeyDown` 走 `test_only=true` → 跳过该行 → 回答「要吃」
`OnKeyDown` 走 `test_only=false` → 执行该行 → 返回「不吃」

TSF 看到 Test 说要吃、Down 又放行，**这一键凭空消失**。

同类错误还有两处：`!is_keyboard_open()`（输入法关闭时吞字母）、
Ctrl/Alt 直通判断（**Ctrl+C / Ctrl+V 失效**）。三处都去掉了 `!test_only`。

**③ 末尾半音节把已完整音节的候选全丢掉**

```
pre='jintiantianqi'   first='今天天气'   ← 4 个完整音节，正常
pre='jintiantianqiz'  first='起'         ← 多敲一个 z，塌成单字
```

前缀分支拿「已完成音节 + 尾巴展开」拼成 5 音节查，又要求 `h.consume == 5`
（必须覆盖到尾巴）。「今天天气」只覆盖前 4 个，被 `continue` 掉。

修法：先把 done 部分当完整输入走一次 `generate`，尾巴候选另行追加。

**留下的护栏**：`test_key_safety` 的 `[4] 英文模式 Test/Down 一致性`。
已验证它能抓出旧 bug —— 把 `!test_only` 塞回去，5 个字母全部 MISMATCH。

> **铁律**：改 `handle_key_down` 只改副作用部分，**返回值必须 Test 和 Down 一致**。
> 唯一例外是「Test 说吃、Down 因建不成组合串而放行」，那是 TSF 允许的，
> 注释在 `text_service.cpp` 第 672 行。

### 用户词（2026-12-15 完整闭环）

**三个阶段：2026-12-11 接线 → 2026-12-15 修四个断点 → v98 补齐备份。**

| 环节 | 做法 |
|---|---|
| 何时学 | `commit()` 末尾，上屏就学 |
| 学什么 | 只学多字词（< 2 汉字跳过） |
| 怎么学 | 词库有 → `bump` 加权；词库无 → `add_user` 建条 |
| 何时落盘 | 攒 3 次（`kFlushEvery`），或 `Deactivate()` 时兜底 |
| 落盘方式 | 跨进程锁 + 读磁盘最新 + 按基线算增量合并 + 临时文件原子替换（`userdict/store.cpp`） |
| 写前备份 | `user.mo.bak`（原子替换前复制） |
| 何时读回 | `load_lexicon` 末尾，`%APPDATA%\MoIME\user.mo`；运行中在焦点/组词前按 mtime+size 增量热重载 |
| 读失败 | 主文件 → `.bak` → legacy → 首次运行；**损坏文件绝不被脚本覆盖** |
| 语音同步 | YY 托盘/定时调用 `mo_dict_sync.exe`（幂等、可撤销、带 `.txn` 崩溃恢复）；状态 `voice_sync.state` |
| 自动同步开关 | YY 托盘「自动同步语音词库」/ `SpeechAutoDictSync`，默认开；关掉后手动仍可用 |
| 词库外新词 | DP 未覆盖片段进 `voice_sync.state.pending`；`--add 词 [--pinyin]` 确认后入 user.mo |
| 语音权重尺度 | 打字 +8/次；语音 +24/句（=3×8），单词语音信用上限 +240（=30×8）；新词 1200 |
| 云端热词 | 千帆 vop_asr 只收 app_id/file/agent_code，无热词/n-best；暂不做，热词仅本地 sherpa |

**2026-12-15 修掉的四个断点**（叠加起来表现为「怎么打都不推荐」）：

| # | 问题 | 后果 |
|---|---|---|
| 1 | `cands_.clear()` 后 `text` 悬空 | 学习永远收到空串，**一次都没学成** |
| 2 | `kFlushEvery = 16` | 一次会话打不到 16 个词，学习全丢 |
| 3 | `Deactivate` 无兜底 | 切走输入法时剩下的丢 |
| 4 | 整句固定 `+9` | 追不上覆盖率奖励，学 2000 次也上不去 |

**任何单个修好都没用，必须四个一起。** 这也是前几轮「改了没反应」的原因。

**整句学习次数的加分**：

```cpp
if (e.user) {
    s += 9.0;
    const double learned = (e.weight - 1200.0) / 8.0;
    if (learned > 0) s += std::min(18.0, learned * 0.6);
}
```

新词 1200、每选一次 +8，所以 `(weight-1200)/8` ≈ 选过的次数。
每次 +0.6，上限 +18（防误学的高频词永久霸榜）。
**效果：学 10 次能超过完整覆盖 5 音节的词。**

**为什么 delta 只有 8.0**：`base_score` 用 `log(1+weight)`，8.0 在词频 500
附近约 +0.016 分。太大会让**一次误选永久污染排序**。

**为什么要 touched 标志**：`save_user` 原来只写 `user=true` 的条目，
于是**对词库里已有词的加权重启就丢**。用户打三次「再见」它排第一，
重启后又回去了。加 `touched` 后一并写盘，加载时按「词+拼音」覆盖。

文件格式用 flags 字节：**bit0 = user，bit1 = touched**。原来硬编码 1 ——
加了 touched 之后如果还写 1，读回来会被当成 user，白拿那 9 分加分。

**为什么 load_user 要覆盖不能追加**：只加 touched 不够。写完盘加载回来时
`add_user` 追加，就有两条「今天」（900 词库 / 1400 加权），查询先命中 900，
**加权等于白做**。现在按「词 + 拼音完全相同」覆盖。

**性能**：`bump` 原来线性扫 10.4 万条（约 1.3ms/次），加
`word → [idx...]` 哈希索引后 **0.011μs/次**。

索引语义细节：**同名多读音要全部加权**。旧实现扫到第一条就 return，
「行」有 xing/hang/heng 三条却只加一条。`learn_word` 拿不到用户实际
选的读音，一并加权是对的。

### AI 重排历史（v107–v112：当时默认关闭）

> 当前仓库（v4 起）已改为默认开启。下面保留当时从默认关闭到接上宿主上文的完整实验记录。

**模块可编译、能接入、链路已通，但 v112 当时默认不开。**

实测（10 个常用词 + 不相关上文「他的成绩很优秀」）**4/10 被改错**：

```
duibuqi  → 对不起 变「其」     meiguanxi → 没关系 变「喜」
nihaoma  → 你好吗 变「吗」      zaijian  → 再见  变「按」
```

换成连贯上文则全对，**但那种情况下结果和「不重排」完全一致 —— 收益没测出来。**

**根因不在映射，在候选池构成**：`duibuqi` 里 `end==7` 的候选共 87 条
（2 个整词 + 85 个只覆盖末音节 `qi` 的单字），截前 `max_candidates=10`
时整词只占 2 席，模型在同一截断窗口里比分数，整词天然吃亏。

调 `lam`/`gate` 修不了 —— 两侧都有分，门控比较成立，只是分差本来就超门槛。

**开关（v99 起）：** `%APPDATA%\MoIME\settings.ini` 里 `ai_rerank = 1`。

**环境变量不再是唯一入口。** 原来只有 `MO_RERANK=1`，而输入法 DLL 被 TSF
加载进各个应用进程 —— 那些进程的环境变量是应用启动时继承的，**用户不可能
为「记事本」「浏览器」逐个设置**。所以那条路对真实用户完全无效。

`MO_NO_RERANK=1` 仍可强制关（调试用），优先级最高。

**收益不明确、代价明确，所以默认关。**

### 候选分组的根因已修，但 AI 的收益也归零了（v100）

**问题**：业务层按 `end` 分组后取前 `max_candidates(10)` 条打分。而候选池是
「整词 + 大量只覆盖末音节的单字」按分数混排的：

```
duibuqi 里 end==7 有 87 条 —— 2 个整词（对不起/对不齐）+ 85 个只覆盖 qi 的单字
```

直接取前 10 条，整词只占 2 席、8 席全是单字。模型给这 10 个打分，
「其」拿 -8.585，「对不起」没进池、无分可比 → **模型把「其」提到首位。**

事后安全阀（没分的不许挤掉有分的）拦不住这件事，因为整词根本没进打分池。

**修法**：送进业务层之前先做**均衡截断** —— 按 `end` 分桶、桶内保序、轮转取。
整词桶只有 2 条，前 2 轮取完，剩下席位才轮到单字桶。

**结果：改错从 4/10 降到 0/20。**

```
duibuqi   → 对不起 -> 对不起   ✓（原来变「其」）
meiguanxi → 没关系 -> 没关系   ✓（原来变「喜」）
nihaoma   → 你好吗 -> 你好吗   ✓（原来变「吗」）
zaijian   → 再见   -> 再见     ✓（原来变「按」）
```

**但接着发现：AI 仍然在改候选，而且改得更差（对第一位之前的判断是错的）。**

我之前只比了对「第一位」—— 20 个词首位开/关全同，于是误判「AI 不动了」。
**重测比「前 5 位」，发现 10/10 个词的候选都被动过，且都变得更差：**

```
nihao    关: 你好 你 尼 逆 拟        开: 你好 你 拟好 尼 好
duibuqi  关: 对不起 对不齐 对 队 怼  开: 对不起 队部 对 对不齐 对簿
jintian  关: 今天 进 近 仅 金        开: 今天 进 金田 近 浸提
```

**AI 把原本排第 10 位以后的生僻组合（「拟好」「队部」「浸提」）提到第 3~5 位，
把正常候选挤下去。** 均衡截断只解决了「整词进不了池」，没解决
「进池后模型给噪声候选乱打分」——模型不认识那些词，却照样给正分。

### 当时的结论（v112）：默认保持关闭

> v4 起已改为默认开启（TSF 同进程宿主上文接通）；以下是 v112 当时的评估记录。

- **基线排序已经不差**（20 个常用词 0 错、整句首选全对）
- **模型改错的代价是用户没法撤销**（选错字得删掉重打）
- **收益测不出来，代价测得出**（10.95ms/次、DLL 大 5.34MB）
- **继续调参数是拿真实体验赌一个未验证的收益**

均衡截断本身保留（它防的是「极端情况下整词被单字挤出池」这个真问题）。
AI 开关保留，想试的用户仍可在 `settings.ini` 里打开。

**性能数据**（若打开）：模型加载 53ms，打分 9.85~15.68ms。
DLL 5.34MB（llama.cpp 静态链入），依赖全是系统 DLL，无外部库。

## 用户配置（v99）

`%APPDATA%\MoIME\settings.ini`，首次激活输入法时自动生成（带注释）。

```ini
ai_rerank = 0        ; AI 重排（打开后会用文档上文）
page_size = 9        ; 每页候选数 5~10
start_chinese = 1    ; 启动默认中文
```

**查看当前生效值：**

```
build\mo_cli.exe --settings
```

会打印配置文件路径、是否存在、**解析到的全部键**、以及生效值。
「解析到的全部键」是刻意加的 —— 开关不生效时先分清三种情况：
文件没读到 / 键名写错 / 值不认识，三者都表现为「读出来是默认值」。

### 为什么必须做成文件

之前所有开关都靠环境变量（`MO_RERANK` / `MO_TRACE_NOISY` / `MO_TRACE_LEARN`）。
在开发机上能用，但**对真实用户完全无效**：DLL 被加载进各个应用进程，
环境变量是那些应用启动时继承的。

**代价**：v91 的 `learn_word` 追踪用 `MO_TRACE_LEARN` 控制，
装上跑了两轮才发现「日志安静如鸡」。

### 解析器踩的两个 off-by-one

写这个 INI 解析器时，两个 bug 叠在一起，症状完全相同（**读出来是默认值**）：

```cpp
// ① find_last_not_of 返回「最后一个非空白字符」的下标，
//    substr(0, idx) 会把那个字符也截掉
k = k.substr(0, ke);        // 错：key 少最后一个字符
k = k.substr(0, ke + 1);    // 对
v = v.substr(0, ve);        // 错：值整个变空
v = v.substr(0, ve + 1);    // 对

// ② 等号后面的空格没剥 → 值是 " 1"，truthy 认不出来
```

实测 `ai_rerank = 1` 解析成 `key="ai_reran" / value=""`，
**两个开关全部静默落回默认值，看起来就像「配置完全不生效」。**

`test_settings_parse` 把这两条钉住了（含「截尾的旧键名不能回来」的断言）。

### 不支持的

**没做引号剥离**。第一版想「顺便支持 `"true"`」，结果测试里值带着引号 ——
那段剥离写法没对上。配置项只有 `0/1` 和数字，不需要引号，直接删掉这个特性：
**少一个特性，少一处 bug。**

## 装机与排障

### 装机（2026-12-11 起）

```
双击 install_vNN.bat        （会请求管理员）
装完看它打印的占用进程清单
重启清单里挂旧版本的每个应用
```

**只用 `install_vNN.bat`；`reg_helper.ps1` 已删除，不要再用旧流程。**

### 为什么装机曾经会闪黑窗

`reg_helper.ps1` 用 `Add-Type` 在运行时编译 C#，PowerShell 会拉起 `csc.exe`，
每个子进程弹一个控制台。注销 + 注册两次 → 闪两下。

已换成原生 `tools/mo_reg.cpp`（`LoadLibrary` + `DllRegisterServer`，零子进程）：

```
mo_reg register   <dll>
mo_reg unregister <dll>
mo_reg list                列出加载 mo_ime*.dll 的进程
```

### 🔴 最贵的坑：装了不等于生效

**TSF DLL 是每个进程各自加载的。注册表指向新版本，不会更新已经运行的应用。**

实测一台机器上同时挂着 8 个版本：

```
explorer v24 / msedgewebview2 v24 / DeepSeek v25 / HarmOsWin v27
EdgeGameAssist v29 / Puck v30 / WorkBuddy v32 / msedge v32
```

注册表指向 v33，但 WorkBuddy 一直握着 v26 —— **改了几轮的代码一次都没在屏幕上跑过**。

**排查第一步永远是**：

```
build\mo_reg.exe list v6   # 参数换成实际版本号
```

看 `->` 后面的版本号。有旧的就重启对应应用，否则测的是老代码。

后面的参数是**你实际装的版本号**，给了才判新旧；不给只列清单。
`install_vNN.bat` 会自动把自己的版本号传进去。

**验证 DLL 里到底有没有某段新代码**：搜诊断日志。例如 v32 加的
`caret_rect: target=` 在日志里出现 0 次 → 说明 v32 压根没跑过。

### 为什么每版换一个文件名

DLL 被进程加载后文件被锁定，`link.exe` 报 `LNK1104`。所以每版编成 `mo_ime_vNN.dll`。

代价是老进程钉在各自的老版本上（见上一节）。这是权宜之计，**长期应该改成
固定文件名 `mo_ime.dll` + 装机前自动结束占用进程**，但那样链接会失败，需要
先让所有进程退出。

### 运行时日志

`build/mo_ime.log`。关键行：

```
load_dict .../mo.mo: OK (7887 entries)
load_dict .../word.mo: OK (393419 entries)
seed: 34 entries                       ← 有这行才说明 seed 生效
lexicon ready: 401343 entries
user_dict: loaded .../user.mo          ← 首次运行是 not found（正常）
candwin: n=20 size=350x69 at=(518,229) pre='...' first='...'
```

`seed` 那行缺失、或 `lexicon ready` 是 13xxxx 或 401xxx 之外的数，说明跑的是旧 DLL / 旧词库。

### 其他排障

- **注册没生效**：`mo_enum_ime.exe` 枚举系统认得的输入法
- **compartment / 前台文档状态**：`mo_diag_state.exe`
- **不注册验证 COM 链路**：`mo_selftest.exe`
- **状态异常要清理**：`cleanup-all.bat`（管理员），然后注销重登

参考实现（本机小狼毫源码）：

```
C:\Users\W\Downloads\suzu-ime\weasel-src\WeaselTSF\
```

关键文件：`ThreadMgrEventSink.cpp`、`Compartment.cpp`、`DisplayAttribute.cpp`、
`DisplayAttributeInfo.cpp`、`EnumDisplayAttributeInfo.cpp`。

## 清理

如果之前装过 Mo 输入法且系统状态异常，运行：

```
cleanup-all.bat   （管理员权限）
```

然后注销重新登录。

## 项目结构

```
src/                     C++ 输入法核心约 1.3 万行 + C# 语音输入约 1.4 万行
  engine/     拼音引擎（音节表、切分、词库、候选、seed）
  ai/         AI 重排（复用 SRF 业务层，默认开启）
  tsf/        TSF 前端（真机可用）
  ui/         Direct2D 候选窗（真机可用）
  userdict/   user.mo 跨进程锁 / 增量合并 / 原子写（TSF 与同步工具共用）
  voice/
    YY.Core          纯逻辑：VAD、ASR 协议、结束判定、WAV、设置、热词表
    YY.Interop       Win32/COM：采集、热键、UIA 文本注入、托盘、词库同步封装
    YY.Speech.Local  本地流式识别（sherpa-onnx，支持热词重载）
    YY.App           托盘宿主（长按 ↑ 说话）
    YY.Cli           命令行自检（mic / asr / voice / dict）
tools/                   工具约 5600 行
  cli.cpp             拼音查询器（--sentence 走整句 DP）
  build_dict.cpp      词库编译工具（mo_dict）
  dict_sync.cpp       原生词库同步（mo_dict_sync：幂等 / WAL / pending / --add / 撤销）
  mo_reg.cpp          注册/注销 + 列出占用进程（替代 reg_helper.ps1）
  selftest.cpp        COM 链路自测（17 项，已纳入 build.py 测试）
  enum_ime.cpp        系统输入法枚举
  diag_state.cpp      输入法状态诊断
  diag_load.cpp       DLL 加载 / 导出链诊断
  gen_cedict.cpp      历史 CC-CEDICT 生成器（当前数据见 ARCHITECTURE「词库来源」）
  gen_char.py         Unihan → char.tsv（全局字频归一）
  voice_to_dict.py    离线语音同步备用（flags / 锁 / WAL 与原生工具一致）
  mine_usage.py       从 usage.tsv 提词
  mo_dict_io.py       上述脚本共用的 user.mo 读取 / 写入
data/
  char.tsv            单字词库源（Unihan 派生）7887 条
  word.tsv            白霜 + CC-CEDICT 合并源（394081 行，编译后 393419 条）
  raw/                原始数据（CC-CEDICT.gz、Unihan.zip；不入库）
models/yumai/           AI 重排模型 + 词表（yumai.gguf / yumai.vocab.txt；权重来自 Suzu-UER6-PG200）
tests/                   测试约 5300 行
  test_engine.cpp     词库 / 候选 / 整句 / 用户词 / 跨进程保留  326 项
  test_userdict.cpp   flags / 跨进程合并 / 热重载 / 锁 / 语音上文  61 项
  test_key_safety.cpp 按键安全阀 / Test-Down / 小键盘         149 项
  test_ai.cpp         AI 重排（含覆盖度安全阀、候选池保留）   21 项
  test_candwin.cpp    候选窗离屏渲染                          22 项
  test_lang_bar.cpp   语言栏                              12 项
  test_syllable.cpp   音节与切分（可执行文件叫 mo_test）      73 项
  test_tools.py       Python 工具 10 项（含跨语言锁 / WAL 恢复）
  YY.Core.Tests       C# 语音逻辑 91 项
  data/regression.tsv 95 条高频词基线
docs/                    ARCHITECTURE / INSTALL / STATUS / 本记录
```

> 注意 `test_syllable.cpp` 编译出来的可执行文件是 `mo_test`，
> 不是 `mo_syllable_test` —— 老命名留下的，别找不到。

## 构建

日常入口是 `python build.py`（Release，自动版本号 +1；可加 `--ver N` / `--clean` / `--debug`）：

```
python build.py
```

底层等价命令：

```
cmake -G Ninja -S . -B build
ninja -C build
```

**编译 DLL 时需要版本化文件名**，否则被进程占用会 `LNK1104`：

```
cmake -S . -B build -DMO_IME_OUT=mo_ime_vN
ninja -C build
```

**注意 `MO_IME_OUT` 是 CACHE 变量**，改一次会一直生效。切版本号时显式传，
否则可能编出和预期不同的文件名。`build.py` 会自动处理这两点。

**改了词库源（`data/char.tsv` / `data/word.tsv`）必须重编，否则跑的还是旧数据**：

```
build\mo_dict.exe build data\char.tsv data\mo.mo
build\mo_dict.exe build data\word.tsv data\word.mo
ninja -C build            # 这一步会把新 .mo 自动同步进 build\
```

（`CMakeLists.txt` 里挂了 `copy_if_different`，改完 `data\*.mo` 后 ninja 会自动搬进
构建目录。以前是手工 cp，忘了就白改——踩过一次。）

**改完源码后确认 DLL 真的重编了**：CMake 有时认为文件没变会跳过。
`touch` 一下源文件，或看 `mo_ime_vNN.dll` 的时间戳。

MSVC 环境（VS 2022 或更高）；`build.py` 会自动定位 MSVC、Windows SDK 与 Ninja。