#include "engine/lexicon.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <unordered_map>
#include <unordered_set>

namespace mo::engine {

// 把一个音节展开成所有「模糊等价」的音节。
//
// 模糊音的原理：用户打 nen 但词库里存的是 neng（n/ng 不分），
// 或者打 zhi 但想找 zi（平翘不分）。不走模糊展开的话，这些词永远出不来。
//
// 做法：拿每个音节与全部合法音节比较，收集 fuzzy_equal 认为相等的那些。
// 音节表只有 400 来个，词库里实际用到的更少，所以开销可控。
// 为了不每次查询都扫全表，结果按「音节 + 模糊配置」缓存。
namespace {

std::string fuzzy_cache_key(const std::string & s, const FuzzyConfig & c) {
    std::string k = s;
    k += static_cast<char>('0' + (c.z_zh ? 1 : 0));
    k += static_cast<char>('0' + (c.c_ch ? 1 : 0));
    k += static_cast<char>('0' + (c.s_sh ? 1 : 0));
    k += static_cast<char>('0' + (c.n_l ? 1 : 0));
    k += static_cast<char>('0' + (c.an_ang ? 1 : 0));
    k += static_cast<char>('0' + (c.en_eng ? 1 : 0));
    k += static_cast<char>('0' + (c.in_ing ? 1 : 0));
    k += static_cast<char>('0' + (c.f_h ? 1 : 0));
    k += static_cast<char>('0' + (c.r_l ? 1 : 0));
    k += static_cast<char>('0' + (c.iu_ui ? 1 : 0));
    k += static_cast<char>('0' + (c.ie_ei ? 1 : 0));
    k += static_cast<char>('0' + (c.uo_o ? 1 : 0));
    k += static_cast<char>('0' + (c.v_u ? 1 : 0));
    k += static_cast<char>('0' + (c.ian_iang ? 1 : 0));
    k += static_cast<char>('0' + (c.uan_uang ? 1 : 0));
    return k;
}

}  // namespace

// 给定音节，返回它与自身（永远包含）以及全部模糊等价的音节。
std::vector<std::string> Lexicon::fuzzy_syllables(const std::string & s) const {
    std::vector<std::string> out{s};
    const FuzzyConfig & c = fuzzy_;
    const bool any = c.z_zh || c.c_ch || c.s_sh || c.n_l || c.an_ang || c.en_eng || c.in_ing ||
                     c.f_h || c.r_l || c.iu_ui || c.ie_ei || c.uo_o || c.v_u || c.ian_iang ||
                     c.uan_uang;
    if (!any) return out;

    const std::string key = fuzzy_cache_key(s, c);
    auto cached = fuzzy_cache_.find(key);
    if (cached != fuzzy_cache_.end()) return cached->second;

    // 拿本词库实际出现过的音节当候选集（比扫全部合法音节更省）
    for (const auto & kv : syllable_set_) {
        if (kv == s) continue;
        // 用 match_syllable 把音节串解析成 Syllable（它会匹配一个合法音节的长度）
        Syllable a{}, b{};
        if (match_syllable(s, 0, &a) != s.size()) continue;
        if (match_syllable(kv, 0, &b) != kv.size()) continue;
        if (fuzzy_equal(a, b, c)) out.push_back(kv);
    }
    fuzzy_cache_[key] = out;
    return out;
}

// 前缀树节点：key 是音节，value 是子节点 + 挂在该处的词条下标
struct Lexicon::Node {
    // 用「按音节排序的 vector」代替 unordered_map。
    //
    // 原实现每个有子节点的节点都揣一份 unordered_map（桶数组 + 节点分配），
    // 27 万节点建树时要在哈希表里反复查找/插入，是首次激活 0.4s 的大头。
    // 绝大多数节点的子节点只有 1~3 个，排序 vector 二分查找更省内存也更快；
    // 根节点虽然有约 400 个音节，二分也只需要 9 次比较。
    struct Child {
        std::string key;
        std::unique_ptr<Node> node;
    };
    std::vector<Child> next;
    std::vector<uint32_t> ids;   // 完整走到这里时的词条下标

    Node * child(const std::string & s) {
        auto it = std::lower_bound(next.begin(), next.end(), s,
                                   [](const Child & c, const std::string & k) { return c.key < k; });
        if (it != next.end() && it->key == s) return it->node.get();
        return nullptr;
    }
    const Node * child(const std::string & s) const {
        auto it = std::lower_bound(next.begin(), next.end(), s,
                                   [](const Child & c, const std::string & k) { return c.key < k; });
        if (it != next.end() && it->key == s) return it->node.get();
        return nullptr;
    }
    Node * get_or_create_child(const std::string & s) {
        auto it = std::lower_bound(next.begin(), next.end(), s,
                                   [](const Child & c, const std::string & k) { return c.key < k; });
        if (it != next.end() && it->key == s) return it->node.get();
        Child c{s, std::make_unique<Node>()};
        Node * out = c.node.get();
        next.insert(it, std::move(c));
        return out;
    }

    // 简拼位（单个字母）用：慢路径，按需扫一遍子节点。
    void children_by_initial(char ch, std::vector<Node *> * out) const {
        for (const auto & c : next) {
            if (!c.key.empty() && c.key[0] == ch) out->push_back(c.node.get());
        }
    }
};


Lexicon::Lexicon() : root_(std::make_unique<Node>()) {}
Lexicon::~Lexicon() = default;

void Lexicon::load(std::vector<Entry> entries) {
    // 对外仍收 vector（调用方都是从文件读进 vector 的），
    // 内部换成 deque 存：add_user 在运行时 push_back 时不能搬动已有元素，
    // 否则前缀树里的下标虽然稳，但 &entries_[id] 算出来的地址会变。
    entries_.assign(std::make_move_iterator(entries.begin()),
                    std::make_move_iterator(entries.end()));
    rebuild();
}

void Lexicon::rebuild() {
    root_ = std::make_unique<Node>();
    syllable_set_.clear();
    fuzzy_cache_.clear();
    word_index_.clear();
    word_index_.reserve(entries_.size() * 2);   // 减少 rehash
    for (size_t i = 0; i < entries_.size(); i++) {
        insert(i);
        word_index_[entries_[i].word].push_back(static_cast<uint32_t>(i));
        // 记下词库实际用到的音节：模糊展开时只跟这些比，
        // 比扫全部 400 个合法音节省一个量级
        for (const auto & py : entries_[i].py) syllable_set_.insert(py);
    }
}

void Lexicon::insert(size_t idx) {
    if (idx >= entries_.size()) return;
    const Entry & e = entries_[idx];
    if (e.py.empty()) return;
    Node * n = root_.get();
    for (const auto & s : e.py) {
        if (s.empty()) return;
        n = n->get_or_create_child(s);
    }
    n->ids.push_back(static_cast<uint32_t>(idx));
}

std::vector<const Entry *> Lexicon::lookup(const std::vector<std::string> & py) const {
    std::vector<const Entry *> out;
    if (py.empty()) return out;

    // 逐音节走前缀树。每个音节可能有多个模糊等价写法，所以要维护一组「当前节点」。
    std::vector<const Node *> level{root_.get()};
    for (const auto & s : py) {
        std::vector<const Node *> next;
        for (const auto & alt : fuzzy_syllables(s)) {
            for (const Node * n : level) {
                if (const Node * c = n->child(alt)) next.push_back(c);
            }
        }
        if (next.empty()) return out;
        level = std::move(next);
    }
    // 去重（不同模糊路径可能走到同一个节点）
    std::unordered_set<uint32_t> ids;
    for (const Node * n : level)
        for (uint32_t id : n->ids) ids.insert(id);
    out.reserve(ids.size());
    for (uint32_t id : ids) out.push_back(&entries_[id]);

    std::sort(out.begin(), out.end(), [](const Entry * a, const Entry * b) {
        if (a->weight != b->weight) return a->weight > b->weight;
        return a->word < b->word;
    });
    return out;
}

std::vector<const Entry *> Lexicon::lookup_exact_raw(const std::vector<std::string> & py) const {
    std::vector<const Entry *> out;
    if (py.empty()) return out;

    // 无模糊配置时走直路：省掉 fuzzy_syllables 每层一次 vector 构造 +
    // 字符串拷贝 + unordered_map 查缓存。这是默认配置下的常态路径，
    // 而它被「展开几十个音节各查一次」的批量场景调用，放大得厉害。
    const FuzzyConfig & fc = fuzzy_;
    const bool any_fuzzy = fc.z_zh || fc.c_ch || fc.s_sh || fc.n_l || fc.an_ang || fc.en_eng ||
                           fc.in_ing || fc.f_h || fc.r_l || fc.iu_ui || fc.ie_ei || fc.uo_o ||
                           fc.v_u || fc.ian_iang || fc.uan_uang;

    std::vector<const Node *> level{root_.get()};
    for (const auto & s : py) {
        std::vector<const Node *> next;
        if (!any_fuzzy) {
            // 直接按音节串查，一次哈希，无中间容器
            for (const Node * n : level) {
                if (const Node * c = n->child(s)) next.push_back(c);
            }
        } else {
            for (const auto & alt : fuzzy_syllables(s)) {
                for (const Node * n : level) {
                    if (const Node * c = n->child(alt)) next.push_back(c);
                }
            }
        }
        if (next.empty()) return out;
        level = std::move(next);
    }
    // 直接收集，不去重、不排序。
    //
    // 调用方是「展开几十个音节批量查」的场景：候选最后会统一 sort + dedup，
    // 这里再排一次是纯浪费。实测单字母 z（75 个音节）的耗时主要就花在
    // 75 次 unordered_set 构造 + 75 次 sort 上。
    for (const Node * n : level) {
        for (uint32_t id : n->ids) out.push_back(&entries_[id]);
    }
    return out;
}

std::vector<const Entry *> Lexicon::lookup_syllable(const std::string & py) const {
    return lookup({py});
}

// 按词反查：走早已为 bump 建好的 word_index_（O(1) 定位，不再线性扫 40 万条）。
// 多音字词会返回同名的多个不同读音条目。
std::vector<const Entry *> Lexicon::lookup_word(const std::string & word) const {
    std::vector<const Entry *> out;
    const auto it = word_index_.find(word);
    if (it == word_index_.end()) return out;
    out.reserve(it->second.size());
    for (uint32_t idx : it->second) {
        if (idx < entries_.size()) out.push_back(&entries_[idx]);
    }
    std::sort(out.begin(), out.end(), [](const Entry * a, const Entry * b) {
        if (a->weight != b->weight) return a->weight > b->weight;
        return a->py < b->py;
    });
    return out;
}

std::vector<Hit> Lexicon::lookup_prefix(const std::vector<std::string> & py) const {
    std::vector<Hit> out;
    if (py.empty()) return out;

    std::vector<const Node *> level{root_.get()};
    std::unordered_set<std::string> seen_hit;   // 去重：同一个词可能经多条模糊路径命中
    for (size_t i = 0; i < py.size(); i++) {
        std::vector<const Node *> next;
        for (const auto & alt : fuzzy_syllables(py[i])) {
            for (const Node * n : level) {
                if (const Node * c = n->child(alt)) next.push_back(c);
            }
        }
        if (next.empty()) break;
        level = std::move(next);
        // 走到的每一层都可能有完整词
        for (const Node * n : level) {
            for (uint32_t id : n->ids) {
                const std::string key = entries_[id].word;
                if (!seen_hit.insert(key).second) continue;
                Hit h;
                h.entry = &entries_[id];
                h.consume = i + 1;
                h.score = h.entry->weight;
                out.push_back(h);
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const Hit & a, const Hit & b) {
        // 消耗音节多的优先（更长的词），其次权重
        if (a.consume != b.consume) return a.consume > b.consume;
        if (a.score != b.score) return a.score > b.score;
        return a.entry->word < b.entry->word;
    });
    return out;
}

// 简拼回溯搜索。
//
// 输入串的每个位置有两条路可走：
//   A. 一个字母当声母首字母 —— 走 by_initial 索引，匹配所有该字母开头的音节
//   B. 一个完整音节（zhi / guo / zhuang…）—— 走 next 索引，含模糊等价
// 两条路都走一遍，走不通的边立刻剪掉，所以搜索量由「树里真实存在的路径数」
// 决定，跟「音节组合数」无关。这是跟旧版笛卡尔展开的本质区别。
void Lexicon::abbrev_walk(const Node * n, const std::string & input, size_t pos, size_t depth,
                          std::vector<Hit> & out, std::unordered_map<uint32_t, size_t> & seen,
                          size_t & visits) const {
    // 实测各简拼的 DFS 访问次数（--abbrev 输出）：
    //   nh 102 / wmzj 68 / bjdx 154 / zgrm 220
    // 都在几百的量级 —— 剪枝很有效，因为只沿树上真实存在的路径走。
    //
    // 上限设 3000：留 10 倍余量接住更长的简拼串，同时拦住病态输入
    //（30 字符乱码）把搜索打死。原来写 50 万等于没有闸门。
    //
    // 🔴 不要在这里按 out.size() 截断！
    //
    // 曾经写成 `if (pos >= input.size() && out.size() >= 400) return;`，
    // 结果四字简拼全废：DFS 先跑浅层路径，三字词很快凑满 400 条，
    // 等搜到「北京大学」（bei/jing/da/xue，第 4 层）时 out 早满了，
    // 直接 return —— 连当前节点的 ids 都不记。现象就是 bjdx 的首选
    // 变成了「不见得」，而 matched 最大只有 3。
    //
    // 排序本来就按 matched 降序（吃掉输入越多的越优先），收全再排再截断
    // 才是对的。防爆另设一个远高于正常命中的 20000。
    if (++visits > 3000) return;
    if (out.size() >= 20000) return;

    // 到了这里说明已消耗 depth 个音节。若该节点挂着词条，就是一个完整命中。
    // （输入可能还没吃完 —— 那是前缀命中，同样收下，对应「打一半也出候选」）
    if (!n->ids.empty()) {
        for (uint32_t id : n->ids) {
            auto it = seen.find(id);
            if (it != seen.end()) {
                // 同一个词的多条路径：只保留吃掉输入更多的（完全匹配 > 简拼前缀）
                Hit & prev = out[it->second];
                if (pos > prev.matched) {
                    prev.matched = pos;
                    prev.consume = depth;
                }
                continue;
            }
            seen[id] = out.size();
            Hit h;
            h.entry = &entries_[id];
            h.consume = depth;
            h.score = entries_[id].weight;
            h.matched = pos;   // 已吃掉的输入字符数
            out.push_back(h);
        }
    }

    if (pos >= input.size()) return;

    // 路 A：单字母简拼位
    //
    // 用 children_by_initial 按需筛，不再吃每个节点一份的 by_initial 索引。
    // 见 Node 的注释：那份索引让每个节点固定多揣 100 字节左右，
    // 27 万节点就是二三十 MB，而简拼本来就是低频慢路径。
    {
        std::vector<Node *> kids;
        n->children_by_initial(input[pos], &kids);
        for (const Node * child : kids) {
            abbrev_walk(child, input, pos + 1, depth + 1, out, seen, visits);
        }
    }

    // 路 B：完整音节。单字母音节（a/e/o）已由路 A 覆盖，这里从 2 起。
    // 最长音节 6 个字母（zhuang），不必试更长。
    const size_t maxlen = std::min<size_t>(6, input.size() - pos);
    for (size_t len = 2; len <= maxlen; len++) {
        const std::string seg = input.substr(pos, len);
        Syllable sy{};
        if (match_syllable(seg, 0, &sy) != len) continue;   // 必须恰好是完整合法音节
        for (const auto & alt : fuzzy_syllables(seg)) {
            if (const Node * c = n->child(alt)) {
                abbrev_walk(c, input, pos + len, depth + 1, out, seen, visits);
            }
        }
    }
}

std::vector<Hit> Lexicon::lookup_abbrev(const std::string & input) const {
    std::vector<Hit> out;
    if (input.empty() || input.size() > 32) return out;
    // 只接受纯小写字母：这里有别的字符就说明不是拼音输入
    for (char ch : input) {
        if (ch < 'a' || ch > 'z') return out;
    }

    std::unordered_map<uint32_t, size_t> seen;
    size_t visits = 0;
    abbrev_walk(root_.get(), input, 0, 0, out, seen, visits);
    last_abbrev_visits_ = visits;

    // 先把输入吃完的排前面（完全匹配 > 前缀匹配），再按音节数与权重
    std::sort(out.begin(), out.end(), [](const Hit & a, const Hit & b) {
        if (a.matched != b.matched) return a.matched > b.matched;
        if (a.consume != b.consume) return a.consume > b.consume;
        if (a.score != b.score) return a.score > b.score;
        return a.entry->word < b.entry->word;
    });
    return out;
}

void Lexicon::add_user(const Entry & e) {
    entries_.push_back(e);
    entries_.back().user = true;
    const size_t idx = entries_.size() - 1;
    insert(idx);
    word_index_[entries_[idx].word].push_back(static_cast<uint32_t>(idx));
}

std::string Lexicon::user_entry_key(const Entry & e) {
    std::string k = e.word;
    for (const auto & p : e.py) {
        k += '\x01';
        k += p;
    }
    return k;
}

void Lexicon::set_user_baseline(std::vector<Entry> entries) {
    user_base_.clear();
    user_base_.reserve(entries.size() * 2);
    for (auto & e : entries) user_base_[user_entry_key(e)] = std::move(e);
}

void Lexicon::snapshot_user_baseline() {
    std::vector<Entry> es;
    for (const auto & e : entries_) {
        if (e.user || e.touched) es.push_back(e);
    }
    set_user_baseline(std::move(es));
}

void Lexicon::apply_user_entries(const std::vector<Entry> & entries) {
    for (const auto & e : entries) {
        bool merged = false;
        const auto it = word_index_.find(e.word);
        if (it != word_index_.end()) {
            for (uint32_t idx : it->second) {
                if (idx >= entries_.size()) continue;
                Entry & cur = entries_[idx];
                if (cur.py != e.py) continue;
                // 磁盘是权威：权重与标志都以磁盘版本为准。
                cur.weight = e.weight;
                cur.user = e.user;
                cur.touched = e.touched;
                merged = true;
                break;
            }
        }
        if (merged) continue;
        // 没有对应词条：原样追加，不经过 add_user —— add_user 会把 user
        // 强置为 true，而 touched-only（flags=2）的条目不能白拿用户词加分。
        entries_.push_back(e);
        const size_t idx = entries_.size() - 1;
        insert(idx);
        word_index_[entries_[idx].word].push_back(static_cast<uint32_t>(idx));
        // 热重载新增的词可能带来词库里还没出现过的音节；模糊音展开依赖
        // syllable_set_，漏掉它会让新词在其他音节下漏匹配。
        for (const auto & py : entries_[idx].py) syllable_set_.insert(py);
        fuzzy_cache_.clear();
    }
}

void Lexicon::add_delta_to_key(const std::string & key, double delta) {
    if (delta == 0.0) return;
    for (auto & e : entries_) {
        if (user_entry_key(e) == key) {
            e.weight += delta;
            return;
        }
    }
}

void Lexicon::forget_user_entry(const std::string & word, const std::vector<std::string> & py) {
    const auto it = word_index_.find(word);
    if (it == word_index_.end()) return;
    for (uint32_t idx : it->second) {
        if (idx >= entries_.size()) continue;
        Entry & cur = entries_[idx];
        if (cur.py != py) continue;
        cur.user = false;
        cur.touched = false;
        return;
    }
}

bool Lexicon::contains(const std::string & word) const {
    return word_index_.find(word) != word_index_.end();
}

std::vector<std::vector<std::string>> Lexicon::readings(const std::string & word) const {
    std::vector<std::vector<std::string>> out;
    const auto it = word_index_.find(word);
    if (it == word_index_.end()) return out;
    for (uint32_t idx : it->second) {
        if (idx < entries_.size()) out.push_back(entries_[idx].py);
    }
    return out;
}

size_t Lexicon::bump(const std::string & word, double delta) {
    // 查索引，O(1)。原来是线性扫 13 万条 —— 而 commit 每次上屏都调它，
    // 打字快的时候等于每键扫一遍整个词库。
    //
    // 同名的多条都加（单字多音，「行」有 xing / hang）。
    // bump 的调用方只有 learn_word，它拿不到用户实际选的是哪个读音，
    // 所以一并加权：用户反复打「行」，两个读音都该往前提，这是合理的。
    //
    // 返回条数：0 让调用方知道这是新词，该 add_user。
    const auto it = word_index_.find(word);
    if (it == word_index_.end()) return 0;
    size_t n = 0;
    for (uint32_t idx : it->second) {
        if (idx < entries_.size()) {
            entries_[idx].weight += delta;
            pending_delta_[user_entry_key(entries_[idx])] += delta;
            // 标记「被动过」，让 save_user 也把它写盘 —— 否则对词库词
            // 的加权重启就丢（见 Entry::touched 的注释）。
            entries_[idx].touched = true;
            n++;
        }
    }
    return n;
}

// ---- 二进制格式（MOLX v1）----
namespace {
constexpr char kMagic[4] = {'M', 'O', 'L', 'X'};
constexpr uint32_t kVersion = 1;
}

bool Lexicon::save_file(const std::string & path) const {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(kMagic, 4);
    const uint32_t ver = kVersion;
    const uint32_t n = static_cast<uint32_t>(entries_.size());
    out.write(reinterpret_cast<const char *>(&ver), 4);
    out.write(reinterpret_cast<const char *>(&n), 4);
    for (const auto & e : entries_) {
        const uint32_t wl = static_cast<uint32_t>(e.word.size());
        out.write(reinterpret_cast<const char *>(&wl), 4);
        out.write(e.word.data(), wl);
        const uint32_t pn = static_cast<uint32_t>(e.py.size());
        out.write(reinterpret_cast<const char *>(&pn), 4);
        for (const auto & s : e.py) {
            const uint32_t sl = static_cast<uint32_t>(s.size());
            out.write(reinterpret_cast<const char *>(&sl), 4);
            out.write(s.data(), sl);
        }
        out.write(reinterpret_cast<const char *>(&e.weight), sizeof(double));
        const uint8_t u = e.user ? 1 : 0;
        out.write(reinterpret_cast<const char *>(&u), 1);
    }
    return out.good();
}

// 只写用户词。格式与 save_file 相同（同一套读取逻辑），但只挑 user==true 的条目。
// 用户词库通常只有几十到几百条，每次学习后整体重写成本可忽略。
bool Lexicon::save_user(const std::string & path) const {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(kMagic, 4);
    const uint32_t ver = kVersion;
    uint32_t n = 0;
    for (const auto & e : entries_)
        if (e.user || e.touched) n++;
    out.write(reinterpret_cast<const char *>(&ver), 4);
    out.write(reinterpret_cast<const char *>(&n), 4);
    for (const auto & e : entries_) {
        if (!e.user && !e.touched) continue;
        const uint32_t wl = static_cast<uint32_t>(e.word.size());
        out.write(reinterpret_cast<const char *>(&wl), 4);
        out.write(e.word.data(), wl);
        const uint32_t pn = static_cast<uint32_t>(e.py.size());
        out.write(reinterpret_cast<const char *>(&pn), 4);
        for (const auto & py : e.py) {
            const uint32_t sl = static_cast<uint32_t>(py.size());
            out.write(reinterpret_cast<const char *>(&sl), 4);
            out.write(py.data(), sl);
        }
        out.write(reinterpret_cast<const char *>(&e.weight), sizeof(double));
        // 标志位：bit0 = user（用户自造），bit1 = touched（被学习加权过）。
        //
        // 原来这里硬编码 1 —— 加了 touched 之后如果还写 1，读回来会被当成
        // user=true，白拿 +9 的用户词加分，行为就变了。必须分开编码。
        const uint8_t flags = static_cast<uint8_t>((e.user ? 1 : 0) | (e.touched ? 2 : 0));
        out.write(reinterpret_cast<const char *>(&flags), 1);
    }
    return out.good();
}

// 载入用户词库，追加进现有词表。文件不存在视为成功（首次运行没有用户词）。
bool Lexicon::load_user(const std::string & path) {
    user_base_.clear();
    pending_delta_.clear();
    std::ifstream in(path, std::ios::binary);
    if (!in) return true;   // 没有用户词库不是错误

    char magic[4] = {0};
    in.read(magic, 4);
    if (std::memcmp(magic, kMagic, 4) != 0) return false;
    uint32_t ver = 0, n = 0;
    in.read(reinterpret_cast<char *>(&ver), 4);
    in.read(reinterpret_cast<char *>(&n), 4);
    if (!in) return false;

    std::vector<Entry> loaded;
    loaded.reserve(n);
    for (uint32_t k = 0; k < n; k++) {
        Entry e;
        uint32_t wl = 0;
        in.read(reinterpret_cast<char *>(&wl), 4);
        if (!in || wl > 256) return false;
        e.word.resize(wl);
        in.read(&e.word[0], wl);

        uint32_t pn = 0;
        in.read(reinterpret_cast<char *>(&pn), 4);
        if (!in || pn > 64) return false;
        for (uint32_t m = 0; m < pn; m++) {
            uint32_t sl = 0;
            in.read(reinterpret_cast<char *>(&sl), 4);
            if (!in || sl > 64) return false;
            std::string py(sl, '\0');
            in.read(&py[0], sl);
            e.py.push_back(std::move(py));
        }
        in.read(reinterpret_cast<char *>(&e.weight), sizeof(double));
        uint8_t flags = 0;
        in.read(reinterpret_cast<char *>(&flags), 1);
        e.user = (flags & 1) != 0;
        e.touched = (flags & 2) != 0;
        if (!in) return false;
        // 基线要的是**文件里的内容**，所以在合并前进 loaded。
        loaded.push_back(e);

        // 命中同词同拼音就覆盖权重，而不是追加一条。
        //
        // 为什么必须覆盖：save_user 现在会写 touched 的条目（被学习加权过
        // 的词库词）。如果这里再 add_user 追加一条，加载后就有两条「今天」——
        // 一条 900（词库）、一条 1400（加权）。查询时先命中的是 900，
        // **加权等于白做**。实测就是这个结果：加权跨进程保留失败。
        //
        // 只按「词 + 拼音完全相同」覆盖。同词不同音（行 xing / hang）
        // 是两个独立词条，不能互相覆盖。
        bool merged = false;
        const auto wu = word_index_.find(e.word);
        if (wu != word_index_.end()) {
            for (uint32_t idx : wu->second) {
                if (idx >= entries_.size()) continue;
                Entry & cur = entries_[idx];
                if (cur.py != e.py) continue;
                cur.weight = e.weight;
                cur.user = e.user;
                cur.touched = e.touched;
                merged = true;
                break;
            }
        }
        if (!merged) add_user(e);
    }
    // 基线 = 文件内容。内存里由 phrases.txt 等其它来源加的 user 词不在基线里，
    // 保存时会作为「新增」合并进文件 —— 和原来的整文件写回行为一致。
    set_user_baseline(std::move(loaded));
    return true;
}


bool Lexicon::read_file_entries(const std::string & path, std::vector<Entry> & out) {
    // 一次读进缓冲再解析：每条目原本要 4 次小 read（词长、词、拼音段、
    // 权重/标志），39 万条就是上百万次 ifstream 调用。整文件读取之后
    // 用 memcpy 解析，既快又便于做边界检查。
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streampos end_pos = in.tellg();
    if (end_pos < 12) return false;               // magic + version + count
    const size_t size = static_cast<size_t>(end_pos);
    in.seekg(0, std::ios::beg);
    std::vector<unsigned char> buf(size);
    in.read(reinterpret_cast<char *>(buf.data()), static_cast<std::streamsize>(size));
    if (!in || in.gcount() != static_cast<std::streamsize>(size)) return false;

    const unsigned char * p = buf.data();
    const unsigned char * const end = p + buf.size();
    auto need = [&](size_t n) { return static_cast<size_t>(end - p) >= n; };
    auto get_u32 = [&](uint32_t & v) {
        if (!need(4)) return false;
        std::memcpy(&v, p, 4);
        p += 4;
        return true;
    };

    if (std::memcmp(p, kMagic, 4) != 0) return false;
    p += 4;
    uint32_t ver = 0, n = 0;
    if (!get_u32(ver) || !get_u32(n) || ver != kVersion) return false;
    // 每条最少 4(wl)+4(pn)+8(weight)+1(flag)=17 字节；先挡住坏 count，
    // 否则 reserve 一个离谱的大数组会把宿主进程拖死。
    if (static_cast<size_t>(n) > (buf.size() - 12) / 17) return false;

    std::vector<Entry> es;
    es.reserve(n);
    for (uint32_t i = 0; i < n; i++) {
        Entry e;
        uint32_t wl = 0;
        if (!get_u32(wl) || wl > 512 || !need(wl)) return false;
        e.word.assign(reinterpret_cast<const char *>(p), wl);
        p += wl;

        uint32_t pn = 0;
        if (!get_u32(pn) || pn > 64) return false;
        e.py.resize(pn);
        for (uint32_t j = 0; j < pn; j++) {
            uint32_t sl = 0;
            if (!get_u32(sl) || sl > 64 || !need(sl)) return false;
            e.py[j].assign(reinterpret_cast<const char *>(p), sl);
            p += sl;
        }

        if (!need(8)) return false;
        std::memcpy(&e.weight, p, 8);
        p += 8;
        uint8_t u = 0;
        if (!need(1)) return false;
        u = *p++;
        // 标志位：bit0 = user，bit1 = touched。以前只读 bit0 写成
        // `user = u != 0`，touched-only 的条目（flags=2）被当成 user=true，
        // 一加载就白拿 +9 的用户词加分 —— 排序会被静默带偏。
        e.user = (u & 1) != 0;
        e.touched = (u & 2) != 0;
        es.push_back(std::move(e));
    }
    out = std::move(es);
    return true;
}

bool Lexicon::load_file(const std::string & path) {
    std::vector<Entry> es;
    if (!read_file_entries(path, es)) return false;
    load(std::move(es));
    return true;
}

}  // namespace mo::engine
