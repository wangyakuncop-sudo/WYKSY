// 宿主上文读取（UIA TextPattern）—— 实现见 host_context.h 的说明。
//
// 参照源项目 /e/SRF/core/platform/windows/ctxlink_win.cpp 的 uia_read()：
//   1. GetFocusedElement 拿焦点元素
//   2. 密码框（get_CurrentIsPassword）一律不读 —— 隐私第一位
//   3. GetCurrentPattern(UIA_TextPatternId) 拿 TextPattern
//   4. GetSelection 拿光标/选区，Clone 后把 Start 端点前移 64 字
//   5. GetText 读出来
//
// 与源项目的差别：
//   - 源项目还有 COM 旁路（WPS）和缓存/线程；这里只做 UIA 这一条路
//   - 没有跨线程预解码：按调用方要求同步读（1~3ms 级）
#include "ai/host_context.h"

#include <windows.h>

#include <UIAutomation.h>
#include <UIAutomationClient.h>
#include <UIAutomationCore.h>

#include <atomic>
#include <mutex>

#pragma comment(lib, "UIAutomationCore.lib")
#pragma comment(lib, "ole32.lib")

namespace mo::ai {

namespace {

// BSTR（UTF-16）→ UTF-8。失败返回 false，out 不变。
bool bstr_to_utf8(const BSTR b, std::string & out) {
    if (!b) return false;
    const int n = SysStringLen(b);
    if (n <= 0) return false;
    const int need = WideCharToMultiByte(CP_UTF8, 0, b, n, nullptr, 0, nullptr, nullptr);
    if (need <= 0) return false;
    out.resize(static_cast<size_t>(need));
    WideCharToMultiByte(CP_UTF8, 0, b, n, out.data(), need, nullptr, nullptr);
    return true;
}

// 线程局部 COM 初始化。
//
// UIA 是 COM 组件，调之前必须 CoInitializeEx。不能只在进程级做一次 ——
// TSF 的 DLL 可能在不同线程上被调（TextService 的生命周期线程）。
// 用 thread_local 保证「用过就初始化」，析构时不 CoUninitialize
// （DLL 卸载时线程可能已死，强行 uninit 反而危险）。
struct ComInit {
    bool ok = false;
    ComInit() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ok = SUCCEEDED(hr);
        // hr == RPC_E_CHANGED_MODE 也算「COM 已在这个线程初始化过」，
        // 那就继续用（调 UIA 没问题）—— 不当成失败。
        if (hr == RPC_E_CHANGED_MODE) ok = true;
    }
};

std::mutex g_uia_mutex;   // UIA 调用串行化（多线程同时读会踩）

}  // namespace

HostContext::HostContext() = default;
HostContext::~HostContext() { release_all(); }

void HostContext::release_all() {
    if (el_) { static_cast<IUIAutomationElement *>(el_)->Release(); el_ = nullptr; }
    if (uia_) { static_cast<IUIAutomation *>(uia_)->Release(); uia_ = nullptr; }
    inited_ = false;
}

void HostContext::ensure_init() {
    if (inited_) return;
    inited_ = true;
    thread_local ComInit com;
    if (!com.ok) return;
    IUIAutomation * uia = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IUIAutomation, reinterpret_cast<void **>(&uia))) && uia) {
        uia_ = uia;
    }
}

std::string HostContext::read() {
    last_ok_ = false;
    std::lock_guard<std::mutex> lk(g_uia_mutex);

    ensure_init();
    if (!uia_) {
        diag_ = "no_uia";   // CoCreateInstance(CUIAutomation) 失败
        return {};
    }

    IUIAutomation * uia = static_cast<IUIAutomation *>(uia_);

    // 每次重新取焦点元素 —— 焦点随时会变（用户点了别的窗口）。
    // 缓存焦点元素反而会读到旧位置的上文。
    IUIAutomationElement * el = nullptr;
    const HRESULT hr_focus = uia->GetFocusedElement(&el);
    if (FAILED(hr_focus) || !el) {
        diag_ = "no_focus";
        return {};
    }

    // 隐私：密码框一律不读
    {
        BOOL is_pw = FALSE;
        if (SUCCEEDED(el->get_CurrentIsPassword(&is_pw)) && is_pw) {
            el->Release();
            diag_ = "is_password";
            return {};
        }
    }

    std::string out;
    IUIAutomationTextPattern * tp = nullptr;
    if (FAILED(el->GetCurrentPattern(UIA_TextPatternId, reinterpret_cast<IUnknown **>(&tp))) ||
        !tp) {
        // 焦点元素没有 TextPattern（不是可编辑文本框，或应用没实现 UIA 文本接口）
        el->Release();
        diag_ = "no_textpattern";
        return {};
    }
    {
        IUIAutomationTextRangeArray * sel = nullptr;
        if (SUCCEEDED(tp->GetSelection(&sel)) && sel) {
            int nsel = 0;
            sel->get_Length(&nsel);
            IUIAutomationTextRange * s0 = nullptr;
            if (nsel > 0) sel->GetElement(0, &s0);
            sel->Release();
            if (s0) {
                IUIAutomationTextRange * r = nullptr;
                if (SUCCEEDED(s0->Clone(&r)) && r) {
                    // r = [光标 - 64 字, 光标]
                    int moved = 0;
                    r->MoveEndpointByUnit(TextPatternRangeEndpoint_Start, TextUnit_Character, -64,
                                          &moved);
                    BSTR txt = nullptr;
                    if (SUCCEEDED(r->GetText(-1, &txt)) && txt) {
                        // Chromium 系的 TextPattern 覆盖整个网页文档，往前 64 字可能
                        // 越出输入框读到按钮/标签文字（UIA 用 U+FFFC 标子元素边界）。
                        // 只留最后一个 U+FFFC 之后的连续正文。
                        const UINT n = SysStringLen(txt);
                        UINT cut = 0;
                        for (UINT i = n; i > 0; --i) {
                            if (txt[i - 1] == 0xFFFC) { cut = i; break; }
                        }
                        BSTR tail = nullptr;
                        if (cut > 0) tail = SysAllocStringLen(txt + cut, n - cut);
                        SysFreeString(txt);
                        txt = tail;
                        if (txt) {
                            if (bstr_to_utf8(txt, out) && !out.empty()) last_ok_ = true;
                            SysFreeString(txt);
                        }
                    }
                    r->Release();
                }
                s0->Release();
            }
        }
        tp->Release();
    }
    el->Release();
    diag_ = out.empty() ? "empty_text" : "ok";
    return out;
}

}  // namespace mo::ai
