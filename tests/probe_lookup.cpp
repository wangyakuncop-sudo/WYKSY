// 词库探针：查词的实际权重和拼音。
//
// 用途：候选排序出问题时，先确认底层数据。
// 例：mingzi 出「明子」不出「名字」，若两者权重相同或「明子」更高，
// 那是数据问题；若「名字」明明更高却排后面，那是排序/重复条目问题。
#include "engine/lexicon.h"
#include "engine/seed.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace mo::engine;

int main() {
    Lexicon a, b;
    std::vector<Entry> all;
    if (a.load_file("mo.mo") || a.load_file("build/mo.mo"))
        all.insert(all.end(), a.entries().begin(), a.entries().end());
    if (b.load_file("word.mo") || b.load_file("build/word.mo"))
        all.insert(all.end(), b.entries().begin(), b.entries().end());
    // 和输入法一致：seed 也并进来
    const auto seed = seed_lexicon();
    all.insert(all.end(), seed.begin(), seed.end());

    Lexicon lex;
    lex.load(std::move(all));
    std::printf("total %zu entries\n\n", lex.size());

    const char * words[] = {"名字", "明子", "名实", "教长", "请问", "情问",
                            "帮助", "绑住", "是哪里", "是那里", "那里", "哪里"};
    for (const char * w : words) {
        auto hits = lex.lookup_word(w);
        std::printf("%-8s n=%zu ", w, hits.size());
        if (hits.empty()) {
            std::printf("NOT FOUND\n");
            continue;
        }
        std::printf("weights:");
        for (const Entry * e : hits) std::printf(" %.0f", e->weight);
        std::printf("  py:");
        for (const auto & p : hits.front()->py) std::printf(" %s", p.c_str());
        std::printf("\n");
    }
    return 0;
}