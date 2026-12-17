// 普通话拼音音节：合法性判断与切分。
//
// 音节 = 声母（可空）+ 韵母 + 声调（输入里不带）。合法组合约 400 个，
// 不是声母韵母的笛卡尔积——比如 j/q/x 只能配 i/ü 系，zh/ch/sh/r 不配 o 开口呼。
// 这里用「声母 × 韵母白名单」两张表表达，避免写死 400 个字符串。
#pragma once

#include <string>
#include <vector>

namespace mo::engine {

// 声母（含零声母）。零声母的音节形如 a/e/o/ai/ei/ao/ou/an/en/ang/eng/er/yi/wu/yu
enum class Initial : unsigned char {
    Zero = 0,
    B, P, M, F,
    D, T, N, L,
    G, K, H,
    J, Q, X,
    Zh, Ch, Sh, R,
    Z, C, S,
    Y, W,
};

// 韵母（按开口度分组，组内共享声母搭配规则）
enum class Final : unsigned char {
    // 单韵母
    A, O, E, I, U, V,                      // V 表示 ü
    // 复韵母
    Ai, Ei, Ao, Ou,
    // 前鼻音（In/Un 独立于下面的 i/u 开头系列，避免重名）
    An, En, In, Un,
    // 后鼻音
    Ang, Eng, Ing, Ong,
    Er,
    // i 开头（齐齿呼）
    Ia, Ie, Iao, Iou, Ian, Iang,
    // u 开头（合口呼）
    Ua, Uo, Uai, Uei, Uan, Uen, Uang, Ueng,
    // ü 开头（撮口呼）
    Ve, Van, Vn,
    // zhi/chi/shi/ri/zi/ci/si 的那个 i（整体认读，不与齐齿呼的 i 混淆）
    I_,
    Count,
};

struct Syllable {
    Initial initial = Initial::Zero;
    Final fin = Final::A;
    std::string text;   // 带声调的规范化写法，ü 写作 v

    bool operator==(const Syllable & o) const { return initial == o.initial && fin == o.fin; }
    bool operator<(const Syllable & o) const { return text < o.text; }
};

// 一个音节在输入串里的位置
struct Span {
    size_t start = 0, len = 0;
    Syllable syl;
};

// 声母韵母拼成音节字符串（不含声调）
std::string syllable_text(Initial ini, Final fin);

// 整串是不是单个合法音节；是则返回长度，否则 0
size_t match_syllable(const std::string & s, size_t pos, Syllable * out = nullptr);

// 切分整串。返回所有可能的切法（歧义时多条），按「音节数少优先」排序。
// 输入里的 ' 分隔符会强制断开；v/ü 归一化为 v。
// 切不出合法音节时返回空。
std::vector<std::vector<Span>> segment(const std::string & input);

// 单条切法（贪心优先，够用且快）；切不出返回空
std::vector<Span> segment_greedy(const std::string & input);

// 切到能切的地方，末尾允许剩一个未完成的音节。
//
// 输入法的常态是「末尾有半个音节」—— 打 jintiantianqizenmey 时末尾的 y
// 是正在敲的 yang。segment() 要求整串切开，这种输入会返回空，上层就
// 误判成「不是拼音输入」。
//
// 返回的每个方案都是「某个长度的合法前缀」，按切除字符数降序（最长在前）。
// 和 segment() 的契约不同，两者不能互换。
std::vector<std::vector<Span>> segment_with_tail(const std::string & input);

// 部分上屏的切分点：选中一个覆盖 consume 个音节的候选时，
// 应该从输入串的第几个字符之后截断。
//
// 返回 true 表示「需要部分上屏」，cut 是切点，rest 是留在输入串里的剩余拼音。
// 返回 false 表示「不该部分上屏」——调用方应该走完整 commit。
//
// 抽成独立函数的原因：这段逻辑原来埋在 TextService::commit_partial 里，
// 只能靠真机打字验证，测不到。而它出过两次事故：
//   - 末尾带半个音节时 segment 返回空 → 算不出切点 → 空上屏，后面全丢
//   - consume 等于前缀音节数但还有零头时 → cut 取到串尾 → 零头被一起上屏
//
// 语义要点：
//   consume == 前缀音节数 且 没有零头  → 全覆盖，返回 false（走完整 commit）
//   consume == 前缀音节数 但 有零头     → 零头必须留下，返回 true
//   consume <  前缀音节数              → 正常切分
bool partial_cut(const std::string & input, const std::vector<Span> & spans, size_t consume,
                 size_t * cut, std::string * rest);

// 前缀切分：输入末尾可能是半个音节（"jint" = jin + "t"）。
// 返回已完成的音节 + 末尾未完成的前缀；连一个完整音节都没有时返回空。
struct PrefixSeg {
    std::vector<Span> done;   // 完整音节
    std::string tail;         // 末尾未完成的部分（空表示整串都是完整音节）
};
PrefixSeg segment_prefix(const std::string & input);

// 以 prefix 开头的全部音节（"t" → ta/tan/tang/…）。prefix 为空时返回空。
//
// limit > 0 时最多返回这么多个。调用方只需要凑够一屏候选，没必要把
// 75 个音节全部展开 —— 实测单字母 z 展开 75 个、每个都查一次树，
// 要 900µs 以上，而用户真正看得到的只有前 9 个候选。
std::vector<std::string> syllables_with_prefix(const std::string & prefix, size_t limit = 0);

// 容错切分：输入里有拼错的字符时，跳过它继续切。
//
// 用户在拼音串里改错字（左右键挪光标 + 退格）是能做对的，但改完可能
// 还是错的 —— woyaojiia（多一个 i）、xianshii（多一个 i）。这两种
// segment() 都返回空，候选窗一片空白，等于「改了也没用」。
//
// 策略：遇到切不出的位置就跳过一个字符，继续往后切。累计跳过 >= 2 个
// 字符就放弃（错太多，猜不出来，别乱给候选）。
//
// dropped 返回被跳过的字符数（0 表示整串本来就合法）。
// 返回空表示连容错也切不出（或跳过太多）。
std::vector<Span> segment_tolerant(const std::string & input, int * dropped = nullptr);

// 音节表总条目数。文档和测试要引用这个数，别再拿测试抽样数组的长度当总数。
size_t syllable_count();

// 模糊音：判断两个音节是否可能相同（含 zh/z、n/l、an/ang、in/ing、en/eng 等）
// conf 为空表示不开模糊音
struct FuzzyConfig {
    bool z_zh = false, c_ch = false, s_sh = false;
    bool n_l = false;
    bool an_ang = false, en_eng = false, in_ing = false;
    bool f_h = false, r_l = false;
    bool iu_ui = false, ie_ei = false, uo_o = false;
    bool v_u = false;     // ü 当 u（nv → nu）
    bool ian_iang = false, uan_uang = false;
};
bool fuzzy_equal(const Syllable & a, const Syllable & b, const FuzzyConfig & conf);

// 音节的完整拼音（不含声调），用于词库索引
std::string pinyin_of(const Syllable & s);

}  // namespace mo::engine
