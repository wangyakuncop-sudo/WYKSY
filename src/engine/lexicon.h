// 词库：词条、拼音序列、权重。
//
// 内存结构按「拼音前缀树」组织：把每个词的拼音音节串成一个 key，
// 同一 key 下挂多个候选词（多音字、同音词）。查询时按音节序列逐段下探，
// 天然支持前缀匹配（打一半就能出候选）。
//
// 存储格式（M2 做正式版）：
//   magic "MOLX" | version | entry_count | entries[] | index[]
// 现在先用内存 vector，等 M2 换 mmap 格式。
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <deque>
#include <vector>

#include "engine/syllable.h"

namespace mo::engine {

// 一个词条
struct Entry {
    std::string word;            // 词
    std::vector<std::string> py; // 拼音音节序列（不带声调，ü 写作 v）
    double weight = 1.0;         // 基础权重（词频）
    bool user = false;           // 用户自造
    // 被学习改动过（bump 过）。
    //
    // 为什么要单独一个标志：save_user 原来只写 user=true 的条目，于是
    // **对词库里已有词的加权，重启就丢**。用户打三次「再见」，「再见」
    // 确实排到第一 —— 但重启输入法后又回去了。
    //
    // 有 touched 之后，这些被加权过的词也写进 user.mo；加载时按
    // 「词+拼音」覆盖原条目，权重得以保留。
    bool touched = false;
};

// 一次查询命中
struct Hit {
    const Entry * entry = nullptr;
    size_t consume = 0;          // 消耗的音节数
    double score = 0;            // 排序分（越高越靠前）
    // 简拼专用：实际吃掉了输入串的多少个字符。
    // 输入没吃完时（matched < 输入长度）属于「前缀命中」，
    // 排序要扣分，否则 "zguo" 里只吃掉 "zg" 的「子规」会挤掉完全匹配的「中国」。
    size_t matched = 0;
};

class Lexicon {
public:
    Lexicon();
    ~Lexicon();
    Lexicon(const Lexicon &) = delete;
    Lexicon & operator=(const Lexicon &) = delete;

    // 加载内存里的词条（测试与小词库用）
    void load(std::vector<Entry> entries);
    // 从自有二进制格式加载（M2 实现）
    bool load_file(const std::string & path);
    bool save_file(const std::string & path) const;

    size_t size() const { return entries_.size(); }
    // 上一次 lookup_abbrev 的 DFS 访问次数。诊断用：
    // 简拼慢不慢全看这个数，和 80000 的收敛上限对比就知道余量够不够。
    size_t last_abbrev_visits() const { return last_abbrev_visits_; }
    const std::deque<Entry> & entries() const { return entries_; }

    // 按音节序列精确查（整词）
    // 精确查整串，结果按权重降序（调用方直接当候选顺序用）。
    //
    // 内部会去重 + 排序。批量查询（如展开 75 个音节各查一次）时不要用这个 ——
    // 每个都排一次序，然后结果又被外面统一排序覆盖。那种场景用
    // lookup_exact_raw。
    std::vector<const Entry *> lookup(const std::vector<std::string> & py) const;
    // 精确查整串，但不去重、不排序 —— 给「批量查完再统一排序」的路径用。
    std::vector<const Entry *> lookup_exact_raw(const std::vector<std::string> & py) const;
    // 按音节序列查前缀（打一半），返回消耗 1..py.size() 个音节的全部命中
    std::vector<Hit> lookup_prefix(const std::vector<std::string> & py) const;
    // 简拼／混合简拼查询：输入串里每个位置可以是「一个完整音节」，也可以是
    // 「单个字母当声母首字母」。在前缀树上回溯搜索，走不通立刻剪枝，
    // 所以不存在笛卡尔组合爆炸，四字五字词一样能出。
    std::vector<Hit> lookup_abbrev(const std::string & input) const;
    // 单个音节的全部单字
    std::vector<const Entry *> lookup_syllable(const std::string & py) const;
    // 按词查：返回所有该词（含多音）的条目
    std::vector<const Entry *> lookup_word(const std::string & word) const;

    // 用户词：追加并立即可查
    void add_user(const Entry & e);

    // 只存用户词（不含基础词库）。用户词库很小，每次学习后整体重写即可。
    // 与 save_file 的区别：save_file 存全部词条（含 27044 条基础字），
    // 那不适合当「用户学习记录」——文件大、每次写全量、也污染基础数据。
    bool save_user(const std::string & path) const;
    // 载入用户词库，追加进现有词表（不动基础层）
    bool load_user(const std::string & path);
    // 记一次上屏（提高权重）
    // 给词加权。返回命中的词条条数（0 = 词库里没这个词）。
    //
    // 返回值是给个人词库学习用的：0 表示用户打了一个词库里没有的词，
    // 调用方应该 add_user 建条，而不是以为加权成功了。
    size_t bump(const std::string & word, double delta);

    // 词库里有没有这个词（任意读音）。O(1)，走 word_index_。
    // 给外部工具用：批量判断候选词是否需要加权。
    // 注意和 bump 的区别：bump 会顺手改权重，contains 只读。
    bool contains(const std::string & word) const;

    // 取一个词的全部读音（多音字会有多条）。
    // 给外部工具建个人词条用：语音只给汉字，需要反查正确拼音才能建条。
    std::vector<std::vector<std::string>> readings(const std::string & word) const;

    // 模糊音开关
    void set_fuzzy(const FuzzyConfig & c) { fuzzy_ = c; fuzzy_cache_.clear(); }
    const FuzzyConfig & fuzzy() const { return fuzzy_; }
    // 给定音节，返回它自身与全部模糊等价的音节（词库查询用）
    std::vector<std::string> fuzzy_syllables(const std::string & s) const;

private:
    struct Node;
    // 用 deque 而不是 vector：树里存的是 const Entry*（Node::ids 存下标，
    // lookup 时再 &entries_[id]），vector 一旦扩容，所有已有指针全部失效。
    // 词库加载时是批量 push_back，运行时 add_user 才真的会踩到这一点 ——
    // 学一个新词就把整棵前缀树的指针变成野指针。
    // deque 的 push_back 不搬动已有元素，指针稳定。
    std::deque<Entry> entries_;
    // word → 该词所有条目的下标。
    //
    // bump 原来是线性扫 13 万条找词，而 commit 每次上屏都要学一次词 ——
    // 打字快的时候每键扫一遍词库，白扔一毫秒。
    //
    // 用下标而不是指针：deque 扩容不会搬动已有元素，但下标比指针更稳
    //（将来换成别的容器也不用改）。
    // 一个词可能有多个读音（单字多音，「行」xing/hang），所以是 vector。
    std::unordered_map<std::string, std::vector<uint32_t>> word_index_;
    std::unique_ptr<Node> root_;
    FuzzyConfig fuzzy_;
    mutable std::unordered_map<std::string, std::vector<std::string>> fuzzy_cache_;
    mutable size_t last_abbrev_visits_ = 0;
    std::unordered_set<std::string> syllable_set_;   // 词库里实际出现的音节
    void rebuild();
    // 传下标而不是指针：deque 的迭代器/指针不能跨容器相减，
    // id 只能由调用方给出。
    void insert(size_t idx);
    // 简拼回溯：从节点 n 出发，已消耗 input 的 pos 个字符、depth 个音节。
    // seen 记「词条下标 → out 里的位置」，同一个词可能经多条路径走到
    // （"zguo" 里「中国」既走 z+guo 完整、也走 z+g 简拼），必须保留吃得最完整的那条。
    void abbrev_walk(const Node * n, const std::string & input, size_t pos, size_t depth,
                     std::vector<Hit> & out, std::unordered_map<uint32_t, size_t> & seen,
                     size_t & visits) const;
};

}  // namespace mo::engine
