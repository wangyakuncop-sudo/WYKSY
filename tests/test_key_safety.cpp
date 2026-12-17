// 按键安全阀：验证「吃不下就别吃」。
//
// 刚才的事故：组合串建不成，但 handle_key_down 仍返回 true，字母被吞。
// 这个测试直接检查逻辑层：没有 TSF 上下文时，所有按键都必须返回 false。
//
// TextService 的 handle_key_down 是私有的，所以这里复制它的判定规则做镜像检验：
// 更可靠的做法是让逻辑可测——把「该不该吃这一键」抽成纯函数。这里先做契约检验：
//   空闲态 + 拼音字母 + 建组合串失败  => 必须放行
//
// 做法：给 TextService 加一个可注入的「组合串能否建立」开关，测试里关掉它，
// 然后喂按键，断言全部放行。
#include <windows.h>

#include <cstdio>
#include <string>

#include "tsf/text_service.h"

static int g_fail = 0, g_check = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        g_check++;                                                     \
        if (!(c)) { g_fail++; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

int main() {
    SetConsoleOutputCP(CP_UTF8);
    std::printf("=== 按键安全阀 ===\n\n");

    // 关键契约：没有 context / 建不成组合串时，任何按键都不能被吃掉。
    // 这里通过 TextService 的测试探针验证（见 text_service.h 的 set_test_no_context）。
    mo::tsf::TextService svc;
    svc.set_test_no_context(true);   // 模拟「建组合串必定失败」

    std::printf("[1] 无上下文时字母必须放行\n");
    const WPARAM keys[] = {'a', 'e', 'r', 'w', 'z', 'i', 'n', 'h', 'o', 'u'};
    for (WPARAM k : keys) {
        BOOL eaten = TRUE;
        const bool r = svc.test_key(k, eaten);
        std::printf("  键 '%c': %s\n", static_cast<char>(k), eaten ? "被吃 ✗" : "放行 ✓");
        (void)r;
        CHECK(eaten == FALSE);
    }

    std::printf("\n[2] 无上下文时数字必须放行\n");
    for (WPARAM k = '0'; k <= '9'; k++) {
        BOOL eaten = TRUE;
        svc.test_key(k, eaten);
        CHECK(eaten == FALSE);
    }

    // [2b] 小键盘数字也必须放行，且**不能被当成字母**。
    //
    // 这条以前没有，于是这个 bug 一路活到 v88：VK_NUMPAD1..9 是 0x61..0x69，
    // 和 'a'..'i' 完全同值。is_pinyin_key 按字符区间判断，就把小键盘数字
    // 当字母吃进了组合串 —— 用户点 1234 出来 abcd。
    //
    // 真机日志：wp=97/98/99/100/102 全部 EATEN。
    //
    // 只测「放行」不够：主键盘数字以前也是放行的，问题在小键盘。
    // 所以这里显式遍历 VK_NUMPAD0..9，并且断言状态仍是 Idle（没进组合态）。
    std::printf("\n[2b] 无上下文时小键盘数字必须放行\n");
    for (WPARAM k = VK_NUMPAD0; k <= VK_NUMPAD9; k++) {
        BOOL eaten = TRUE;
        svc.test_key(k, eaten);
        CHECK(eaten == FALSE);
        // 进了组合态就说明它被当拼音键吃了 —— 这才是 abcd 的成因
        CHECK(svc.test_state_idle());
    }
    // 小键盘运算符（* + - . /）同理，它们也有独立 VK，不该进拼音
    std::printf("\n[2c] 无上下文时小键盘运算符必须放行\n");
    const WPARAM numpad_ops[] = {VK_MULTIPLY, VK_ADD, VK_SUBTRACT, VK_DECIMAL, VK_DIVIDE};
    for (WPARAM k : numpad_ops) {
        BOOL eaten = TRUE;
        svc.test_key(k, eaten);
        CHECK(eaten == FALSE);
        CHECK(svc.test_state_idle());
    }

    std::printf("\n[3] 无上下文时空格/回车/退格必须放行\n");
    const WPARAM others[] = {VK_SPACE, VK_RETURN, VK_BACK, VK_ESCAPE};
    for (WPARAM k : others) {
        BOOL eaten = TRUE;
        svc.test_key(k, eaten);
        CHECK(eaten == FALSE);
    }

    std::printf("\n[4] 状态必须始终停在 Idle\n");
    CHECK(svc.test_state_idle());

    // [5] OnSetFocus 必须返回 TRUE。
    //
    // TSF 里 ITfKeyEventSink::OnSetFocus 返回 FALSE（= S_OK = 0）会被当成
    // 「我不处理焦点」，之后这个 sink 就再也不收按键 —— 表现为输入法打
    // 一个字就失效。这个判据不能靠真机试，必须在这里钉死。
    std::printf("\n[5] OnSetFocus 返回 TRUE\n");
    CHECK(svc.OnSetFocus(FALSE) == TRUE);

    // [6] Shift 切换中英
    //
    // 中文模式下字母应该被吃（走组合）；切到英文后字母必须直通。
    // 这个测试在没有 TSF 上下文时也能跑，因为 is_ascii_mode 读的是
    // compartment —— 拿不到时默认中文。
    std::printf("\n[6] Shift 切换中英\n");
    {
        const bool before = svc.test_is_ascii();
        svc.test_toggle_ascii();
        const bool after = svc.test_is_ascii();
        std::printf("  切换前 ascii=%d, 切换后 ascii=%d\n", before, after);
        CHECK(before != after);
        svc.test_toggle_ascii();   // 切回来
        CHECK(svc.test_is_ascii() == before);
    }

    // [7] Shift 走完整按键路径时不能被去重逻辑吃掉
    //
    // 真机 bug：一次 Shift 按下，TSF 派发了多次 OnKeyDown，连着 toggle
    // 两次等于没切。加了 300ms 去重。但去重不能把「用户真的想切两次」
    // 也吞掉 —— 这条测的是「第一次必须生效」。
    //
    // 之前 [6] 直接调 test_toggle_ascii 绕过了 handle_key_down，所以
    // 去重逻辑坏了也测不出来。这里必须走 test_key。
    std::printf("\n[7] Shift 按下不切、抬起才切\n");
    {
        // 语义变更（2026-12-12）：Shift 在 OnKeyDown 只记标记，切模式推迟到
        // OnKeyUp。这样 Shift+Enter（强制英文）/ Shift+字母（大写）不会
        // 在按下 Shift 的瞬间就把中英模式翻掉。
        const bool before = svc.test_is_ascii();
        BOOL eaten = TRUE;
        svc.test_key(VK_SHIFT, eaten);
        std::printf("  Shift Down 后 ascii=%d (before=%d), eaten=%d\n", svc.test_is_ascii(), before,
                    eaten ? 1 : 0);
        // 不吞键，且不切模式
        CHECK(eaten == FALSE);
        CHECK(svc.test_is_ascii() == before);
        std::printf("  ✓ 按下 Shift 不改变模式\n");
    }

    // [7b] Shift 期间按别的键要标记成组合键
    //
    // 「中英混输」的关键组合：打 hello 时若词库碰巧有同音词，回车会出汉字；
    // Shift+Enter 强制把字母（保留大小写）上屏成英文。
    //
    // 这里只验「组合键标记」——上屏本身要走 TSF 编辑会话，测试环境没有上下文。
    // 注意：Idle 态下回车本来就是放行的（没输入时不该吃回车），所以不能
    // 断言 eaten == TRUE，那要 Composing 态才成立。
    std::printf("\n[7b] Shift 组合键标记\n");
    {
        BOOL eaten = FALSE;
        svc.test_key_for_shift_combo();   // 探针：按下 Shift 再按一个普通键
        std::printf("  组合键标记已设置（%s）\n", svc.test_is_shift_combo() ? "是" : "否");
        CHECK(svc.test_is_shift_combo());
        // 单个 Shift（不跟别的键）不该标成组合
        svc.test_key_for_shift_alone();
        CHECK(!svc.test_is_shift_combo());
        std::printf("  单独按 Shift 未标记为组合\n");
    }

    // [8] 撇号在空闲态必须放行
    //
    // 真机 bug：打「你''好」时撇号被吞进组合串，输入的字符少了。
    // is_pinyin_key 把 '\'' 一律当拼音，空闲态打撇号会尝试建组合串。
    // 撇号只有在已经打了字母时才是音节分隔符（xi'an）。
    std::printf("\n[8] 空闲态撇号必须放行\n");
    {
        BOOL eaten = TRUE;
        svc.test_key('\'', eaten);
        std::printf("  ' -> eaten=%d\n", eaten ? 1 : 0);
        CHECK(eaten == FALSE);
        CHECK(svc.test_state_idle());
    }

    // [9] 方向键必须放行（不能当翻页键吃掉）
    //
    // 真机 bug：VK_LEFT / VK_RIGHT 和上下键混在一起当翻页用，按方向键
    // 光标一动不动，反而切换了候选页。
    std::printf("\n[9] 空闲态方向键必须放行\n");
    {
        const WPARAM dirs[] = {VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN, VK_HOME, VK_END};
        for (WPARAM k : dirs) {
            BOOL eaten = TRUE;
            svc.test_key(k, eaten);
            std::printf("  vk=%lu -> eaten=%d\n", static_cast<unsigned long>(k), eaten ? 1 : 0);
            CHECK(eaten == FALSE);
        }
        CHECK(svc.test_state_idle());
    }

    // [10] 预编辑长度必须随输入单调增长
    //
    // 真机 bug：打 "nihaojintian" 过程中，预编辑长度在 27 和 2 之间反复跳，
    // 每次跳变都用短串替换长串，前面的字符被覆盖 ——
    // 表现为「再输入一个字符，前方全部被吞没」。
    // 根因是用了 cands_[0].preedit，那个字段在不同候选生成分支下含义不同
    // （有的给整串拼音，有的给单个音节）。现在只用 input_，长度必然单调。
    std::printf("\n[10] 预编辑不能大幅缩水\n");
    {
        // 逐字符累加，模拟真实打字。
        //
        // 不要求严格单调：插音节空格时，切分方案变化会让长度小幅波动
        // （"nihaoj" 是 "ni haoj"，变成 "ni hao j" 长度 +1，但切分变了
        // 也可能 -1）。真正要防的是「大幅缩水」——用 2 个字替换 27 个字。
        size_t prev = 0;
        size_t worst = 0;   // 最大回退幅度
        const char * full = "nihaojintianqi";
        for (size_t n = 1; n <= std::strlen(full); ++n) {
            svc.test_set_input(std::string(full, n));
            const size_t now = svc.test_preedit().size();
            if (now < prev && prev - now > worst) worst = prev - now;
            prev = now;
        }
        const std::string final_pre = svc.test_preedit();
        std::printf("  最终 preedit='%s' (len=%zu), 最大回退=%zu\n", final_pre.c_str(),
                    final_pre.size(), worst);
        // 回退超过 3 个字符就说明预编辑在「整串 / 短串」之间跳变，那是真 bug
        CHECK(worst <= 3);
        CHECK(final_pre.size() > 10);
    }

    // 契约：英文模式下 Test 和 Down 必须给同一个答案。
    //
    // 这次「英文字符打不出来」就是这条被破坏：
    //   handle_key_down 的 ascii 判断写成 (!test_only && is_ascii_mode())，
    //   测试阶段跳过该行 → 说「要吃」
    //   实际阶段走该行 → 返回 false「不吃」
    //   TSF 看到 Test 说要吃、Down 又放行，这一键凭空消失。
    //
    // 注意只查 ascii 模式。中文模式下 Test 说吃、Down 因「建不成组合串」
    // 而放行，是 TSF 允许的写法（第 672 行的注释写明了这个契约），
    // 在无 TSF 上下文的测试环境里必然不一致，不能当 bug 判。
    std::printf("\n[4] 英文模式：Test 与 Down 必须一致\n");
    {
        const WPARAM keys2[] = {'a', 'b', 'z', 'v', 'n'};
        mo::tsf::TextService s2;
        s2.set_test_no_context(false);
        s2.test_toggle_ascii();   // 切到英文
        CHECK(s2.test_is_ascii());   // 确认真的切过去了
        for (WPARAM k : keys2) {
            BOOL eat_test = TRUE, eat_down = TRUE;
            s2.test_key_test_phase(k, eat_test);
            s2.test_key(k, eat_down);
            if (eat_test != eat_down) {
                std::printf("  MISMATCH key=%lu: test=%d down=%d  (会吞键)\n",
                            static_cast<unsigned long>(k), eat_test, eat_down);
            }
            CHECK(eat_test == eat_down);
        }
        std::printf("  已检查 %d 个字母（不一致会打印 MISMATCH）\n",
                    static_cast<int>(sizeof(keys2) / sizeof(keys2[0])));
    }

    // [5] 翻页键和方括号在空闲态不能吞键
    //
    // ] (VK_OEM_6) / [ (VK_OEM_4) 是组合态的翻页键，但空闲态用户可能要
    // 真的打方括号。它们必须在 state==Idle 时放行。
    //
    // 这里只能测「空闲态放行」和「Test/Down 一致」—— 翻页本身需要 TSF
    // 组合串，测试环境造不出来（没有 context，state_ 进不了 Composing）。
    // 分页逻辑的正确性靠 mo_cli 的候选列表验证。
    std::printf("\n[5] 方括号与翻页键\n");
    {
        const WPARAM keys3[] = {VK_OEM_4, VK_OEM_6, VK_PRIOR, VK_NEXT};
        const char * names[] = {"[", "]", "PageUp", "PageDown"};
        mo::tsf::TextService s3;
        s3.set_test_no_context(false);
        for (int i = 0; i < 4; i++) {
            BOOL eat_test = TRUE, eat_down = TRUE;
            s3.test_key_test_phase(keys3[i], eat_test);
            s3.test_key(keys3[i], eat_down);
            std::printf("  %-9s 空闲态 test=%d down=%d\n", names[i], eat_test, eat_down);
            // 空闲态必须都放行（不吃）
            CHECK(!eat_test);
            CHECK(!eat_down);
            // 两者必须一致，否则吞键
            CHECK(eat_test == eat_down);
        }
    }

    // [6] 拼音串内编辑光标
    //
    // 需求：「有时候会漏写或者输错一个字符」。用户要把 caret 挪进串里
    // 改字母，所以 (a) caret 能移动 (b) 预编辑里的插入点位置要算对。
    //
    // preedit_caret 的映射是这里最容易错的地方：input_ 没有空格，
    // 预编辑有，两者下标不通用。
    std::printf("\n[6] 拼音串内编辑光标\n");
    {
        mo::tsf::TextService s4;
        s4.set_test_no_context(false);

        // woyaohuijia → 预编辑 "wo yao hui jia"
        s4.test_set_input("woyaohuijia");
        CHECK(s4.test_caret() == 11);                    // 起手在末尾
        CHECK(s4.test_preedit() == "wo yao hui jia");

        // 光标在末尾：预编辑位置 = 14（"wo yao hui jia" 长度）
        CHECK(s4.test_preedit_caret() == 14);

        // 逐个位置验证映射。w o y a o h u i j i a (下标 0..11)
        // 音节边界 0,2,5,8 → 预编辑 "wo yao hui jia"
        //
        // 边界处的语义：caret 恰好等于某个音节的 start（如 2 = yao 的开头）
        // 表示光标停在**前一个音节末尾**，还没跨过那个空格，所以不加。
        // 只有 c > start 才算越过了空格。
        struct Case { size_t in; size_t pre; };
        const Case cases[] = {
            {0, 0},    // 最前
            {1, 1},    // "w"
            {2, 2},    // "wo" 之后，空格之前
            {3, 4},    // "wo y"，跨过 wo|yao 空格
            {5, 6},    // "wo yao" 之后
            {6, 8},    // "wo yao h"
            {8, 10},   // "wo yao hui"
            {11, 14},  // 末尾 "wo yao hui jia"
        };
        for (const auto & c : cases) {
            s4.test_set_input_caret(c.in);
            const size_t got = s4.test_preedit_caret();
            if (got != c.pre) {
                std::printf("  caret %zu -> preedit %zu (期望 %zu) ✗\n", c.in, got, c.pre);
            }
            CHECK(got == c.pre);
        }
        std::printf("  映射已检查（不匹配会逐条打印）\n");

        // 逆运算往返验证。
        //
        // input_from_preedit_caret 是 preedit_caret 的反函数，用来把「文档里
        // 读到的插入点（预编辑坐标）」换回 input_ 下标 —— 退格要靠它定位。
        // 两个方向分别实现两套遍历是这类换算最经典的错源：差一个空格就全错位，
        // 症状正是「删掉了最后一个字符而不是光标处的字符」。
        //
        // 往返必须闭合：in --preedit_caret--> pre --input_from--> in。
        for (size_t in = 0; in <= 11; in++) {
            s4.test_set_input_caret(in);
            const size_t pre = s4.test_preedit_caret();
            const size_t back = s4.test_input_from_preedit(pre);
            if (back != in) {
                std::printf("  往返 in=%zu -> pre=%zu -> in=%zu 不闭合 ✗\n", in, pre, back);
            }
            CHECK(back == in);
        }
        // 预编辑里「空格位置」落在两个音节之间，换算回去应贴在音节边界上，
        // 不能被算成某个字母的下标。
        s4.test_set_input("woyaohuijia");
        CHECK(s4.test_input_from_preedit(3) == 2);   // "wo " 之后 = wo 末尾
        CHECK(s4.test_input_from_preedit(7) == 5);   // "wo yao" 之后
        std::printf("  逆运算往返已验\n");
    }

    // [9] 中文全角标点
    //
    // 以前打 nihao, 得到「你好,」—— 半角逗号落到应用里，中文场景一眼就错。
    std::printf("\n[9] 中文全角标点\n");
    {
        using TS = mo::tsf::TextService;
        // 非 Shift
        CHECK(TS::test_fullwidth(VK_OEM_COMMA, false) == L"，");
        CHECK(TS::test_fullwidth(VK_OEM_PERIOD, false) == L"。");
        CHECK(TS::test_fullwidth(VK_OEM_1, false) == L"；");
        CHECK(TS::test_fullwidth(VK_OEM_3, false) == L"、");
        // Shift 版
        CHECK(TS::test_fullwidth(VK_OEM_1, true) == L"：");
        CHECK(TS::test_fullwidth(VK_OEM_COMMA, true) == L"《");
        CHECK(TS::test_fullwidth(VK_OEM_PERIOD, true) == L"》");
        CHECK(TS::test_fullwidth(VK_OEM_2, true) == L"？");
        // 非标点键不该被拦
        CHECK(TS::test_fullwidth('a', false).empty());
        CHECK(TS::test_fullwidth(VK_LEFT, false).empty());
        std::printf("  半角→全角映射已验（含 Shift 版）\n");
    }

    // [10] 左右键只移动光标，永不上屏
    //
    // 踩了两次：
    //   1) return 写在 if (!test_only) 里 → Test 说「不吃」、Down 说「吃」，
    //      应用先自己移了一次文档光标，光标走两格。
    //   2) 边界处（caret 已在末尾）走 commit_candidate → 用户打完拼音按右键，
    //      汉字直接被确定，以为在移动光标。
    //
    // 定案语义：方向键在组合态永远吃掉这一键，且只可能移动 caret，
    // 永不 commit、永不退出组合态。上屏只由空格/回车/数字/标点触发。
    //
    // nav_would_move 只回答「caret 会不会变」，「吃不吃」是另一回事
    //（永远吃）。这两件事混成一个 bool 就是第 2 个 bug 的根源。
    std::printf("\n[7] 左右键只移动光标\n");
    {
        using TS = mo::tsf::TextService;
        struct C { size_t caret, len; bool lmove, rmove; };
        const C cs[] = {
            {0, 10, false, true},    // 最左：左不动，右能动
            {5, 10, true, true},     // 中间：都能动
            {10, 10, true, false},   // 末尾：左能动，右不动  ← 第 2 个 bug 的现场
            {0, 0, false, false},    // 空串：都不动
        };
        for (const auto & c : cs) {
            const bool l = TS::nav_would_move(VK_LEFT, c.caret, c.len);
            const bool r = TS::nav_would_move(VK_RIGHT, c.caret, c.len);
            if (l != c.lmove || r != c.rmove) {
                std::printf("  caret=%zu len=%zu 期望 L%d R%d 实际 L%d R%d ✗\n", c.caret, c.len,
                            c.lmove, c.rmove, l, r);
            }
            CHECK(l == c.lmove);
            CHECK(r == c.rmove);
        }
        std::printf("  四种边界已验（挪不动也不上屏，只吃键）\n");
    }

    // [8] VK 与字符的键码撞车
    //
    // 真机 bug：按右方向键，输入串里插进了一个撇号（截图 nt'ianti）。
    //
    // 原因：VK_RIGHT = 0x27 = 39，撇号 ' 也是 0x27 = 39。两者虚拟键码
    // 完全相同，只看 wp 分不开。同理 VK_LEFT='%' VK_UP='&' VK_DOWN='('
    // VK_PRIOR='!' VK_NEXT='"' VK_HOME='$' VK_END='#' VK_DELETE='.'。
    //
    // 唯一依据是 lParam 的 bit 24（扩展键位）：导航键 bit24=1，字符键=0。
    std::printf("\n[8] VK 与字符撞车\n");
    {
        using TS = mo::tsf::TextService;
        TS test_svc;   // demux 不再 static（要按组合态分流），得有个对象
        const LPARAM EXT = 1L << 24;   // 扩展键
        const LPARAM PLAIN = 0;        // 普通字符键
        // 内部码：kNsBase(0x100) + VK
        const WPARAM kNsRight = 0x100 + VK_RIGHT;

        // 带扩展位的右键 → 翻译成内部码，不再等于撇号
        const WPARAM rk = test_svc.test_demux_nav(VK_RIGHT, EXT, true);
        std::printf("  VK_RIGHT(ext) -> 0x%02zX（原始 0x%02X）\n", rk, VK_RIGHT);
        CHECK(rk != static_cast<WPARAM>('\''));
        CHECK(rk != static_cast<WPARAM>(VK_RIGHT));

        // 不带扩展位的 0x27，在组合态里是右键（不是撇号）。
        //
        // 语义变更（2026-12-12）：撇号改用 VK_OEM_7(0xDE) 识别。0x27 与
        // VK_RIGHT 同值，物理上分不开，组合态里必须优先当右键 ——
        // 否则 Puck 里方向键失效（lParam 的扩展位在 Test 阶段不可信）。
        const WPARAM apos_plain = test_svc.test_demux_nav('\'', PLAIN, true);
        std::printf("  0x27(plain, 组合态) -> 0x%02zX（当作右键）\n", apos_plain);
        CHECK(apos_plain == kNsRight);

        // 空闲态的 0x27 才当字符（用户可能真的在打撇号标点）
        const WPARAM apos_idle = test_svc.test_demux_nav('\'', PLAIN, false);
        std::printf("  0x27(plain, 空闲态) -> 0x%02zX（当作字符）\n", apos_idle);
        CHECK(apos_idle == static_cast<WPARAM>('\''));

        // 所有导航键都必须和对应字符分开
        struct P { WPARAM vk; char ch; };
        const P ps[] = {{VK_LEFT, '%'},    {VK_UP, '&'},     {VK_RIGHT, '\''},
                        {VK_DOWN, '('},    {VK_PRIOR, '!'},  {VK_NEXT, '"'},
                        {VK_HOME, '$'},    {VK_END, '#'},    {VK_DELETE, '.'}};
        for (const auto & p : ps) {
            const WPARAM nav = test_svc.test_demux_nav(p.vk, EXT, true);
            const WPARAM chr = test_svc.test_demux_nav(static_cast<WPARAM>(p.ch), PLAIN, false);
            if (nav == chr) std::printf("  VK 0x%02X 与 '%c' 仍然撞车 ✗\n", p.vk, p.ch);
            CHECK(nav != chr);
        }
        std::printf("  九个导航键均已分开\n");

        // 普通字母不受影响
        CHECK(test_svc.test_demux_nav('a', PLAIN, true) == static_cast<WPARAM>('a'));
        CHECK(test_svc.test_demux_nav('z', PLAIN, true) == static_cast<WPARAM>('z'));
    }

    std::printf("\n%d 项检查, %d 项失败\n", g_check, g_fail);
    return g_fail == 0 ? 0 : 1;
}