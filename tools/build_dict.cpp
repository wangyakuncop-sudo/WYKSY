// 词库编译工具：把文本词表编译成 mo.dict 二进制。
//
// 输入 TSV（UTF-8，每行一条）：
//   词<TAB>拼音<TAB>权重
//   拼音音节之间用空格分隔，ü 写作 v
//   例：今天<TAB>jin tian<TAB>900
//
// 用法：
//   mo_dict build <in.tsv> <out.mo>     编译
//   mo_dict dump  <in.mo>               打印（验证用）
//   mo_dict stat  <in.mo>               统计
//   mo_dict merge <a.mo> <b.mo> <out>   合并两个词库（权重相加）
//
// 校验：拼音必须全是合法音节；空行与 # 开头的行跳过；重复词条权重相加。
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/lexicon.h"
#include "engine/syllable.h"

using namespace mo::engine;

namespace {

std::vector<std::string> split_ws(const std::string & s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ' ' || c == '\t') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::vector<std::string> split_tab(const std::string & s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == '\t') { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}

// 校验拼音串：每个音节都合法
bool valid_pinyin(const std::vector<std::string> & py, std::string * why) {
    for (const auto & s : py) {
        Syllable syl;
        if (match_syllable(s, 0, &syl) != s.size()) {
            if (why) *why = "非法音节: " + s;
            return false;
        }
    }
    return true;
}

int cmd_build(const std::string & in, const std::string & out) {
    std::ifstream f(in, std::ios::binary);
    if (!f) { std::fprintf(stderr, "打不开 %s\n", in.c_str()); return 1; }
    std::string line;
    size_t lines = 0, bad = 0, dup = 0;
    // key = 词 + 拼音串，同 key 的权重相加
    std::map<std::string, Entry> m;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines++;
        if (line.empty() || line[0] == '#') continue;
        const auto cols = split_tab(line);
        if (cols.size() < 2) { bad++; continue; }
        Entry e;
        e.word = cols[0];
        e.py = split_ws(cols[1]);
        e.weight = cols.size() >= 3 ? std::atof(cols[2].c_str()) : 1.0;
        if (e.word.empty() || e.py.empty()) { bad++; continue; }
        std::string why;
        if (!valid_pinyin(e.py, &why)) {
            std::fprintf(stderr, "  跳过 [%s] %s\n", e.word.c_str(), why.c_str());
            bad++;
            continue;
        }
        std::string key = e.word;
        for (const auto & s : e.py) key += '\x01' + s;
        auto it = m.find(key);
        if (it != m.end()) { it->second.weight += e.weight; dup++; }
        else m[key] = e;
    }
    std::vector<Entry> es;
    es.reserve(m.size());
    for (auto & kv : m) es.push_back(std::move(kv.second));

    Lexicon lex;
    lex.load(std::move(es));
    if (!lex.save_file(out)) { std::fprintf(stderr, "写不了 %s\n", out.c_str()); return 1; }
    std::printf("编译完成: %zu 条（读 %zu 行，跳过 %zu 条，合并重复 %zu 条）-> %s\n",
                lex.size(), lines, bad, dup, out.c_str());
    return 0;
}

int cmd_dump(const std::string & in) {
    Lexicon lex;
    if (!lex.load_file(in)) { std::fprintf(stderr, "读不了 %s\n", in.c_str()); return 1; }
    for (const auto & e : lex.entries()) {
        std::printf("%s\t", e.word.c_str());
        for (size_t i = 0; i < e.py.size(); i++) std::printf("%s%s", i ? " " : "", e.py[i].c_str());
        std::printf("\t%g\n", e.weight);
    }
    std::printf("共 %zu 条\n", lex.size());
    return 0;
}

int cmd_stat(const std::string & in) {
    Lexicon lex;
    if (!lex.load_file(in)) { std::fprintf(stderr, "读不了 %s\n", in.c_str()); return 1; }
    size_t c1 = 0, c2 = 0, c3 = 0, c4 = 0, cmore = 0;
    double wsum = 0, wmax = 0;
    std::unordered_map<std::string, int> syll;
    for (const auto & e : lex.entries()) {
        switch (e.py.size()) {
            case 1: c1++; break;
            case 2: c2++; break;
            case 3: c3++; break;
            case 4: c4++; break;
            default: cmore++; break;
        }
        wsum += e.weight;
        if (e.weight > wmax) wmax = e.weight;
        for (const auto & s : e.py) syll[s]++;
    }
    std::printf("词条总数: %zu\n", lex.size());
    std::printf("  单字 %zu  双字 %zu  三字 %zu  四字 %zu  五字+ %zu\n", c1, c2, c3, c4, cmore);
    std::printf("  权重合计 %.0f  最大 %.0f  平均 %.1f\n", wsum, wmax, lex.size() ? wsum / lex.size() : 0);
    std::printf("  不同音节 %zu 个\n", syll.size());
    return 0;
}

int cmd_merge(const std::string & a, const std::string & b, const std::string & out) {
    Lexicon la, lb;
    if (!la.load_file(a)) { std::fprintf(stderr, "读不了 %s\n", a.c_str()); return 1; }
    if (!lb.load_file(b)) { std::fprintf(stderr, "读不了 %s\n", b.c_str()); return 1; }
    std::map<std::string, Entry> m;
    auto add = [&](const auto & es) {
        for (const auto & e : es) {
            std::string key = e.word;
            for (const auto & s : e.py) key += '\x01' + s;
            auto it = m.find(key);
            if (it != m.end()) it->second.weight = std::max(it->second.weight, e.weight);
            else m[key] = e;
        }
    };
    add(la.entries());
    add(lb.entries());
    std::vector<Entry> es;
    es.reserve(m.size());
    for (auto & kv : m) es.push_back(std::move(kv.second));
    Lexicon lex;
    lex.load(std::move(es));
    if (!lex.save_file(out)) { std::fprintf(stderr, "写不了 %s\n", out.c_str()); return 1; }
    std::printf("合并完成: %zu 条 -> %s\n", lex.size(), out.c_str());
    return 0;
}

void usage() {
    std::printf(
        "mo_dict —— 词库编译工具\n"
        "  mo_dict build <in.tsv> <out.mo>      从 TSV 编译\n"
        "  mo_dict dump  <in.mo>                打印词条\n"
        "  mo_dict stat  <in.mo>                统计\n"
        "  mo_dict merge <a.mo> <b.mo> <out.mo> 合并（权重取大）\n"
        "\nTSV 格式：词<TAB>拼音（空格分隔音节，ü 写作 v）<TAB>权重\n");
}

}  // namespace

int main(int argc, char ** argv) {
    if (argc < 2) { usage(); return 1; }
    const std::string cmd = argv[1];
    if (cmd == "build" && argc >= 4) return cmd_build(argv[2], argv[3]);
    if (cmd == "dump" && argc >= 3) return cmd_dump(argv[2]);
    if (cmd == "stat" && argc >= 3) return cmd_stat(argv[2]);
    if (cmd == "merge" && argc >= 5) return cmd_merge(argv[2], argv[3], argv[4]);
    usage();
    return 1;
}
