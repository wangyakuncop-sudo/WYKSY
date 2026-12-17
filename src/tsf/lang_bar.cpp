#include "tsf/lang_bar.h"

#include <olectl.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

namespace mo::tsf {

namespace {

// 语言栏按钮的 GUID。必须全局唯一，注册后用同一个值引用。
const GUID kLangBarButtonGuid = {
    0xa1b2c3d4, 0x5e6f, 0x4a7b, {0x8c, 0x9d, 0x0e, 0x1f, 0x2a, 0x3b, 0x4c, 0x5d}};

const wchar_t * kBtnChinese = L"中";
const wchar_t * kBtnEnglish = L"英";

}  // namespace

LangBarButton::LangBarButton() = default;

LangBarButton::~LangBarButton() {
    if (icon_) { DestroyIcon(icon_); icon_ = nullptr; }
}

STDMETHODIMP LangBarButton::QueryInterface(REFIID riid, void ** ppvObj) {
    if (!ppvObj) return E_POINTER;
    *ppvObj = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfLangBarItem) ||
        IsEqualIID(riid, IID_ITfLangBarItemButton)) {
        *ppvObj = static_cast<ITfLangBarItemButton *>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) LangBarButton::AddRef() { return ++ref_; }

STDMETHODIMP_(ULONG) LangBarButton::Release() {
    if (--ref_ == 0) {
        delete this;
        return 0;
    }
    return ref_;
}

STDMETHODIMP LangBarButton::GetInfo(TF_LANGBARITEMINFO * pInfo) {
    if (!pInfo) return E_INVALIDARG;
    // 🔴 必须是输入法自己的 CLSID，不是 CLSID_TF_LangBarItemMgr。
    //
    // 参考源（WeaselTSF/LanguageBar.cpp）填的是 c_clsidTextService ——
    // 输入法自己的 CLSID。TSF 靠这个字段知道「这个按钮属于哪个服务」。
    // 填成系统语言栏管理器的 CLSID 是错的：TSF 会把按钮挂到系统管理器上，
    // 而不是我们的 TextService —— 这很可能就是「一开语言栏，按键就不到
    // OnKeyDown」的原因（sink 的归属被搞乱了）。
    {
        CLSID self{};
        if (SUCCEEDED(CLSIDFromString(L"{B4E3A1F2-8C7D-4A5E-9B6C-2D1E3F4A5B6C}", &self)))
            pInfo->clsidService = self;
        else
            pInfo->clsidService = CLSID_TF_LangBarItemMgr;
    }
    pInfo->guidItem = kLangBarButtonGuid;
    // dwStyle 必须带 SHOWNINTRAY，否则按钮在语言栏里不显示。
    pInfo->dwStyle = TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY;
    pInfo->ulSort = 1;
    wcscpy_s(pInfo->szDescription, L"中英切换");
    return S_OK;
}

STDMETHODIMP LangBarButton::GetStatus(DWORD * pdwStatus) {
    if (!pdwStatus) return E_INVALIDARG;
    *pdwStatus = 0;
    return S_OK;
}

STDMETHODIMP LangBarButton::Show(BOOL fShow) {
    visible_ = (fShow != FALSE);
    return S_OK;
}

STDMETHODIMP LangBarButton::GetTooltipString(BSTR * pbstrToolTip) {
    if (!pbstrToolTip) return E_INVALIDARG;
    *pbstrToolTip = SysAllocString(chinese_ ? L"中文输入（点击切英文）"
                                            : L"英文输入（点击切中文）");
    return S_OK;
}

STDMETHODIMP LangBarButton::OnClick(TfLBIClick click, POINT pt, const RECT * prcArea) {
    if (click != TF_LBI_CLK_LEFT) return S_OK;
    chinese_ = !chinese_;
    refresh_icon();
    // 通知 TextService 真正切状态 —— 只改自己的标志等于「显示切了、输入法没切」。
    if (on_click_) on_click_(chinese_);
    return S_OK;
}

STDMETHODIMP LangBarButton::InitMenu(ITfMenu * pMenu) {
    return S_OK;
}

STDMETHODIMP LangBarButton::OnMenuSelect(UINT wID) {
    return S_OK;
}

STDMETHODIMP LangBarButton::GetIcon(HICON * phIcon) {
    if (!phIcon) return E_INVALIDARG;
    refresh_icon();
    *phIcon = icon_ ? CopyIcon(icon_) : nullptr;
    return S_OK;
}

STDMETHODIMP LangBarButton::GetText(BSTR * pbstrText) {
    if (!pbstrText) return E_INVALIDARG;
    *pbstrText = SysAllocString(chinese_ ? kBtnChinese : kBtnEnglish);
    return S_OK;
}

void LangBarButton::set_chinese(bool chinese) {
    if (chinese_ == chinese) return;
    chinese_ = chinese;
    refresh_icon();
}

// 画文字图标。16x16 的位图，用「中」「英」直接画上去。
HICON LangBarButton::make_icon(const wchar_t * text) {
    const int size = 16;
    HDC hdc = CreateCompatibleDC(nullptr);
    if (!hdc) return nullptr;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void * bits = nullptr;
    HBITMAP bmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) {
        DeleteDC(hdc);
        return nullptr;
    }

    HBITMAP old_bmp = static_cast<HBITMAP>(SelectObject(hdc, bmp));
    // 填充背景（透明）
    RECT rc{0, 0, size, size};
    HBRUSH bg = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    FillRect(hdc, &rc, bg);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));
    HFONT font = CreateFontW(12, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
    HFONT old_font = static_cast<HFONT>(SelectObject(hdc, font));
    DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    SelectObject(hdc, old_font);
    DeleteObject(font);
    SelectObject(hdc, old_bmp);

    // 从位图生成图标（带 alpha）
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = bmp;
    ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(bmp);
    DeleteObject(mask);
    DeleteDC(hdc);
    return icon;
}

void LangBarButton::refresh_icon() {
    if (icon_) { DestroyIcon(icon_); icon_ = nullptr; }
    icon_ = make_icon(chinese_ ? kBtnChinese : kBtnEnglish);
}

HRESULT LangBarButton::advise(ITfLangBarItemMgr * mgr, const GUID & guid) {
    if (!mgr) return E_INVALIDARG;
    manager_ = mgr;
    manager_->AddRef();
    return S_OK;
}

void LangBarButton::unadvise() {
    if (manager_) { manager_->Release(); manager_ = nullptr; }
}

void LangBarButton::set_on_click(std::function<void(bool)> cb) {
    on_click_ = std::move(cb);
}

void LangBarButton::set_toggle(bool (*fn)(bool)) { (void)fn; }

}  // namespace mo::tsf
