// 用户配置：一个很小的 INI 读取器。
//
// 为什么需要它
// ------------
// 之前所有开关都靠环境变量（MO_RERANK / MO_TRACE_NOISY / MO_TRACE_LEARN）。
// 这在开发机上能用，但**对真实用户完全无效** —— 输入法 DLL 是被 TSF
// 加载进各个应用进程的，那些进程的环境变量是应用自己启动时继承的，
// 用户不可能为「记事本」「浏览器」逐个设置。
//
// 实测代价：v91 的 learn_word 追踪用 MO_TRACE_LEARN 控制，
// 装上跑了两轮才发现「日志安静如鸡」，因为真实进程里没这个变量。
//
// 所以改成文件配置：%APPDATA%\MoIME\settings.ini
// 用户改一行、重开应用就生效，不需要懂环境变量。
//
// 格式刻意做得极简（key=value，支持 ; 和 # 注释），不引入 JSON 解析依赖 ——
// 这个模块要在每个有输入框的进程里跑，体积和启动开销都要省。
#pragma once

#include <string>

namespace mo::config {

// 取值。找不到文件或键就用 def。
// 每次调用都读文件，不缓存 —— 配置文件很小（几百字节），而且
// 用户改完期望「重开应用就生效」，缓存反而制造「改了没用」的困惑。
// 调用点都在初始化路径上（激活输入法时一次），不在热路径。
bool get_bool(const char * key, bool def);
int get_int(const char * key, int def, int lo, int hi);
std::string get_str(const char * key, const std::string & def);

// 配置文件完整路径（%APPDATA%\MoIME\settings.ini）。
std::string path();

// 文件不存在时按这些默认值写一份，方便用户照着改。
// 只写缺失的键，不覆盖用户已经改过的值。
void ensure_defaults();

// 写一个键。用于「记住上次状态」这类运行时偏好。
//
// 只改/追加那一行，不重写整个文件 —— 配置文件是用户手改的，
// 整文件重写会把用户的注释和排版全抹掉。
bool set_str(const char * key, const std::string & value);

// 把解析到的全部键吐出来（诊断用）。
// 开关不生效时先分清三种情况：文件没读到 / 键名写错 / 值不认识 ——
// 三者都表现为「读出来是默认值」，不打出来分不清。
void dump_all(void (*emit)(const char * line));

}  // namespace mo::config