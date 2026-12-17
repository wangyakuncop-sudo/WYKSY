#include "settings.h"

#include <windows.h>

#include <cstdlib>
#include <fstream>
#include <vector>
#include <sstream>
#include <unordered_map>

namespace mo::config {
namespace {

// 极简 INI 解析：只认 「key = value」 和 [section]（section 名忽略）。
//
// 不做 section 嵌套是因为配置项只有十几个，分组反而增加认知负担。
// 遇到 [xxx] 就跳过，这样用户从别处抄来的带分组的配置也不会解析失败。
std::unordered_map<std::string, std::string> load() {
    std::unordered_map<std::string, std::string> kv;
    std::ifstream in(path());
    if (!in) return kv;

    std::string line;
    while (std::getline(in, line)) {
        // 去 BOM（记事本另存为 UTF-8 会加）
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);

        // 去行首空白
        const size_t b = line.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) continue;
        line.erase(0, b);

        if (line.empty()) continue;
        if (line[0] == ';' || line[0] == '#') continue;   // 注释
        if (line[0] == '[') continue;                      // section，忽略

        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        // 去值的前导空白。这一步不能省：`ai_rerank = 1` 里等号后面
        // 通常有一个空格，不剥掉的话值是 " 1"，truthy 认不出来，
        // 静默落回默认值 —— 表现就是「配置改了但不生效」。
        const size_t vb = v.find_first_not_of(" \t");
        v = (vb == std::string::npos) ? "" : v.substr(vb);
        // 去尾部空白。
        //
        // 🔴 find_last_not_of 返回的是「最后一个非空白字符的下标」，
        // 所以 substr 的长度必须是 idx + 1。写成 substr(0, idx) 会把
        // 那个字符一起截掉 —— 实测 "ai_rerank = 1" 解析成
        // key="ai_reran"、value=""：键尾少一个字符，值整个空掉。
        // 两个开关都读不到，全都静默落回默认值，看起来像「配置没生效」。
        const size_t ve = v.find_last_not_of(" \t\r\n");
        v = (ve == std::string::npos) ? "" : v.substr(0, ve + 1);
        const size_t ke = k.find_last_not_of(" \t\r\n");
        k = (ke == std::string::npos) ? "" : k.substr(0, ke + 1);
        // 不处理引号：配置项只有 0/1 和数字，加了引号反而会在值里留下
        // 引号字符（第一版想「顺便支持 "true"」，结果测试里 quoted 的值
        // 带着引号，说明那段剥离写法没对上）。少一个特性，少一处 bug。
        if (!k.empty()) kv[k] = v;
    }
    return kv;
}

bool truthy(const std::string & v) {
    if (v.empty()) return false;
    if (v == "1" || v == "true" || v == "yes" || v == "on" || v == "TRUE" || v == "True")
        return true;
    if (v == "0" || v == "false" || v == "no" || v == "off" || v == "FALSE" || v == "False")
        return false;
    // 认不出来的值按 false 处理：宁可不生效，也不要在用户写错时
    // 意外打开一个还没调好的功能。
    return false;
}

}  // namespace

std::string path() {
    char buf[MAX_PATH] = {0};
    if (GetEnvironmentVariableA("APPDATA", buf, MAX_PATH) == 0) return {};
    return std::string(buf) + "\\MoIME\\settings.ini";
}

bool get_bool(const char * key, bool def) {
    if (!key) return def;
    const auto kv = load();
    const auto it = kv.find(key);
    if (it == kv.end()) return def;
    return truthy(it->second);
}

int get_int(const char * key, int def, int lo, int hi) {
    if (!key) return def;
    const auto kv = load();
    const auto it = kv.find(key);
    if (it == kv.end()) return def;
    char * end = nullptr;
    const long v = std::strtol(it->second.c_str(), &end, 10);
    if (end == it->second.c_str()) return def;   // 不是数字
    if (v < lo) return lo;
    if (v > hi) return hi;
    return static_cast<int>(v);
}

std::string get_str(const char * key, const std::string & def) {
    if (!key) return def;
    const auto kv = load();
    const auto it = kv.find(key);
    return it == kv.end() ? def : it->second;
}

// 把解析到的全部键打印出来（诊断用：`mo_cli --settings` 会调它）。
// 为什么需要：开关不生效时，第一个要分清的问题是「文件没读到」还是
// 「键名写错」还是「值不认识」—— 三个都表现为「读出来是默认值」。
void dump_all(void (*emit)(const char * line)) {
    const auto kv = load();
    if (kv.empty()) { if (emit) emit("(empty: file not read, or no key=value)"); return; }
    for (const auto & [k, v] : kv) {
        std::string line = "  " + k + " = " + v;
        if (emit) emit(line.c_str());
    }
}

bool set_str(const char * key, const std::string & value) {
    if (!key || !*key) return false;
    const std::string p = path();
    if (p.empty()) return false;

    // 逐行读进来，改匹配的那行，没有就追加一行。注释和空行原样保留 ——
    // 用户可能手写过注释，整文件重写会把它们全抹掉。
    std::vector<std::string> lines;
    {
        std::ifstream in(p);
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
    }

    const std::string want = std::string(key);
    bool found = false;
    for (auto & line : lines) {
        const size_t b = line.find_first_not_of(" \t");
        if (b == std::string::npos) continue;
        if (line[b] == ';' || line[b] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(b, eq - b);
        const size_t ke = k.find_last_not_of(" \t");
        if (ke != std::string::npos) k.erase(ke + 1);
        if (k == want) {
            // 等号后保留一个空格，跟手写的风格一致
            line = want + " = " + value;
            found = true;
            break;
        }
    }
    if (!found) lines.push_back(want + " = " + value);

    const size_t pos = p.find_last_of('\\');
    if (pos != std::string::npos) CreateDirectoryA(p.substr(0, pos).c_str(), nullptr);

    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    for (const auto & l : lines) out << l << "\n";
    return out.good();
}

void ensure_defaults() {
    const std::string p = path();
    if (p.empty()) return;

    // 目录可能不存在（首次运行）
    const size_t pos = p.find_last_of('\\');
    if (pos != std::string::npos) {
        const std::string dir = p.substr(0, pos);
        CreateDirectoryA(dir.c_str(), nullptr);   // 已存在会返回 ERROR_ALREADY_EXISTS，忽略
    }

    if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES) return;   // 已有配置，不动

    std::ofstream out(p, std::ios::binary);
    if (!out) return;
    out << "; 语脉 输入法配置\n"
           "; 改完保存，重开应用（或重新切换输入法）生效。\n"
           "; 值写 1/0 或 true/false 都可以。\n"
           "\n"
           "; AI 重排：默认关。实测在无相关上文时 10 个常用词有 4 个被改错。\n"
           "; 想试就改成 1，但请先接受它会偶尔把「对不起」排成「其」。\n"
           "ai_rerank = 0\n"
           "\n"
           "; 每页候选数（5~10）\n"
           "page_size = 9\n"
           "\n"
           "; 启动时是否默认中文模式（1 中文 / 0 英文）\n"
           "start_chinese = 1\n";
}

}  // namespace mo::config