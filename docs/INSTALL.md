# 语脉 —— 安装与排障

> 最后更新：2026-12-21（当前仓库 v11；文中 vNN 为通用占位或历史版本）

这份文档只说**怎么装、装完不生效怎么办**。
原理和代码结构见 `ARCHITECTURE.md`，功能现状见 `STATUS.md`。

---

## 一、装

### 最短路径

```
双击 E:\WYKSY\install_v11.bat   （当前仓库版本；新构建会生成 install_vNN.bat）
UAC 弹窗点「是」
装完看它打印的进程清单
重启清单里「挂的不是最新版本」的每个应用
新开一个记事本，Win+Space 切到「语脉」，打字
```

就这样。下面都是细节和排障。

### install_vNN.bat 做了什么

脚本只有三步，实际输出以 `mo_reg` 为准：

```
Yumai install mo_ime_v11
  OK: DllUnregisterServer returned S_OK     注销旧注册
  OK: DllRegisterServer returned S_OK       注册新版本，并回读注册表验证
  注册表指向：E:\WYKSY\build\mo_ime_v11.dll
=== 正在加载 mo_ime*.dll 的进程 ===            列出占用进程，标出旧版本
  (没有进程加载，输入法当前未激活)         刚装完、还没切到语脉时正常
...
```

成功的关键输出：

```
  OK: DllRegisterServer returned S_OK
  注册表指向：E:\WYKSY\build\mo_ime_v11.dll
  全部是最新版本。                       已有应用加载 v11 时
```

刚装完显示「没有进程加载」是正常的，切到语脉并打一次字后再查；
如果末尾显示「其中 N 个挂的不是最新版本」，就按下面第二节重启对应应用。

### 需要管理员权限

注册写的是 `HKEY_LOCAL_MACHINE`，必须提权。脚本会自己请求 UAC。

---

## 二、🔴 装了不生效（最常见的坑）

### 症状

改的代码明明编译进去了，打字行为还是老样子。
或者「某个 bug 改了几轮都不消失」。

### 原因

**TSF 输入法 DLL 是每个进程各自加载的。**

注册表指向新版本，**不会更新已经运行的应用**。已经打开的 WorkBuddy / Edge /
记事本继续用它启动时加载的那份老 DLL，直到进程退出。

实测一台机器上同时挂着 8 个不同版本：

```
explorer.exe     -> mo_ime_v24.dll
msedgewebview2   -> mo_ime_v24.dll
DeepSeek Harness -> mo_ime_v25.dll
HarmOsWin        -> mo_ime_v27.dll
EdgeGameAssist   -> mo_ime_v29.dll
Puck             -> mo_ime_v30.dll
WorkBuddy-app    -> mo_ime_v32.dll
msedge           -> mo_ime_v32.dll
```

注册表指向 v33，但 WorkBuddy 握的是 v26 —— **几轮修复一次都没在屏幕上跑过。**

### 怎么查

```
E:\WYKSY\build\mo_reg.exe list v11
```

**后面的版本号要换成你实际装的**。给了版本号它会直接告诉你哪些进程挂的是旧版本：

```
=== 正在加载 mo_ime*.dll 的进程 ===
  WINWORD.EXE        -> E:\WYKSY\build\mo_ime_v11.dll
  WorkBuddy-app.exe  -> E:\WYKSY\build\mo_ime_v11.dll
  explorer.exe       -> E:\WYKSY\build\mo_ime_v10.dll

  其中 1 个挂的不是最新版本 —— 这些应用必须重启才会用上新 DLL。
```

**不带版本号就只列清单、不判新旧**：

```
E:\WYKSY\build\mo_reg.exe list
```

`install_vNN.bat` 会自动把版本号传进去，所以装完那一步的输出是准的。

**排查任何「改了没用」之前，先跑这一条。** 十次有八次是这个问题。

### 怎么修

重启列出来的每个应用。重启哪个就只影响哪个。

不需要重启的（除非要在里面打字）：

- `explorer.exe` —— 只在文件管理器里打字才用到，重启会让桌面闪一下
- `msedgewebview2.exe` —— 跟着 Edge 走，关掉 Edge 就没了

### 二次确认：DLL 里到底有没有那段代码

搜运行时日志里的诊断行。比如 v32 加了 `caret_rect: target=`：

```
grep -c "caret_rect: target=" E:\WYKSY\build\mo_ime.log
```

**结果是 0** 就说明 v32 压根没跑过，不用再查代码了。

---

## 三、为什么每版文件名都不一样

不是偷懒，是被迫的。

DLL 被进程加载后**文件被锁定**，`link.exe` 会报：

```
LINK : fatal error LNK1104: 无法打开文件"mo_ime_v34.dll"
```

所以每版编成 `mo_ime_vNN.dll`，绕开锁定。

**代价**就是上一节那个坑：老进程钉在各自的老版本上。

**长期该改成固定 `mo_ime.dll`**，装机前先结束占用进程再覆盖。但那样链接会失败，
需要先让所有进程退出 —— 这需要一个「先杀占用、再编译、再注册」的完整流程。

---

## 四、装机为什么会闪黑窗口（2026-12-11 已修）

### 老版本的症状

双击 `install_vNN.bat`，屏幕上闪一下黑色控制台窗口，装一次闪两下。

### 原因

老脚本调 `reg_helper.ps1`，那个脚本用 PowerShell 的 `Add-Type` **在运行时编译 C#**。
PowerShell 为此拉起 `csc.exe` 子进程，**每个子进程弹一个控制台窗口**。
脚本要注销 + 注册两次，所以闪两下。看着像病毒。

### 修法

换成原生 `tools/mo_reg.cpp`，纯 Win32：

```cpp
LoadLibraryW(dll) → GetProcAddress("DllRegisterServer") → 调用
```

**不起任何子进程，不弹任何窗口。**

```bat
rem 老写法（会闪）
powershell -File reg_helper.ps1 -Action register -Dll "%DLL%"

rem 新写法（不闪）
"%REG%" register "%DLL%"
```

`reg_helper.ps1` 已删除（2026-12 清理）；构建/安装只用原生 `mo_reg`。

---

## 五、运行时日志

位置：`E:\WYKSY\build\mo_ime.log`（DLL 同目录）

### 正常启动应该看到

```
load_dict E:\WYKSY\build\mo.mo: OK (7887 entries)
load_dict E:\WYKSY\build\word.mo: OK (393419 entries)
seed: 34 entries                      ← 有这行才说明 seed 生效
user_dict: loaded ...\user.mo         ← 首次运行会显示 not found
lexicon ready: 401343 entries
sinks: threadmgr=OK compartment=OK attrAtom=OK
```

### 关键判据

| 现象 | 含义 |
|---|---|
| 没有 `seed:` 行 | 跑的是旧 DLL（v31 之前不加载 seed） |
| `lexicon ready: 13xxxx` | 旧 DLL / 旧词库（现在是 401343） |
| `user_dict: not found` | 第一次装，正常 |
| 日志文件根本不更新 | 输入法没被加载，或跑的是别的路径的 DLL |

### 打字时的日志

```
candwin: n=20 size=350x69 at=(518,229) pre='jin tian' first='今天'
```

- `pre` —— 预编辑串（带音节空格）
- `first` —— 首候选文本
- `at` —— 候选窗左上角屏幕坐标
- `size` —— 窗口尺寸

**`pre` 完整但 `first` 只剩一两个字**，就是吞字，查 `generate_sentence` 的调用条件。

---

## 六、其他排障工具

| 场景 | 工具 |
|---|---|
| 确认系统认不认得「语脉」 | `build\mo_enum_ime.exe` |
| 查 compartment / 前台文档 / DLL 加载情况 | `build\mo_diag_state.exe` |
| 不注册就验证 COM 链路 | `build\mo_selftest.exe` |
| 查哪些进程占用 DLL | `build\mo_reg.exe list` |
| 看词库内容 | `build\mo_dict.exe dump build\word.mo` |
| 测候选质量 | `build\mo_cli.exe --sentence <拼音>` |

### 测候选质量用 --sentence

```bash
mo_cli.exe jintiantianqi            # 单段（generate）
mo_cli.exe --sentence jintiantianqi # 整句（generate_sentence）
```

**这两条是两套评分**，日常打字走整句。只测前者会漏掉一半问题 ——
之前「吞字」就是因为整句 DP 从没被调用过，而 `mo_cli` 不带 `--sentence` 时看起来正常。

---

## 七、卸载 / 清理

### 只卸载

```
build\mo_reg.exe unregister
```

省略 DLL 路径时注销注册表当前指向的版本；也可以显式传 DLL 路径。

### 系统状态异常时彻底清理

```
cleanup-all.bat   （管理员）
```

然后注销重新登录。

**反注册不会让已加载的 DLL 卸载**，必须让持有它的进程退出。

---

## 八、完整重装流程（改了 DLL 之后）

```
1. python build.py                             构建 + 测试 + 生成新的 install_vN.bat
2. build\mo_reg.exe list                       看谁占用
3. 关掉所有能打字的窗口（WorkBuddy / Edge / 记事本）
4. 双击新生成的 install_vN.bat                注册
5. 重新打开应用                                让它们加载新 DLL
6. 打字验证
```

**第 3 步和第 5 步不能省。** 省了就是「装了等于没装」。

---

## 九、历史坑位速查

| 时间 | 坑 | 现在怎么看 |
|---|---|---|
| 12-08 | TSF 链路从没加载词库 | `lexicon ready` 必须出现在日志里 |
| 12-09 | 候选窗「有框没字」三次 | `WS_EX_LAYERED` / `GWLP_USERDATA` / RT 尺寸 |
| 12-10 | 装了 8 个版本同时在跑 | `mo_reg.exe list` |
| 12-10 | 装机闪黑窗 | `Add-Type` 拉 `csc.exe` |
| 12-10 | 吞字 | `segs.size()` 判的是切分方案数不是音节数 |
| 12-11 | 英文模式吞键 | `!test_only` 让 Test/Down 答案不一致 |
| 12-11 | 末尾半音节塌成单字 | 前缀分支 `h.consume != py.size()` 丢词 |