// UIA 探针：诊断「为什么 HostContext 读不到文字」。
//
// 在任意窗口上跑一遍 UIA 读链的每一步，打印 HRESULT 和中间结果。
// 不动输入法、不注册，纯诊断工具。
#include <windows.h>
#include <UIAutomation.h>
#include <UIAutomationClient.h>
#include <UIAutomationCore.h>
#include <cstdio>
#include <string>
#pragma comment(lib, "UIAutomationCore.lib")
#pragma comment(lib, "ole32.lib")

static void hr(const char * tag, HRESULT h) {
    std::printf("  %-28s hr=0x%08lX %s\n", tag, (unsigned long)h, SUCCEEDED(h) ? "OK" : "FAIL");
}

int main() {
    HRESULT c = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::printf("CoInitializeEx: 0x%08lX\n", (unsigned long)c);

    IUIAutomation * uia = nullptr;
    HRESULT h = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                 IID_IUIAutomation, (void **)&uia);
    hr("CoCreateInstance(CUIAutomation)", h);
    if (!uia) return 1;

    IUIAutomationElement * el = nullptr;
    h = uia->GetFocusedElement(&el);
    hr("GetFocusedElement", h);
    if (!el) { uia->Release(); return 1; }

    BSTR name = nullptr;
    el->get_CurrentName(&name);
    BSTR cls = nullptr;
    el->get_CurrentClassName(&cls);
    BSTR aid = nullptr;
    el->get_CurrentAutomationId(&aid);
    std::wprintf(L"  focused: name='%s' class='%s' aid='%s'\n",
                 name ? name : L"", cls ? cls : L"", aid ? aid : L"");
    if (name) SysFreeString(name);
    if (cls) SysFreeString(cls);
    if (aid) SysFreeString(aid);

    BOOL is_pw = FALSE;
    h = el->get_CurrentIsPassword(&is_pw);
    hr("get_CurrentIsPassword", h);
    std::printf("    is_password=%d\n", (int)is_pw);

    // 有没有 TextPattern
    IUIAutomationTextPattern * tp = nullptr;
    h = el->GetCurrentPattern(UIA_TextPatternId, (IUnknown **)&tp);
    hr("GetCurrentPattern(TextPattern)", h);
    if (!tp) { std::printf("  -> 无 TextPattern（焦点元素不是可编辑文本控件）\n"); el->Release(); uia->Release(); return 0; }

    IUIAutomationTextRangeArray * sel = nullptr;
    h = tp->GetSelection(&sel);
    hr("GetSelection", h);
    if (!sel) { tp->Release(); el->Release(); uia->Release(); return 0; }
    int nsel = 0;
    sel->get_Length(&nsel);
    std::printf("    nsel=%d\n", nsel);

    IUIAutomationTextRange * s0 = nullptr;
    if (nsel > 0) {
        h = sel->GetElement(0, &s0);
        hr("sel->GetElement(0)", h);
    }
    if (s0) {
        IUIAutomationTextRange * r = nullptr;
        h = s0->Clone(&r);
        hr("s0->Clone", h);
        if (r) {
            int moved = 0;
            h = r->MoveEndpointByUnit(TextPatternRangeEndpoint_Start, TextUnit_Character, -64, &moved);
            hr("MoveEndpointByUnit(-64)", h);
            std::printf("    moved=%d\n", moved);
            BSTR txt = nullptr;
            h = r->GetText(-1, &txt);
            hr("GetText", h);
            if (txt) {
                const UINT n = SysStringLen(txt);
                std::printf("    text_len=%u\n", n);
                std::wprintf(L"    text='%.120s'\n", txt);
                SysFreeString(txt);
            }
            r->Release();
        }
        s0->Release();
    }
    sel->Release();
    tp->Release();
    el->Release();
    uia->Release();
    return 0;
}
