// 组合串的显示属性（ITfDisplayAttributeProvider）。
//
// TSF 里「正在输入的文本」要在应用窗口里显示出来，得给那段 range 挂一个
// 显示属性，系统才知道怎么画（下划线/颜色）。不挂也能显示，但看起来和
// 已提交的文本一模一样，用户分不清哪段还在输入中。
//
// 分三层，这是 TSF 的固定套路：
//   ITfDisplayAttributeProvider  入口，TSF 通过它取枚举器/取单个信息
//   IEnumTfDisplayAttributeInfo  枚举「本输入法定义了哪些属性」
//   ITfDisplayAttributeInfo      描述单个属性长什么样（GUID + 样式）
//
// 真正挂到 range 上靠的是 GUID_PROP_ATTRIBUTE 属性，值是 TfGuidAtom ——
// 由 ITfCategoryMgr::RegisterGUID(本文件的 GUID) 换出来，见
// TextService::init_display_attribute_atom()。
#pragma once

#include <windows.h>
#include <msctf.h>

namespace mo::tsf {

// 本输入法「输入中文本」的属性标识。必须全局唯一，注册后系统按 atom 引用。
extern const GUID c_guidDisplayAttributeInput;

// 单个属性的描述。样式取「点线下划线 + TF_ATTR_INPUT」：
// 颜色全填 TF_CT_NONE，交给应用自己的默认前景/背景色，
// 这样深色浅色主题下都不会出现黑底黑字。
class DisplayAttributeInfo : public ITfDisplayAttributeInfo {
public:
    DisplayAttributeInfo();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void ** ppvObj) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // ITfDisplayAttributeInfo
    STDMETHODIMP GetGUID(GUID * pguid) override;
    STDMETHODIMP GetDescription(BSTR * pbstrDesc) override;
    STDMETHODIMP GetAttributeInfo(TF_DISPLAYATTRIBUTE * pda) override;
    STDMETHODIMP SetAttributeInfo(const TF_DISPLAYATTRIBUTE * pda) override;
    STDMETHODIMP Reset() override;

private:
    ~DisplayAttributeInfo();

    LONG ref_ = 1;
    TF_DISPLAYATTRIBUTE attr_{};
};

// 枚举器：本输入法只定义一个属性，所以 Next 最多吐一个。
class DisplayAttributeEnumerator : public IEnumTfDisplayAttributeInfo {
public:
    DisplayAttributeEnumerator();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void ** ppvObj) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // IEnumTfDisplayAttributeInfo
    STDMETHODIMP Clone(IEnumTfDisplayAttributeInfo ** ppEnum) override;
    STDMETHODIMP Next(ULONG ulCount, ITfDisplayAttributeInfo ** rgInfo, ULONG * pcFetched) override;
    STDMETHODIMP Reset() override;
    STDMETHODIMP Skip(ULONG ulCount) override;

private:
    ~DisplayAttributeEnumerator();

    LONG ref_ = 1;
    ULONG index_ = 0;   // 0 = 还没吐过
};

}  // namespace mo::tsf
