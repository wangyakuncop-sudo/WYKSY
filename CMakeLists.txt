cmake_minimum_required(VERSION 3.20)
project(mo_ime CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 静态链接 CRT：TSF 组件被 ctfmon/explorer 加载，那些进程不一定有 VC++ 运行库。
# 动态链接会让 DLL 在加载阶段就失败，而且失败得毫无提示。
# 注意 mo_key_safety / mo_selftest 这些测试目标也需要同样设置，否则 CRT 冲突。
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
if(MSVC)
  add_compile_options(/utf-8 /W3)
else()
  add_compile_options(-Wall -Wextra)
endif()

# ---- 引擎层（不依赖任何 Windows API）----
add_library(mo_engine STATIC
  src/engine/syllable.cpp
  src/engine/lexicon.cpp
  src/engine/cand.cpp
  src/engine/trigger.cpp
  src/engine/symbols_data.cpp
  src/engine/seed.cpp)
target_include_directories(mo_engine PUBLIC src)

# ---- 用户词库安全层 / 语音上下文 ----
# user.mo 的跨进程锁、原子写、增量合并都在这层；TextService、mo_cli、
# 语音同步工具共用同一套协议，避免各自实现出不同的写回语义。
add_library(mo_userdict STATIC
  src/userdict/store.cpp
  src/tsf/voice_context.cpp)
target_link_libraries(mo_userdict PUBLIC mo_engine shell32 ole32)

# ---- 测试 ----
enable_testing()
add_executable(mo_test tests/test_syllable.cpp)
target_link_libraries(mo_test PRIVATE mo_engine)
add_test(NAME mo_test COMMAND mo_test)

add_executable(mo_engine_test tests/test_engine.cpp)
target_link_libraries(mo_engine_test PRIVATE mo_engine)
add_test(NAME mo_engine_test COMMAND mo_engine_test)

add_executable(mo_userdict_test tests/test_userdict.cpp)
target_link_libraries(mo_userdict_test PRIVATE mo_userdict)
add_test(NAME mo_userdict_test COMMAND mo_userdict_test)

# ---- 语音短语 -> 个人词库 同步工具（原生，不依赖 Python / mo_cli）----
add_executable(mo_dict_sync tools/dict_sync.cpp)
target_link_libraries(mo_dict_sync PRIVATE mo_userdict)

# ---- 命令行试打工具 ----
add_executable(mo_cli tools/cli.cpp)
target_link_libraries(mo_cli PRIVATE mo_engine mo_userdict)  # mo_ai 见下方补链

# ---- TSF 自测（进程内加载 DLL，不注册不重启）----
add_executable(mo_selftest tools/selftest.cpp)
target_link_libraries(mo_selftest PRIVATE mo_engine ole32 uuid)
add_dependencies(mo_selftest mo_ime)

# ---- 输入法枚举自测（直接问 TSF，不经 Win+Space）----
add_executable(mo_enum_ime tools/enum_ime.cpp)
target_link_libraries(mo_enum_ime PRIVATE ole32)

# ---- 输入法状态诊断（不需要重装）----
add_executable(mo_diag_state tools/diag_state.cpp)
target_link_libraries(mo_diag_state PRIVATE ole32)
add_dependencies(mo_diag_state mo_ime)

# ---- DLL 加载诊断（依赖缺失 / 位数不匹配 / 导出不全）----
add_executable(mo_diag_load tools/diag_load.cpp)

# ---- CC-CEDICT 词库生成 ----
add_executable(mo_cedict tools/gen_cedict.cpp)
target_link_libraries(mo_cedict PRIVATE mo_engine)

# ---- 词库编译工具 ----
add_executable(mo_dict tools/build_dict.cpp)

# 注册工具：纯 Win32，不做运行时编译，装输入法时不会弹控制台窗口。
# 之前用 reg_helper.ps1 的 Add-Type 拉 csc.exe，装一次黑窗闪两下。
add_executable(mo_reg tools/mo_reg.cpp)
target_link_libraries(mo_reg PRIVATE advapi32)
target_link_libraries(mo_dict PRIVATE mo_engine)

# ---- AI 重排：复用 SRF 的业务层（core/logic，18 个源文件，零 librime 依赖）----
# SRF_LOGIC_DIR 指向项目内的 third_party/srf/logic；只编译业务层，不碰它的 model/runtime/engine。
set(SRF_LOGIC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/srf/logic" CACHE PATH "SRF 业务层源码目录")
# Yumai 重排模型目录：yumai.gguf + yumai.vocab.txt，随项目保存在 models/yumai/。
# 权重来自 Suzu-UER6-PG200 的再分发（见 THIRD_PARTY_NOTICES.md），本项目只重命名分发文件。
set(MO_AI_MODEL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/models/yumai" CACHE PATH "Yumai 重排模型目录")
# v10 及更早的已有缓存仍指向 models/suzu；自动迁移，否则拉取改名提交后
# 会静默找不到模型（CACHE 变量不会跟随这里的默认值）。
if (MO_AI_MODEL_DIR STREQUAL "${CMAKE_CURRENT_SOURCE_DIR}/models/suzu")
  message(STATUS "MO_AI_MODEL_DIR 从旧路径迁移到 models/yumai")
  set(MO_AI_MODEL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/models/yumai" CACHE PATH "Yumai 重排模型目录" FORCE)
endif()
# 不用 "${SRF_LOGIC_DIR}/.." 直接拼进 include —— 那样会留下 logic/.. 段，
# 生成到编译命令里就是 -IE://.../logic//..，MSVC 在某些情况下
# 解析不出预期目录，报「找不到 logic/shared.h」。取父目录两种写法都
# 试过，只有显式写死的绝对路径能稳。
get_filename_component(SRF_ROOT "${SRF_LOGIC_DIR}/.." ABSOLUTE)

add_library(mo_ai STATIC
  src/ai/mo_backend.cpp
  src/ai/host_context.cpp
  src/ai/cand_bridge.cpp
  src/ai/engine_holder.cpp
  # 配置读取必须编进 mo_ai：它被静态库内部引用（cand_bridge 读 ai_rerank），
  # 而 mo_cli / mo_key_safety / mo_ai_test 都链 mo_ai 但不链 mo_ime。
  # 只放 mo_ime 会导致那几个可执行文件 LNK2019。
  src/tsf/settings.cpp
  ${SRF_LOGIC_DIR}/utf8.cpp
  ${SRF_LOGIC_DIR}/clock.cpp
  ${SRF_LOGIC_DIR}/json.cpp
  ${SRF_LOGIC_DIR}/files.cpp
  ${SRF_LOGIC_DIR}/rank_unified.cpp
  ${SRF_LOGIC_DIR}/glyph_guard.cpp
  ${SRF_LOGIC_DIR}/personal_pairs.cpp
  ${SRF_LOGIC_DIR}/recent_words.cpp
  ${SRF_LOGIC_DIR}/select_info.cpp
  ${SRF_LOGIC_DIR}/context_text.cpp
  ${SRF_LOGIC_DIR}/input_log.cpp
  ${SRF_LOGIC_DIR}/ai_backend.cpp
  ${SRF_LOGIC_DIR}/shared.cpp
  ${SRF_LOGIC_DIR}/filter_config.cpp
  ${SRF_LOGIC_DIR}/mixed_preedit.cpp
  ${SRF_LOGIC_DIR}/rerank_filter.cpp
  ${SRF_LOGIC_DIR}/rerank_processor.cpp
  ${SRF_LOGIC_DIR}/ab_question.cpp)
target_include_directories(mo_ai PUBLIC src ${SRF_ROOT})

# ---- 推理核心：SRF 的 suzu_model + suzu_runtime（llama.cpp 封装）
#
# 为什么必须编这个：SRF 业务层（mo_ai）的排序**依赖模型打分**。上一轮
# 把 backend 传 nullptr 试过，跑 2.7ms 一行都没改 —— RerankFilter 走到
# score 拿回 ok=false 就直接 return orig。没有模型，业务层等于空转。
#
# 模型权重：Suzu-UER6-PG200（52.8MB，Q8_0）的再分发，分发文件为 models/yumai/yumai.gguf。
# rime_llm.dll 是给 Rime 的 Lua 模块（只导出 luaopen_rime_llm），
# MoIME 用不上，必须自己编纯 C++ 的 Engine。
#
# 代价：llama.cpp 全量编译比较久（首次约几分钟），之后增量很快。
# 依赖根按 SRF 仓库自己的布局：third_party/srf/third_party_deps 下有 Lua，
# llama.cpp 在项目 third_party/llama.cpp。
# ⚠️ CACHE 变量一旦写进 CMakeCache.txt 就不再被这里的 set() 覆盖 ——
# 改这几行后必须 python build.py --clean 或删 build/CMakeCache.txt，
# 否则还是旧路径（第一版就卡在这，一直报「找不到 Lua」）。
set(SUZU_DEPS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/srf/third_party_deps" CACHE PATH "SRF 第三方源码根")
set(SUZU_LLAMA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llama.cpp" CACHE PATH "llama.cpp 源码目录")
set(SUZU_LUA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/srf/third_party_deps/lua-5.4.6/src" CACHE PATH "Lua 5.4.6 src")
set(SUZU_TEST_HOOKS OFF CACHE BOOL "")
set(SUZU_BUILD_LUA_MODULE OFF CACHE BOOL "")
set(SUZU_BUILD_CLIENT OFF CACHE BOOL "")
set(SUZU_BUILD_DAEMON OFF CACHE BOOL "")
set(SUZU_BUILD_TESTS OFF CACHE BOOL "")
add_subdirectory(${SRF_ROOT} ${CMAKE_BINARY_DIR}/srf_core EXCLUDE_FROM_ALL)
# mo_cli 要和真机同构：generate + rerank 两步走。补链放这里是因为
# mo_ai 在上面还没定义，提前写 target_link_libraries 会被 CMake
# 当成库名 -lmo_ai 处理，链接期报错。
target_link_libraries(mo_cli PRIVATE mo_ai)
target_include_directories(mo_cli PRIVATE ${SRF_ROOT})
target_link_libraries(mo_ai PUBLIC mo_engine)
# 推理核心：业务层的排序靠模型打分，没有它等于空转（见 engine_holder.h）
target_link_libraries(mo_ai PUBLIC suzu_runtime)
# 模型路径由构建时确定，避免源码里散落外部仓库的绝对路径。
target_compile_definitions(mo_ai PRIVATE MO_AI_MODEL_DIR="${MO_AI_MODEL_DIR}")
# engine_holder 要 include "runtime/engine.h" / "logic/ai_backend.h"，
# 都在 SRF core 根下，已有 PUBLIC include；这里再链一次是保险
# cand_bridge 把 engine::Candidate 和 SRF 的 Cand 对接，需要 mo_engine 类型
if(MSVC)
  target_compile_options(mo_ai PRIVATE /utf-8)
endif()

add_executable(mo_ai_test tests/test_ai.cpp)
target_link_libraries(mo_ai_test PRIVATE mo_ai)
add_test(NAME mo_ai_test COMMAND mo_ai_test)

# ---- 按键安全阀：吃不下就别吃 ----
# TSF 组件必须先过这一关再注册：组合串建不成时，字母/数字/空格必须放行。
add_executable(mo_key_safety tests/test_key_safety.cpp
  src/tsf/text_service.cpp
  src/tsf/dll_main.cpp
  src/tsf/display_attribute.cpp
  src/tsf/compartment_sink.cpp
  src/tsf/lang_bar.cpp
  src/tsf/usage_log.cpp)
# mo_ai 也要链：test_key_safety 直接编译 text_service.cpp，而后者调用了
# mo::ai::rerank_candidates。不链就是链接期 undefined symbol。
target_link_libraries(mo_key_safety PRIVATE mo_engine mo_ui mo_ai mo_userdict
                                            ole32 oleaut32 shlwapi user32 gdi32)
target_include_directories(mo_key_safety PRIVATE ${SRF_ROOT})
add_test(NAME mo_key_safety COMMAND mo_key_safety)

# ---- 候选窗（Direct2D）----
add_library(mo_ui STATIC src/ui/candidate_window.cpp)
target_link_libraries(mo_ui PUBLIC mo_engine d2d1 dwrite dwmapi)

# 候选窗渲染自测：离屏渲染 + 逐像素判定，不开窗口、不注册输入法。
# 以前候选窗出问题只能靠人工看截图，三个 bug 症状一样分不出来，一次编译一轮试错。
add_executable(mo_candwin_test tests/test_candwin.cpp)
target_link_libraries(mo_candwin_test PRIVATE mo_ui mo_engine d2d1 dwrite dwmapi
                                              ole32 windowscodecs)
add_test(NAME mo_candwin_test COMMAND mo_candwin_test)

# 语言栏按钮自测：验证 ITfLangBarItemButton 的字段与图标生成。
add_executable(mo_lang_bar_test tests/test_lang_bar.cpp src/tsf/lang_bar.cpp)
target_include_directories(mo_lang_bar_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(mo_lang_bar_test PRIVATE ole32 user32 gdi32)
add_test(NAME mo_lang_bar_test COMMAND mo_lang_bar_test)

# 光标探针：验 GetGUIThreadInfo 能否读到前台窗口的光标矩形。
# 候选窗定位改用这条路之后，先确认它本身有数据，免得又是「编译过但真机不行」。
add_executable(mo_probe_caret tests/probe_caret.cpp)
target_link_libraries(mo_probe_caret PRIVATE user32)

# 光标探针 v2：对比「前台窗口」和「焦点窗口」读到的 rcCaret 是否一致。
add_executable(mo_probe_caret2 tests/probe_caret2.cpp)
target_link_libraries(mo_probe_caret2 PRIVATE user32)

# 模拟打字：用 SendInput 往前台窗口发键，验证 OnKeyDown 是否被触发。
# 不再依赖人工开记事本、手打拼音、再回报结果。
add_executable(mo_probe_type tests/probe_type.cpp)
target_link_libraries(mo_probe_type PRIVATE user32)

# 词库 lookup 探针：验证多音节数组能否查到词。
# 整句 DP 全靠它，查不到「jin,tian」就切不出「今天」。
add_executable(mo_probe_lookup tests/probe_lookup.cpp)
target_link_libraries(mo_probe_lookup PRIVATE mo_engine)

# 列窗口：给探针找目标用。中文标题直接打印，绕开命令行传参的编码问题。
add_executable(mo_list_windows tests/list_windows.cpp)
target_link_libraries(mo_list_windows PRIVATE user32)

# ---- TSF 输入法前端（COM 组件，输出 DLL）----
add_library(mo_ime SHARED
  src/tsf/dll_main.cpp
  src/tsf/text_service.cpp
  src/tsf/display_attribute.cpp
  src/tsf/compartment_sink.cpp
  src/tsf/lang_bar.cpp
  src/tsf/usage_log.cpp
  src/tsf/settings.cpp)
# TSF 接口是纯 COM vtable，靠 CoCreateInstance 用，不需要 msctf 导入库
# uuid.lib 提供 GUID_TFCAT_TIP_KEYBOARD 等 category GUID 的定义
# mo_ai：SRF 业务层（core/logic）。
#
# 之前 mo_ai 只被 mo_ai_test 链接，**生产路径上从来没接上** —— 也就是说
# Rime 生态那套「统一排序 / 词图 / 两阶段拼接 / 个人词频 / 纠错记忆」
# 全在仓库里躺着，输入法一个都没用。而我一直在 engine/cand.cpp 里手写
# 这些逻辑，反复修不完的排序问题根子就在这里。
#
# 链接进来先从「backend 传 nullptr」开始：模型推理会拖慢打字，
# 而不带模型的业务层排序（词图 + 两阶段拼接）本身就能改善候选。
# 模型等确认延迟可接受再开。
target_link_libraries(mo_ime PRIVATE mo_engine mo_ui mo_ai mo_userdict
                      ole32 oleaut32 shlwapi user32 gdi32 uuid)
# mo_ai 的 include 是 PUBLIC 的，理论上会传过来；实测 text_service.cpp
# 仍然找不到 logic/shared.h。直接显式加一份，比追 CMake 的传递规则省事。
target_include_directories(mo_ime PRIVATE ${SRF_ROOT})
target_link_options(mo_ime PRIVATE /DEF:${CMAKE_CURRENT_SOURCE_DIR}/src/tsf/mo_ime.def)
# 输出名带版本：DLL 被 explorer 等进程加载时会锁住文件，覆盖不了。
# 每次编译换一个名字，安装脚本指向最新的那个。
set(MO_IME_OUT "mo_ime_dll" CACHE STRING "输出文件名（不带 .dll）")
set_target_properties(mo_ime PROPERTIES OUTPUT_NAME "${MO_IME_OUT}")

# ---- 词库同步 ----
# mo_cli 找词库的顺序是「exe 同目录 > 当前目录 > data/」，所以构建目录里那份
# 会被优先加载。以前这两个 .mo 是手工 cp 进去的，没人记得同步，结果改了
# char.tsv、重新 mo_dict build 之后，验证跑的还是旧词库 —— 白改。
# 挂个 copy_if_different，源文件一变就自动跟上。
#
# 注意：改 data/char.tsv 或 data/word.tsv 之后仍要先跑
#   mo_dict build data/char.tsv data/mo.mo
#   mo_dict build data/word.tsv data/word.mo
# 这里只管把 .mo 搬进构建目录，不管 .tsv → .mo 的编译。
foreach(mo_dict_file mo word)
  add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/${mo_dict_file}.mo
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/data/${mo_dict_file}.mo
            ${CMAKE_BINARY_DIR}/${mo_dict_file}.mo
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/${mo_dict_file}.mo
    COMMENT "同步词库 ${mo_dict_file}.mo"
    VERBATIM)
  add_custom_target(copy_${mo_dict_file}_mo ALL
    DEPENDS ${CMAKE_BINARY_DIR}/${mo_dict_file}.mo)
endforeach()



# UIA 探针：诊断 HostContext 读不到文字的原因（纯工具，不进安装）
add_executable(mo_uia_probe tools/uia_probe.cpp)
target_link_libraries(mo_uia_probe PRIVATE ole32 UIAutomationCore)
