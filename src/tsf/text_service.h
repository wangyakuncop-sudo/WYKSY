// TSF 输入法前端：注册、按键拦截、组合串（预编辑）管理。
//
// TSF（Text Services Framework）是 Windows 的输入法接口。一个输入法是一个
// COM 组件，实现 ITfTextInputProcessor（激活/停用）与 ITfKeyEventSink（按键）。
//
// 线程模型：TSF 在调用 Activate 时给出 ITfThreadMgr，组件要挂在它的
// 文档管理器上。STA 线程，COM 对象不跨线程。
//
// 生命周期：
//   加载 → DllGetClassObject → ClassFactory → CreateInstance → ITfTextInputProcessor
//   Activate()    装 sink、注册 ITfKeyEventSink、取得 ITfDocumentMgr
//   Deactivate()  卸 sink、放弃组合串
#pragma once

#include <windows.h>
#include <msctf.h>

#include <atomic>
#include <memory>
#include <string>

#include "engine/cand.h"
#include "engine/lexicon.h"
#include "tsf/compartment_sink.h"
#include "ui/candidate_window.h"
#include "tsf/lang_bar.h"

namespace mo::ai { class HostContext; }

namespace mo::tsf {

// 输入法的全局配置（注册时用）
struct Profile {
    const wchar_t * name = L"语脉";
    const wchar_t * clsid = L"{B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}";
    const wchar_t * guid_profile = L"{C5F4B2E3-9D8E-4B6F-A7C8-3E2D1F0A9B8C}";
    // 0x0804 = 简体中文
    unsigned long langid = 0x0804;
};

// 一次输入过程的状态机
enum class State {
    Idle,        // 没有组合串，按键直接给应用
    Composing,   // 正在输入拼音，有组合串与候选
};

// 输入法的运行时状态（一个 TSF 实例一个）
// 注意：ITfTextInputProcessorEx 已经继承了 ITfTextInputProcessor。
// 这里如果再直接写 public ITfTextInputProcessor，会重复继承同一个基类，
// 产生两个 IUnknown 槽 —— COM 身份规则被破坏，TSF 的 sink 链表会错乱
// （实测现象：AdviseKeyEventSink 返回 S_OK，但按键永远不到 OnTestKeyDown）。
class TextService : public ITfTextInputProcessorEx,
                    public ITfKeyEventSink,
                    public ITfCompositionSink,
                    public ITfTextEditSink,
                    public ITfThreadFocusSink,
                    public ITfThreadMgrEventSink,
                    public ITfDisplayAttributeProvider {
public:
    TextService();
    ~TextService();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void ** ppvObj) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // ITfTextInputProcessor
    STDMETHODIMP Activate(ITfThreadMgr * ptim, TfClientId tid) override;
    STDMETHODIMP Deactivate() override;

    // ITfTextInputProcessorEx
    STDMETHODIMP ActivateEx(ITfThreadMgr * ptim, TfClientId tid, DWORD dwFlags) override;

    // ITfKeyEventSink（每个按键回调都带 ITfContext）
    STDMETHODIMP OnSetFocus(BOOL fForeground) override;
    STDMETHODIMP OnTestKeyDown(ITfContext * pic, WPARAM wp, LPARAM lp, BOOL * pfEaten) override;
    STDMETHODIMP OnTestKeyUp(ITfContext * pic, WPARAM wp, LPARAM lp, BOOL * pfEaten) override;
    STDMETHODIMP OnKeyDown(ITfContext * pic, WPARAM wp, LPARAM lp, BOOL * pfEaten) override;
    STDMETHODIMP OnKeyUp(ITfContext * pic, WPARAM wp, LPARAM lp, BOOL * pfEaten) override;
    STDMETHODIMP OnPreservedKey(ITfContext * pic, REFGUID rguid, BOOL * pfEaten) override;

    // ITfCompositionSink
    STDMETHODIMP OnCompositionTerminated(TfEditCookie ecWrite, ITfComposition * pComposition) override;

    // ITfTextEditSink
    STDMETHODIMP OnEndEdit(ITfContext * pic, TfEditCookie ecReadOnly, ITfEditRecord * pEditRecord) override;

    // ITfThreadFocusSink
    STDMETHODIMP OnSetThreadFocus() override;
    STDMETHODIMP OnKillThreadFocus() override;

    // ITfThreadMgrEventSink —— 焦点/文档切换。
    //
    // 这个 sink 是「光标乱跳」的解药：不监听它的话，焦点移到另一个窗口后
    // context_ 还指着旧的 ITfContext，组合串接着往已销毁的 range 上写，
    // 光标就跑到别处去了。
    //
    // 注意 OnSetFocus 在这里是重载：ITfKeyEventSink 也有一个
    // OnSetFocus(BOOL)，签名不同，靠参数区分。
    STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr * pdim) override;
    STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr * pdim) override;
    STDMETHODIMP OnSetFocus(ITfDocumentMgr * pdimFocus, ITfDocumentMgr * pdimPrevFocus) override;
    STDMETHODIMP OnPushContext(ITfContext * pic) override;
    STDMETHODIMP OnPopContext(ITfContext * pic) override;

    // ITfDisplayAttributeProvider —— 组合串的下划线样式
    STDMETHODIMP EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo ** ppEnum) override;
    STDMETHODIMP GetDisplayAttributeInfo(REFGUID guidInfo, ITfDisplayAttributeInfo ** ppInfo) override;

    // 词库与候选窗（由外部注入，测试可替换）
    void set_lexicon(std::shared_ptr<engine::Lexicon> lex) { lex_ = std::move(lex); }
    engine::Lexicon * lexicon() { return lex_.get(); }

    // 供测试与调试：直接喂输入
    void feed_text(const std::string & s);

    // 供测试：验证 Shift 中英切换
    bool test_toggle_ascii() { return toggle_ascii_mode(); }
    bool test_is_ascii() { return is_ascii_mode(); }

    // ---- 测试探针（只在 MO_TSF_TEST 下编译进测试目标）----
    // 模拟「建组合串必定失败」：用来验证安全阀（吃不下就别吃）。
    void set_test_no_context(bool v) { test_no_context_ = v; }
    // 跑一次按键处理，eaten 报告这一键是否被吃。
    bool test_key(WPARAM wp, BOOL & eaten);
    // 跑一次**测试阶段**的处理（等价于 OnTestKeyDown），eaten 报告是否「要吃」。
    //
    // TSF 的铁律：OnTestKeyDown 说要吃、OnKeyDown 却不吃 → 这一键凭空消失。
    // 反过来（Test 说放行、Down 吃掉）也会让组合键失效。
    // 所以两者对同一按键必须给同一个答案，这条不变量要能测。
    //
    // 这次英文字符打不出来就是踩了这个坑：ascii 判断写了 !test_only，
    // 测试阶段跳过、实际阶段生效，答案不一致，字母全被吞。
    bool test_key_test_phase(WPARAM wp, BOOL & eaten);
    // 左右方向键的「该不该吃」判断（纯函数，不碰状态）。
    //
    // 抽出来是为了能测。这个判断原本写在 handle_key_down 的
    // if (!test_only) 里面，Test 阶段整块被跳过直接 return false、
    // Down 阶段又说 return true —— 应用先把右键当成自己的处理了，
    // 输入法再吃一次，光标走两格。
    //
    // 现在判断在纯函数里，Test 和 Down 调的是同一个东西，
    // 结构上就不可能不一致。
    // 左右方向键在组合态会不会挪动光标（纯函数）。
    //
    // 只回答「caret 变不变」，不回答「吃不吃」—— 到边界时挪不动但依然
    // 要吃键（不让应用去移文档光标）。这两件事必须分开，
    // 混成一个 bool 就是「边界处直接上屏」那个 bug 的根源。
    static bool nav_would_move(WPARAM wp, size_t caret, size_t len);

// 键码撞车拆解：导航键 → 内部码。
//
// VK 码沿用 ASCII 高位区，九个导航键和各字符同值：
//   VK_LEFT 0x25 = '%'   VK_RIGHT 0x27 = '\''   VK_DOWN 0x28 = '('  …
//
// 解析规则（纯函数，不看成员状态，可测）：
//   有扩展位            → 导航键
//   无扩展位 + 组合态   → 仍按导航键（拼音输入用不到 % ( ) ! " $ # . ）
//   无扩展位 + 空闲态   → 当字符放过去（用户真的想打 `(`）
//
// 🔴 composing 必须显式传，不能读 state_。历史教训：原来靠 lParam 的
// bit24 判断，而 Puck/Electron 的 OnTestKeyDown 里 lParam 没有这个位，
// 导致同一个左键 Test 判「不吃」、Down 判「吃」，宿主自己移了文档光标，
// 我们的 caret_ 不动 —— 插字插到最后、退格删最后。
WPARAM demux_nav_key(WPARAM wp, LPARAM lp, bool composing) const;
// 测试入口（同上，显式给 composing）
WPARAM test_demux_nav(WPARAM wp, LPARAM lp, bool composing) const {
    return demux_nav_key(wp, lp, composing);
}
    // 当前候选页与候选总数。翻页键要能测到「真的换页了」，
    // 光测返回值只能证明键被吃掉，证明不了页变了。
    int test_page() const { return page_; }
    size_t test_cand_count() const { return cands_.size(); }
    int test_page_size() const { return page_size_; }
    bool test_state_idle() const { return state_ == State::Idle; }
    // 预编辑文本（写进文档的那串）。测试用来断言长度单调增长、
    // 不会因为候选生成分支不同而退化。
    std::string test_preedit() const;
    // 直接设置输入串（测试用，不走按键路径）
    void test_set_input(const std::string & s) {
        input_ = s;
        caret_ = s.size();   // 跟键盘输入一致：起手光标在末尾
        page_ = 0;
    }
    // 光标位置探针。左右方向键改的就是它。
    size_t test_caret() const { return caret_; }
    // 预编辑里光标应该在的字符位置（含音节间空格）。
    size_t test_preedit_caret() const { return preedit_caret(); }
    size_t test_input_from_preedit(size_t p) const { return input_from_preedit_caret(p); }
    // 直接把光标放到指定位置（测试用）
    void test_set_input_caret(size_t c) { caret_ = c > input_.size() ? input_.size() : c; }
    // Shift 组合键标记探针。
    // 不能靠 test_key 拼出来：Idle 态回车被放行，且 test_key 走的是
    // handle_key_down 全流程，会顺带触发组合串副作用。
    bool test_is_shift_combo() const { return shift_combo_; }
    void test_key_for_shift_combo() {
        shift_down_ = true;
        shift_combo_ = false;
        // 模拟「Shift 按下后紧跟一个普通键」的标记逻辑
        if (shift_down_) shift_combo_ = true;
    }
    void test_key_for_shift_alone() { shift_down_ = true; shift_combo_ = false; }
    // 原始大小写串（英文上屏用）
    const std::string & test_raw() const { return raw_; }
    // 标点映射探针（纯函数，不会碰状态）
    static std::wstring test_fullwidth(WPARAM wp, bool shift);

private:
    LONG ref_ = 1;
    TfClientId client_id_ = TF_CLIENTID_NULL;
    ITfThreadMgr * thread_mgr_ = nullptr;
    ITfDocumentMgr * doc_mgr_ = nullptr;
    ITfContext * context_ = nullptr;
    ITfComposition * composition_ = nullptr;
    ITfCompositionView * comp_view_ = nullptr;
    // ITfTextEditSink 的 cookie。对应 context_ 上的 sink —— context 换了
    // 就要先 Unadvise 旧的、再 Advise 新的，所以要用一个 set_context()
    // 统一管，不能各处直接写 context_ = pic。
    DWORD cookie_edit_ = TF_INVALID_EDIT_COOKIE;
    // 换 context 并同步 ITfTextEditSink 的挂载。所有给 context_ 赋值的地方
    // 都必须走这里 —— 绕过它就等于「sink 挂在旧 context 上」，事件永远
    // 收不到（不是报错，是静默失效）。
    void set_context(ITfContext * ctx);
    void detach_text_edit_sink();
    DWORD cookie_focus_ = TF_INVALID_COOKIE;
    DWORD cookie_thread_mgr_ = TF_INVALID_COOKIE;   // ITfThreadMgrEventSink
    std::unique_ptr<CompartmentEventSink> keyboard_sink_;   // 输入法开/关
    TfGuidAtom attr_atom_ = TF_INVALID_GUIDATOM;            // 组合串显示属性

    State state_ = State::Idle;
    bool test_no_context_ = false;   // 测试探针：模拟建组合串必定失败
    // 中英模式。没有 TSF 上下文（测试环境）时用它兜底，真机上以
    // compartment 为准，两边通过 set_ascii_mode 同步。
    bool ascii_mode_ = false;
    std::string input_;                                  // 当前拼音串
    // 输入串内的编辑光标（字符下标，0..input_.size()）。
    //
    // 为什么需要它：左右方向键原来直接 commit 上屏，用户想改掉打错的
    // 一个字母（woyaohuijia 打成 woyaihuijia）完全没办法 —— 只能上屏再删。
    // 现在左右键在拼音串里挪光标，字母按光标位置插入，退格按光标位置删。
    //
    // 只跟 input_ 有关，跟预编辑里的空格无关：预编辑是显示层的产物，
    // 每次都从 input_ + caret_ 重新生成。
    size_t caret_ = 0;
    // 原始大小写的输入串，和 input_ 一一对应（长度相同）。
    //
    // input_ 统一小写（拼音不分大小写），但「回车/ Ctrl+回车 把字母当英文
    // 上屏」时必须还原用户敲的大小写 —— 打 WorkBuddy 不能上屏成 workbuddy。
    //
    // 单独存一份而不是给 Candidate 加字段：只有整串上屏时需要它，
    // 候选路径完全用不到，没必要污染候选结构。
    std::string raw_;
    // Shift 键「只按下还没抬起」的标记。
    //
    // Shift 单独按 = 切换中英，但 Shift 也常和别的键组合（Shift+Enter
    // 强制英文、Shift+字母 打大写）。如果在 OnKeyDown 就切模式，
    // Shift+Enter 按下 Shift 的瞬间模式就翻了，Enter 再来时组合串已被
    // 收掉，input_ 空了 —— 强制英文上屏拿不到内容。
    //
    // 正确做法：按下只记标记，抬起时才判断「期间有没有按别的键」：
    //   没按别的 → 是独立的 Shift，切模式
    //   按了别的 → 是组合键，不切
    // 这和微软拼音 / 搜狗的行为一致。
    bool shift_down_ = false;
    bool shift_combo_ = false;   // 本次 Shift 期间是否按过其他键
    std::vector<engine::Candidate> cands_;
    // 本会话已上屏的词（按时间正序，最多 12 条）。
    //
    // SRF 业务层靠它判断「刚才打了什么，现在更可能接什么」——
    // 没有它，模型只能走 engine.cpp 的 kNoContextMinChars 分支
    // （无上文时短词干脆不打分，因为那时候模型不如词频）。
    // 宿主上文读取器（UIA 读光标前文字）。懒初始化：第一次 rerank 才建。
    // 指针而不是值 —— host_context.h 头文件会带进 UIAutomation，
    // 在 text_service.h 里 include 会污染所有 include 它的文件。
    std::unique_ptr<mo::ai::HostContext> host_context_;
    std::vector<std::string> commit_history_;               // 当前候选
    int page_ = 0;                                       // 候选页
    // 每页候选数。
    //
    // 5 太少：整句输入时首项是整句、后面跟着各种前缀词，5 个往往看不到
    // 想要的。数字键 1-9 都能直接选，所以放 9 个正好用满。
    int page_size_ = 9;

    std::shared_ptr<engine::Lexicon> lex_;
    std::unique_ptr<ui::CandidateWindow> window_;
    // 语言栏按钮是 COM 对象（引用计数自管理，ref_ 归零 delete this）。
    //
    // 🔴 不能用 unique_ptr 持有 —— 那是「进程级所有权」，和 TSF 的
    // AddRef/Release 是两套账：
    //   AddItem 会让 TSF AddRef（ref=2），
    //   uninit_lang_bar 的 reset() 直接 delete → TSF 手里的指针变野 →
    //   下一次语言栏回调（GetInfo/GetStatus）踩野指针 → 宿主进程崩。
    //   实测：装上 v104（语言栏重新启用）后，WorkBuddy 窗口一用输入法就关。
    //
    // 改法：和正常 COM 一样 —— new 出来自留一份引用（ref_=1），
    // AddItem 后 TSF 另有一份；uninit 时 RemoveItem 让 TSF 放掉它的，
    // 我们再 Release 自己那份，归零时对象自己 delete。
    LangBarButton * lang_bar_ = nullptr;

    // 按键处理
    bool handle_key_down(WPARAM wp, LPARAM lp, bool test_only);
    // 输入法是否打开（GUID_COMPARTMENT_KEYBOARD_OPENCLOSE）
    bool is_keyboard_open();
    // 中文/英文模式。TRUE = 中文（吃拼音），FALSE = 英文（直通）
    bool is_ascii_mode();
    // 翻转中英模式，并写回 compartment
    void set_ascii_mode(bool ascii);
    // Shift 键切换中英
    bool toggle_ascii_mode();
    // 加载词库（幂等，lex_ 非空直接返回）
    void load_lexicon();
    // 生成预编辑串（input_ 唯一来源，带音节空格）
    std::string make_preedit() const;
    // input_ 光标位置 → 预编辑串位置（预编辑里多出音节间空格）
    size_t preedit_caret() const;
    // 预编辑串位置 → input_ 光标位置（preedit_caret 的逆运算）
    size_t input_from_preedit_caret(size_t preedit_pos) const;
    // 把文档里的实际插入点读回来，换算成 input_ 里的下标。
    //
    // 为什么需要：caret_ 靠自己维护，依赖 SetSelection 成功把插入点挪过去。
    // 宿主可能拒绝或不理这个请求（Puck/Electron 系实测有差异），于是
    // caret_ 和屏幕上的插入点脱节 —— 用户看到光标在中间，退格却删了
    // 最后一个字符。
    //
    // 返回 true 表示读到了可信值（写进 *out_input_pos）；
    // false 表示读不到（无组合串 / 查询失败），调用方退回用 caret_。
    bool sync_caret_from_doc(size_t * out_input_pos);
    // 读文档中光标前的文字（TSF 同进程，替代 UIA 跨进程那条路）
    std::string host_context_from_doc();
    void update_candidates();
    // 🔴 形状是「值」而不是 const&，故意的。
    //
    // 调用方 commit_candidate 传的是 cands_[i].text —— 一个引用。而 commit()
    // 内部会 cands_.clear()，clear 之后引用就悬空。实测后果：
    // learn_word 收到空串，个人词库永远学不进去（日志 text=''）。
    //
    // 改值传递后，进函数那一刻就拷好了，后面怎么清都不影响。
    // 代价是一次字符串拷贝（几个字到十几个字），commit 本来就要 to_wide
    // 再拷一次，这点开销可以忽略。
    void commit(std::string text);
    void commit_current();
    // 部分上屏：上屏 text（覆盖 consume 个音节），把剩下的拼音留在输入串里继续组词。
    //
    // 这是「选了候选 5『今天天气』，后面的 zen me yang 就没了」的修法。
    // 整句模式下列表里除了整句候选，还有各种前缀词（今天 / 天气 / 今天天气），
    // 它们的 consume 小于总音节数。以前不管 consume 直接 commit + 清空 input_，
    // 没被覆盖的拼音全丢。
    //
    // 返回 true 表示确实做了部分上屏（调用方不要再走 commit 的清空逻辑）。
    bool commit_partial(const std::string & text, size_t consume);
    // 选第 idx 个候选上屏。内部先试部分上屏（候选只覆盖前面几个音节时），
    // 不行才走完整 commit。所有选词路径都应该走这个，不要直接调 commit。
    void commit_candidate(size_t idx);
    // 用户词学习：上屏一个词就给它加权，攒够次数再落盘。
    // 单字不学（没有区分度，只会把高频字越推越高）。
    void learn_word(const std::string & text, const std::string & pinyin,
                    const std::vector<std::string> & syl);
    // 把用户词写回磁盘。commit 路径不直接调它，由 learn_word 计数触发。
    void save_user_dict();
    // 立刻把待落盘的学习写盘（Deactivate 时兜底用）
    void flush_user_dict();
    // 用户词库路径（DLL 同目录 user.mo）
    std::wstring user_dict_path() const;
    // 旧位置（DLL 同目录）。只用于读，兼容升级前攒下的词。
    std::wstring user_dict_path_legacy() const;
    // 挂起未保存的学习计数。进程退出前（DllMain 收不到可靠时机）
    // 靠每次落盘兜住，最多丢几次。
    unsigned learn_pending_ = 0;
    // 用户词库热重载：记住上次读/写时 user.mo 的 mtime+size 指纹。
    // 别的进程（语音同步工具 / 另一个输入法宿主）改了文件，下一次检查
    // 就能把新词/新权重增量吃进来，不重启应用也能用上。
    unsigned long long user_dict_stamp_ = 0;
    unsigned long long user_dict_checked_at_ = 0;
    // 近期语音短语上下文（供 AI 重排）；带节流，不能每次按键都读盘。
    unsigned long long voice_ctx_checked_at_ = 0;
    std::string voice_context_;
    void remember_user_dict_stamp();
    void maybe_reload_user_dict(bool force);
    void refresh_voice_context();
    void cancel_composition();
    bool ensure_composition();
    void update_composition_text();
    void move_caret_to_end();
    // 候选窗定位：取插入点屏幕坐标
    bool caret_rect(RECT * out);

    // 三个 sink 的安装/卸载
    bool init_thread_mgr_event_sink();
    void uninit_thread_mgr_event_sink();
    bool init_compartment_sink();
    void uninit_compartment_sink();
    bool init_display_attribute_atom();
    // 语言栏按钮
    bool init_lang_bar();
    void uninit_lang_bar();
    // 在编辑会话里给组合串 range 挂显示属性（否则拼音和已上屏文字长得一样）
    void apply_display_attribute(ITfContext * ctx, ITfRange * range, TfEditCookie ec);
};

// 注册与注销输入法（需要管理员权限）
bool register_profile(const Profile & p);
bool unregister_profile(const Profile & p);
// 类别注册（CLSID 到 DLL 路径）
bool register_server(HMODULE mod, const Profile & p);
bool unregister_server(const Profile & p);

}  // namespace mo::tsf
