// 语言栏按钮：ITfLangBarItemButton，显示「英」「拼」并响应点击。
//
// TSF 里输入法可以在语言栏常驻一个按钮，显示当前中英状态，点一下就切换。
// 微软拼音靠的就是这个。没有它，用户只能靠 Shift 快捷键，看不到当前状态。
//
// 实现要点：
//   1. 继承 ITfLangBarItemButton，提供 GetInfo / GetStatus / OnClick 等
//   2. 挂到 ITfLangBarItemMgr 上（从 ITfThreadMgr 拿）
//   3. 图标用文字直接画进 HBITMAP，不依赖外部资源文件
//
// 一个类单独成文件，是因为它跟 TextService 的生命周期不同：语言栏按钮
// 从输入法激活时创建，停用时销毁，但要独立响应点击。
#pragma once

#include <windows.h>
#include <msctf.h>
#include <ctfutb.h>

#include <string>
#include <functional>

namespace mo::tsf {

class LangBarButton : public ITfLangBarItemButton {
public:
    LangBarButton();
    ~LangBarButton();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void ** ppvObj) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // ITfLangBarItem
    STDMETHODIMP GetInfo(TF_LANGBARITEMINFO * pInfo) override;
    STDMETHODIMP GetStatus(DWORD * pdwStatus) override;
    STDMETHODIMP Show(BOOL fShow) override;
    STDMETHODIMP GetTooltipString(BSTR * pbstrToolTip) override;

    // ITfLangBarItemButton
    STDMETHODIMP OnClick(TfLBIClick click, POINT pt, const RECT * prcArea) override;
    STDMETHODIMP InitMenu(ITfMenu * pMenu) override;
    STDMETHODIMP OnMenuSelect(UINT wID) override;
    STDMETHODIMP GetIcon(HICON * phIcon) override;
    STDMETHODIMP GetText(BSTR * pbstrText) override;

    // 挂到语言栏
    HRESULT advise(ITfLangBarItemMgr * mgr, const GUID & guid);
    void unadvise();
    void set_manager(ITfLangBarItemMgr * mgr) { manager_ = mgr; }

    // 状态：TRUE = 中文，FALSE = 英文
    void set_chinese(bool chinese);
    bool is_chinese() const { return chinese_; }

    // 点击回调（由 TextService 注入）。
    //
    // 按钮自己有个 chinese_ 标志，但真实的中英状态在 TextService::ascii_mode_ 里。
    // 只改自己那一个 = 显示切了、输入法没切 —— 两处状态分叉。
    // 所以点击时要通知 TextService 去 toggle，并把新状态同步回来。
    void set_on_click(std::function<void(bool chinese)> cb);
    void set_toggle(bool (*fn)(bool));
    using click_fn = std::function<void(bool chinese_wanted)>;

private:
    LONG ref_ = 1;
    ITfLangBarItemMgr * manager_ = nullptr;
    DWORD cookie_ = 0;
    bool chinese_ = true;
    bool visible_ = true;
    std::function<void(bool)> on_click_;   // 点击后通知外面

    // 文字图标：运行时生成，不依赖资源文件
    HICON icon_ = nullptr;
    HICON make_icon(const wchar_t * text);
    void refresh_icon();
};

}  // namespace mo::tsf