# reference / tsf-text-service

这里放的是 **WI 的 TSF 文本服务**（C++/CMake 的 TIP DLL）的**只读参考副本**。

## YY 不使用它：不构建、不注册、不接入

- 原始位置：`E:\WI\src\WI.Speech.Tsf`（WI 侧同样**已停用**，其 README 明确写着"不要注册"）。
- 停用原因（2026-12-02 事故）：TIP 会被系统加载进**每一个**使用文本服务的进程（explorer / Edge / 各客户端）。
  它曾在 `ITfKeyEventSink::OnKeyUp` 里吞掉右 Alt 抬键，而"不吞"的开关只在 `Deactivate()` 里复位 —— 系统不保证调用它。
  结果：explorer 里 Alt 抬起永远被吃掉，**整个桌面的右键菜单、Alt 快捷键、截图热键全部失灵**。
- YY 的文本落地走**纯外部注入**：`YY.Interop\UiaInject`（UIA 读写/设焦点/打字+读回验证）+ `YY.Interop\TextInject`（EM_REPLACESEL / SendInput）。

## 如果将来要启用，必须先做这些（否则会出事）

1. 换**新的 CLSID / Profile GUID**（现有 GUID 已被 WI 占用，同机注册会互相覆盖）；
2. 改 DLL 名、命名管道名、消息窗口类名（现在都还是 `WI.Speech.Tsf.*`）；
3. 把 `install.ps1` / `register*.ps1` / `register.cmd` / `test\*` 里所有 `E:\WI\...` 硬编码路径改到 YY；
4. 重新做**桌面级**回归（explorer 右键、Alt 快捷键、截图热键、输入法切换），并保留"一键反注册"。

> 目录内文件保持 WI 原样（未改名、未改路径），因为它只是参考，不是 YY 的一部分。
