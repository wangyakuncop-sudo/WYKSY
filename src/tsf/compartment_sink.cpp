#include "tsf/compartment_sink.h"

namespace mo::tsf {

CompartmentEventSink::CompartmentEventSink(Callback cb) : cb_(std::move(cb)) {}

CompartmentEventSink::~CompartmentEventSink() { unadvise(); }

HRESULT CompartmentEventSink::advise(IUnknown * owner, REFGUID guid) {
    if (!owner) return E_INVALIDARG;

    ITfCompartmentMgr * cm = nullptr;
    HRESULT hr = owner->QueryInterface(IID_ITfCompartmentMgr, reinterpret_cast<void **>(&cm));
    if (FAILED(hr) || !cm) return hr;

    // 两步：先拿到具体那个 compartment，再从它身上取 ITfSource ——
    // ITfCompartmentMgr 本身不提供 AdviseSink，源在 compartment 上。
    hr = cm->GetCompartment(guid, &compartment_);
    cm->Release();
    if (FAILED(hr) || !compartment_) return hr;

    ITfSource * src = nullptr;
    hr = compartment_->QueryInterface(IID_ITfSource, reinterpret_cast<void **>(&src));
    if (FAILED(hr) || !src) {
        compartment_->Release();
        compartment_ = nullptr;
        return hr;
    }
    hr = src->AdviseSink(IID_ITfCompartmentEventSink, static_cast<ITfCompartmentEventSink *>(this),
                         &cookie_);
    src->Release();
    if (FAILED(hr)) {
        compartment_->Release();
        compartment_ = nullptr;
        cookie_ = TF_INVALID_COOKIE;
    }
    return hr;
}

void CompartmentEventSink::unadvise() {
    if (!compartment_) return;
    if (cookie_ != TF_INVALID_COOKIE) {
        ITfSource * src = nullptr;
        if (SUCCEEDED(compartment_->QueryInterface(IID_ITfSource, reinterpret_cast<void **>(&src))) &&
            src) {
            src->UnadviseSink(cookie_);
            src->Release();
        }
        cookie_ = TF_INVALID_COOKIE;
    }
    compartment_->Release();
    compartment_ = nullptr;
}

STDMETHODIMP CompartmentEventSink::QueryInterface(REFIID riid, void ** ppvObj) {
    if (!ppvObj) return E_INVALIDARG;
    *ppvObj = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfCompartmentEventSink)) {
        *ppvObj = static_cast<ITfCompartmentEventSink *>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) CompartmentEventSink::AddRef() { return ++ref_; }

STDMETHODIMP_(ULONG) CompartmentEventSink::Release() {
    if (--ref_ == 0) {
        delete this;
        return 0;
    }
    return ref_;
}

STDMETHODIMP CompartmentEventSink::OnChange(REFGUID rguid) {
    if (cb_) cb_(rguid);
    return S_OK;
}

}  // namespace mo::tsf
