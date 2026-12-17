#include "tsf/display_attribute.h"

#include <new>

#include "tsf/dll_main.h"

namespace mo::tsf {

// {B7D3C4F1-6A2E-4B8D-9C5F-1E7A3B2D4C90}
const GUID c_guidDisplayAttributeInput = {
    0xb7d3c4f1, 0x6a2e, 0x4b8d, {0x9c, 0x5f, 0x1e, 0x7a, 0x3b, 0x2d, 0x4c, 0x90}};

namespace {

// 样式：只改「看起来是输入中」这件事，颜色不碰。
//   TF_CT_NONE  不指定颜色 → 用应用默认色，深色主题也不会翻车
//   TF_LS_DOT   点线下划线，和系统自带输入法一致
//   TF_ATTR_INPUT  标记这是「未确定的输入」，部分应用会据此做特殊处理
const TF_DISPLAYATTRIBUTE kAttrInput = {
    {TF_CT_NONE, 0},  // crText
    {TF_CT_NONE, 0},  // crBk
    TF_LS_DOT,        // lsStyle
    FALSE,            // fBoldLine
    {TF_CT_NONE, 0},  // crLine
    TF_ATTR_INPUT,    // bAttr
};

const wchar_t kDesc[] = L"语脉：正在输入的拼音";

}  // namespace

// ------------------------------------------------------------ DisplayAttributeInfo

DisplayAttributeInfo::DisplayAttributeInfo() {
    // 让 DLL 在属性对象存活期间不被卸载
    DllAddRef();
    attr_ = kAttrInput;
}

DisplayAttributeInfo::~DisplayAttributeInfo() { DllRelease(); }

STDMETHODIMP DisplayAttributeInfo::QueryInterface(REFIID riid, void ** ppvObj) {
    if (!ppvObj) return E_INVALIDARG;
    *ppvObj = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfDisplayAttributeInfo)) {
        *ppvObj = static_cast<ITfDisplayAttributeInfo *>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) DisplayAttributeInfo::AddRef() { return ++ref_; }

STDMETHODIMP_(ULONG) DisplayAttributeInfo::Release() {
    if (--ref_ == 0) {
        delete this;
        return 0;
    }
    return ref_;
}

STDMETHODIMP DisplayAttributeInfo::GetGUID(GUID * pguid) {
    if (!pguid) return E_INVALIDARG;
    *pguid = c_guidDisplayAttributeInput;
    return S_OK;
}

STDMETHODIMP DisplayAttributeInfo::GetDescription(BSTR * pbstrDesc) {
    if (!pbstrDesc) return E_INVALIDARG;
    *pbstrDesc = SysAllocString(kDesc);
    return *pbstrDesc ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP DisplayAttributeInfo::GetAttributeInfo(TF_DISPLAYATTRIBUTE * pda) {
    if (!pda) return E_INVALIDARG;
    *pda = attr_;
    return S_OK;
}

// 只读属性：样式写死在代码里，不让系统改
STDMETHODIMP DisplayAttributeInfo::SetAttributeInfo(const TF_DISPLAYATTRIBUTE * /*pda*/) {
    return E_NOTIMPL;
}

STDMETHODIMP DisplayAttributeInfo::Reset() { return E_NOTIMPL; }

// ------------------------------------------------------- DisplayAttributeEnumerator

DisplayAttributeEnumerator::DisplayAttributeEnumerator() { DllAddRef(); }
DisplayAttributeEnumerator::~DisplayAttributeEnumerator() { DllRelease(); }

STDMETHODIMP DisplayAttributeEnumerator::QueryInterface(REFIID riid, void ** ppvObj) {
    if (!ppvObj) return E_INVALIDARG;
    *ppvObj = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IEnumTfDisplayAttributeInfo)) {
        *ppvObj = static_cast<IEnumTfDisplayAttributeInfo *>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) DisplayAttributeEnumerator::AddRef() { return ++ref_; }

STDMETHODIMP_(ULONG) DisplayAttributeEnumerator::Release() {
    if (--ref_ == 0) {
        delete this;
        return 0;
    }
    return ref_;
}

STDMETHODIMP DisplayAttributeEnumerator::Clone(IEnumTfDisplayAttributeInfo ** ppEnum) {
    if (!ppEnum) return E_INVALIDARG;
    *ppEnum = nullptr;
    auto * c = new (std::nothrow) DisplayAttributeEnumerator();
    if (!c) return E_OUTOFMEMORY;
    c->index_ = index_;   // 克隆要保留当前位置
    *ppEnum = c;
    return S_OK;
}

STDMETHODIMP DisplayAttributeEnumerator::Next(ULONG ulCount, ITfDisplayAttributeInfo ** rgInfo,
                                            ULONG * pcFetched) {
    if (!rgInfo) return E_INVALIDARG;
    if (pcFetched) *pcFetched = 0;
    if (ulCount == 0) return S_OK;

    // 只有一个元素：index_ 已经是 1 就说明吐完了
    if (index_ >= 1) return S_FALSE;

    auto * info = new (std::nothrow) DisplayAttributeInfo();
    if (!info) return E_OUTOFMEMORY;
    rgInfo[0] = info;
    if (pcFetched) *pcFetched = 1;
    index_ = 1;
    return S_OK;
}

STDMETHODIMP DisplayAttributeEnumerator::Reset() {
    index_ = 0;
    return S_OK;
}

STDMETHODIMP DisplayAttributeEnumerator::Skip(ULONG ulCount) {
    // 越过末尾：把游标推到底并报 S_FALSE，这是枚举器的标准语义
    if (ulCount + index_ > 1 || ulCount + index_ < index_) {
        index_ = 1;
        return S_FALSE;
    }
    index_ += ulCount;
    return index_ >= 1 ? S_FALSE : S_OK;
}

}  // namespace mo::tsf
