# 第三方组件与数据许可说明

本文件说明仓库中第三方来源的许可证。它只覆盖第三方组件；项目自身整体采用
GPL-3.0（见根目录 LICENSE）。

## GPL-3.0

- `third_party/srf/`：AI 重排业务层与推理适配代码，来自 suzu-ime 项目；
  上游声明为 GPL-3.0。完整许可证文本见 [LICENSES/GPL-3.0.txt](LICENSES/GPL-3.0.txt)。
- `data/word.tsv`：包含来自 [gaboolic/rime-frost](https://github.com/gaboolic/rime-frost)
  （GPL-3.0）的词条。基于这些词条再分发时，需要遵守 GPL-3.0。

## CC BY-SA 4.0

- `data/word.tsv`：包含来自 CC-CEDICT 的词条；CC-CEDICT 相关说明见
  [data/CC-CEDICT-LICENSE.txt](data/CC-CEDICT-LICENSE.txt)。CC BY-SA 4.0 的
  署名与相同方式共享要求仍需保留。

## MIT

- `third_party/llama.cpp/`：MIT，完整文本见
  [third_party/llama.cpp/LICENSE](third_party/llama.cpp/LICENSE)。
- `third_party/srf/third_party_deps/lua-5.4.6/`：Lua 5.4.6，MIT；版权声明与
  许可文本保存在 Lua 源码头文件（如 `src/lua.h` 末尾）。

## Unicode 数据

- `data/char.tsv`：从 Unicode Unihan 数据生成，使用 Unicode 数据许可；下载与
  再分发时应保留 Unicode 的版权与许可声明（见 unicode.org/license.txt）。

## 模型文件

- `models/yumai/yumai.gguf` 与 `yumai.vocab.txt`（原文件名 `suzu.gguf` / `suzu.vocab.txt`）：
  来自 Suzu-UER6-PG200 模型发布。`yumai` 只是本项目的分发命名，不代表本项目训练或拥有
  该权重；来源与许可仍归上游。其许可应以其模型卡/发布方说明为准。仓库中目前没有单独的
  模型许可文件，若再分发这些模型文件，请先核实模型许可。