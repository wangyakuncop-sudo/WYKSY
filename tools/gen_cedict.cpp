// 从 CC-CEDICT 生成 Mo 词库源（TSV）。
//
// 输入格式（CC-CEDICT）：
//   繁体  简体  [pin1 yin1]  /释义/
//
// 输出格式（Mo TSV）：
//   词<TAB>拼音（空格分隔，无调，ü 写 v）<TAB>权重
//
// 许可：CC-CEDICT 是 CC BY-SA 4.0。派生词库必须同样以 CC BY-SA 4.0 发布，
// 并注明来源。见 data/CC-CEDICT-LICENSE.txt。
//
// 用法：mo_cedict <cedict.txt> <out.tsv> [最少字数] [最多字数]
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

// 去声调：把带调元音换成基本字母
char strip_tone(const char * p, int * consumed) {
    // UTF-8 声调字母表
    struct M {
        const char * u;
        char base;
    };
    static const M kMap[] = {
        // a
        {"\xc4\x81", 'a'}, {"\xc3\xa1", 'a'}, {"\xc7\x8e", 'a'}, {"\xc3\xa0", 'a'},
        // e
        {"\xc4\x93", 'e'}, {"\xc3\xa9", 'e'}, {"\xc7\x9b", 'e'}, {"\xc3\xa8", 'e'},
        // i
        {"\xc4\xab", 'i'}, {"\xc3\xad", 'i'}, {"\xc7\x90", 'i'}, {"\xc3\xac", 'i'},
        // o
        {"\xc5\x8d", 'o'}, {"\xc3\xb3", 'o'}, {"\xc7\x92", 'o'}, {"\xc3\xb2", 'o'},
        // u
        {"\xc5\xab", 'u'}, {"\xc3\xba", 'u'}, {"\xc7\x94", 'u'}, {"\xc3\xb9", 'u'},
        // ü
        {"\xc7\x96", 'v'}, {"\xc7\x98", 'v'}, {"\xc7\x9a", 'v'}, {"\xc7\x9c", 'v'},
    };
    for (const auto & m : kMap) {
        const size_t n = std::strlen(m.u);
        if (std::strncmp(p, m.u, n) == 0) {
            *consumed = static_cast<int>(n);
            return m.base;
        }
    }
    *consumed = 1;
    return *p;
}

// "hao3" -> "hao"，"nv3" -> "nv"
std::string clean_syllable(const std::string & s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 0x80) {
            int used = 0;
            out.push_back(strip_tone(s.c_str() + i, &used));
            i += used;
        } else if (c >= '0' && c <= '9') {
            i++;   // 丢声调数字
        } else if (c == 'u' && i + 1 < s.size() && s[i + 1] == ':') {
            out.push_back('v');   // u: -> v
            i += 2;
        } else {
            out.push_back(static_cast<char>(c));
            i++;
        }
    }
    // CC-CEDICT 把专名音节首字母大写（Zhong guo），引擎只认小写
    for (auto & c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// 一行 CEDICT -> (词, 拼音音节表)
bool parse_line(const std::string & line, std::string & word, std::vector<std::string> & py) {
    const size_t lb = line.find('[');
    const size_t rb = line.find(']');
    if (lb == std::string::npos || rb == std::string::npos || rb < lb) return false;

    // 词：取「简体」那一列（空格分隔的第一段是繁体，第二段是简体）
    std::string head = line.substr(0, lb);
    while (!head.empty() && (head.back() == ' ' || head.back() == '\t')) head.pop_back();
    const size_t sp = head.find(' ');
    word = (sp == std::string::npos) ? head : head.substr(sp + 1);
    while (!word.empty() && word.front() == ' ') word.erase(word.begin());
    if (word.empty()) return false;

    // 拼音
    const std::string pinyin = line.substr(lb + 1, rb - lb - 1);
    std::istringstream is(pinyin);
    std::string syl;
    py.clear();
    while (is >> syl) {
        const std::string c = clean_syllable(syl);
        if (!c.empty()) py.push_back(c);
    }
    return !py.empty();
}

// 只接受「基本区 + 扩展 A 区」的汉字（U+4E00..U+9FFF 与 U+3400..U+4DBF）。
// CC-CEDICT 里混了大量扩展 B/C/D 区生僻字（如 㐖、𪢌），那些字打不出来也用不上，
// 留着只会污染候选列表、拖慢索引。
bool decode_utf8(const std::string & w, size_t i, uint32_t & cp, size_t & len) {
    const unsigned char c = static_cast<unsigned char>(w[i]);
    if (c < 0x80) { cp = c; len = 1; return true; }
    if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
    else return false;
    if (i + len > w.size()) return false;
    for (size_t k = 1; k < len; k++) {
        const unsigned char cc = static_cast<unsigned char>(w[i + k]);
        if ((cc & 0xC0) != 0x80) return false;
        cp = (cp << 6) | (cc & 0x3F);
    }
    return true;
}

bool is_basic_han(uint32_t cp) {
    return (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF);
}

bool is_han_only(const std::string & w) {
    for (size_t i = 0; i < w.size();) {
        uint32_t cp = 0;
        size_t len = 0;
        if (!decode_utf8(w, i, cp, len)) return false;
        if (!is_basic_han(cp)) return false;
        i += len;
    }
    return true;
}

size_t han_count(const std::string & w) {
    size_t n = 0;
    for (size_t i = 0; i < w.size();) {
        uint32_t cp = 0;
        size_t len = 0;
        if (!decode_utf8(w, i, cp, len)) { i++; continue; }
        if (is_basic_han(cp)) n++;
        i += len;
    }
    return n;
}

}  // namespace

int main(int argc, char ** argv) {
    SetConsoleOutputCP(CP_UTF8);

    if (argc < 3) {
        std::printf("用法：mo_cedict <cedict.txt> <out.tsv> [最少字数] [最多字数]\n");
        std::printf("  默认 2..4 字\n");
        return 1;
    }
    const std::string in_path = argv[1];
    const std::string out_path = argv[2];
    const int min_len = argc >= 4 ? std::atoi(argv[3]) : 2;
    const int max_len = argc >= 5 ? std::atoi(argv[4]) : 4;

    // 可选第 6 个参数：单字字频表（data/char.tsv）。
    // 词频靠它推算，没有它就只能退回按字数硬编码（质量差很多）。
    std::unordered_map<std::string, double> char_freq;
    if (argc >= 6) {
        std::ifstream cf(argv[5], std::ios::binary);
        if (cf) {
            std::string line;
            while (std::getline(cf, line)) {
                // char.tsv 格式：字<TAB>拼音<TAB>权重
                const size_t t1 = line.find('\t');
                if (t1 == std::string::npos) continue;
                const size_t t2 = line.find('\t', t1 + 1);
                if (t2 == std::string::npos) continue;
                const std::string ch = line.substr(0, t1);
                // 只保留单字符（UTF-8 多字节一个字）
                if (ch.size() < 1 || ch.size() > 4) continue;
                // 多音字在 char.tsv 里有多行（助:zhu=547, chu=1）。
                // 必须取最大值，否则会被低频读音覆盖 —— 这正是
                // 「帮助」权重算成 23 的原因（助按 1 算，几何平均只剩 23）。
                const double w = std::atof(line.c_str() + t2 + 1);
                auto it = char_freq.find(ch);
                if (it == char_freq.end() || w > it->second) char_freq[ch] = w;
            }
            std::printf("字频表 %s: %zu 个字\n", argv[5], char_freq.size());
        } else {
            std::printf("字频表 %s 打不开，词频将退回按字数硬编码\n", argv[5]);
        }
    }

    std::ifstream in(in_path, std::ios::binary);
    if (!in) {
        std::printf("打不开 %s\n", in_path.c_str());
        return 1;
    }
    std::ofstream out(out_path, std::ios::binary);
    if (!out) {
        std::printf("写不了 %s\n", out_path.c_str());
        return 1;
    }

    out << "# 由 tools/gen_cedict.cpp 从 CC-CEDICT 生成\n";
    out << "# 数据源: CC-CEDICT (MDBG), CC BY-SA 4.0\n";
    out << "# 词\t拼音\t权重\n";

    // 去重：同词同拼音只留一条。CC-CEDICT 里同一词常有繁简两条。
    std::map<std::string, bool> seen;
    size_t total = 0, wrote = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        total++;

        std::string word;
        std::vector<std::string> py;
        if (!parse_line(line, word, py)) continue;
        if (!is_han_only(word)) continue;
        const size_t n = han_count(word);
        if (static_cast<int>(n) < min_len || static_cast<int>(n) > max_len) continue;
        if (py.size() != n) continue;   // 音节数必须与字数一致

        std::string py_str;
        for (size_t i = 0; i < py.size(); i++) {
            if (i) py_str += ' ';
            py_str += py[i];
        }
        const std::string key = word + "\t" + py_str;
        if (seen.count(key)) continue;
        seen[key] = true;

        // 权重：CC-CEDICT 本身不带词频，原来按字数硬编码（双字 100 / 三字 120 /
// 四字 130），结果同长度的词权重几乎相同 —— 「帮助」112 和「绑住」113
// 只差 1 分，排序全靠字节序，整句候选必然错。
//
// 改用「构成字的字频」估算：取各字字频的几何平均，再乘长度系数。
// 依据是中文里词的常用度与构成字的常用度强相关（「帮助」的帮/助都是高频字，
// 「绑住」的绑/住Frequency低得多）。字频来自 mo.mo 的单字条目，是
// kHanyuPinlu 的真实频次，比 CC-CEDICT 的条目顺序可靠。
        double geo = 1.0;
        if (char_freq.empty()) {
            geo = 100.0;   // 没有字频表时退回原来的量级
        } else {
            size_t counted = 0;
            for (auto it = word.begin(); it != word.end();) {
                const unsigned char c = static_cast<unsigned char>(*it);
                const size_t len = (c < 0x80) ? 1 : (c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : 2));
                const std::string ch = word.substr(static_cast<size_t>(it - word.begin()), len);
                auto f = char_freq.find(ch);
                // 词里出现了字频表没有的字（生僻字），按最低档算
                geo *= (f == char_freq.end() ? 1.0 : f->second);
                counted++;
                it += len;
            }
            if (counted) geo = std::pow(geo, 1.0 / static_cast<double>(counted));
        }
        // 长度系数：长词整词命中的价值更高，但不能盖过字频差异
        const double len_boost = (n == 2) ? 1.0 : (n == 3 ? 1.15 : 1.25);

        // 行政地名降权（2026-12-11）。
        //
        // 字频几何平均对地名系统性偏袒：地名用字几乎全是常用字
        //（西、安、市、家、庄、太、原），一乘开方就高。实测：
        //   西安市 692 / 石家庄 717 / 太原市 729 —— 和常用词同量级。
        // 后果：打 xianshi 第一候选是「西安市」而不是「显示」（950）。
        // 地名在输入法里的优先级远低于普通词，这里统一打 0.55 折。
        //
        // 判据是词尾的行政后缀字。会误伤「都市」「超市」这类非地名，
        // 但它们本来就是常用词，0.55 折也压不到哪去，可接受。
        //
        // 例外：省 / 自治区 / 直辖市名不降权。
        //
        // 第一版一刀切，结果「贵州」376 被「贵胄」433 压死、
        // 「江西」578 输给「讲习」605、「陕西」517 输给「沙安息」。
        // 省名是日常高频词，不该跟县级以下地名一个待遇。
        struct Prov { const char * name; };
        static const Prov provs[] = {
            {"北京"}, {"天津"}, {"上海"}, {"重庆"},
            {"河北"}, {"山西"}, {"辽宁"}, {"吉林"}, {"黑龙江"},
            {"江苏"}, {"浙江"}, {"安徽"}, {"福建"}, {"江西"}, {"山东"},
            {"河南"}, {"湖北"}, {"湖南"}, {"广东"}, {"海南"},
            {"四川"}, {"贵州"}, {"云南"}, {"陕西"}, {"甘肃"}, {"青海"},
            {"台湾"}, {"内蒙古"}, {"广西"}, {"西藏"}, {"宁夏"}, {"新疆"},
            {"香港"}, {"澳门"},
        };
        bool is_prov = false;
        for (const auto & p : provs) {
            if (word == p.name) { is_prov = true; break; }
        }

        const std::string & tail = word.substr(word.size() >= 3 ? word.size() - 3 : 0);
        bool is_place = false;
        for (const char * suf : {"市", "县", "省", "区", "镇", "村", "街", "路"}) {
            const size_t sl = std::strlen(suf);
            if (word.size() >= sl && word.compare(word.size() - sl, sl, suf) == 0) {
                is_place = true;
                break;
            }
        }
        (void)tail;

        const double place_penalty = (is_place && !is_prov) ? 0.55 : 1.0;
        const int weight = static_cast<int>((std::max)(1.0, geo * len_boost * place_penalty));
        out << word << '\t' << py_str << '\t' << weight << '\n';
        wrote++;
    }

    std::printf("读入 %zu 行，写出 %zu 条（%d..%d 字）\n", total, wrote, min_len, max_len);
    std::printf("输出：%s\n", out_path.c_str());
    return 0;
}