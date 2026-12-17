// 宿主上文（光标前文字）读取 —— 对应源项目 ctxlink_win.cpp 的 UIA 读链。
//
// 为什么需要：AI 重排的模型分全靠「上文」。源项目从 UIA/COM 读光标前的
// 真实文字，我们之前只有 commit_history（本次会话上屏过的词）。
//
// commit_history 是残缺的：你在聊天窗口里打了别的字（没经过输入法上屏的）
// 它看不到。模型拿不到真实上文，只能靠字形猜，于是把「拟好」「队部」
// 这类生僻组合抬到前面 —— 这就是 v100 那轮「AI 越改越差」的根因。
//
// 这里用 UIA TextPattern 读焦点元素光标前的文字，裁到 64 字（和源项目
// 一致）。读链很短：6 个跨进程往返在 1~3ms 级，不在按键同步路径上。
//
// ⚠️ 隐私：焦点是密码框（IsPassword）一律不读。读到的东西只进内存。
#pragma once

#include <string>

namespace mo::ai {

// 读宿主光标前的文字（最多 64 字，UTF-8）。
//
// 失败/无 TextPattern/密码框 → 返回空串。
// **不要**在按键同步路径调用：这是跨进程 COM 调用，1~3ms 级开销。
class HostContext {
public:
    HostContext();
    ~HostContext();

    // 读一次。返回空串表示读不到（无焦点 / 无 TextPattern / 密码框 / 出错）。
    //
    // 调用方：TextService 在空闲时（或按键前）调一次，把结果缓存；
    // 或在 rerank 前调。
    std::string read();

    // 上次读取是否成功（诊断用）。
    bool last_ok() const { return last_ok_; }
    // 上次读取失败的原因（诊断用：no_uia / no_focus / is_password /
    // no_textpattern / empty_text / ok）
    const std::string & diag() const { return diag_; }

private:
    bool last_ok_ = false;
    std::string diag_;
    void * uia_ = nullptr;        // IUIAutomation*（void* 避免头文件污染）
    void * el_ = nullptr;         // 上次的焦点元素（缓存，减少往返）
    bool inited_ = false;
    void ensure_init();
    void release_all();
};

}  // namespace mo::ai
