// 输入法状态变化的监听（ITfCompartmentEventSink）。
//
// TSF 把「输入法开/关」「中英文模式」这类状态放在 compartment 里，
// 变化时通知挂在上面的 sink。不监听的话，输入法自己的状态和系统认为的
// 状态会分叉 —— 比如用户在语言栏切了英文，这边还停在中文组合串上。
//
// 用法：
//   sink.advise(thread_mgr, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE);
//   sink.unadvise();
//
// 一个小类单独成文件，是因为可以同时挂多个 compartment，
// 每个 sink 只关心一个 GUID，回调里再按 GUID 分支。
#pragma once

#include <windows.h>
#include <msctf.h>

#include <functional>

namespace mo::tsf {

class CompartmentEventSink : public ITfCompartmentEventSink {
public:
    using Callback = std::function<void(REFGUID)>;

    explicit CompartmentEventSink(Callback cb);
    ~CompartmentEventSink();

    // 挂到 owner（通常是 ITfThreadMgr）的某个 compartment 上。
    // 内部会自己 GetCompartment + QueryInterface(ITfSource) + AdviseSink。
    HRESULT advise(IUnknown * owner, REFGUID guid);
    void unadvise();

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void ** ppvObj) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // ITfCompartmentEventSink
    STDMETHODIMP OnChange(REFGUID rguid) override;

private:
    LONG ref_ = 1;
    Callback cb_;
    ITfCompartment * compartment_ = nullptr;
    DWORD cookie_ = TF_INVALID_COOKIE;
};

}  // namespace mo::tsf
