#include "tsf/dll_main.h"

#include <olectl.h>

#include <atomic>
#include <new>

#include "tsf/text_service.h"

namespace mo::tsf {

namespace {

std::atomic<long> g_refs{0};
HINSTANCE g_inst = nullptr;
const Profile kProfile{};

// COM 类工厂：每个 CLSID 一个
class ClassFactory : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void ** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory *>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { DllAddRef(); return 2; }
    STDMETHODIMP_(ULONG) Release() override { DllRelease(); return 1; }

    STDMETHODIMP CreateInstance(IUnknown * outer, REFIID riid, void ** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        TextService * svc = new (std::nothrow) TextService();
        if (!svc) return E_OUTOFMEMORY;
        const HRESULT hr = svc->QueryInterface(riid, ppv);
        svc->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        if (lock) DllAddRef(); else DllRelease();
        return S_OK;
    }
};

ClassFactory g_factory;

}  // namespace

void DllAddRef() { g_refs.fetch_add(1); }
void DllRelease() { g_refs.fetch_sub(1); }
HINSTANCE DllInstance() { return g_inst; }
void SetDllInstance(HINSTANCE inst) { g_inst = inst; }

HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, void ** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    CLSID want{};
    CLSIDFromString(kProfile.clsid, &want);
    if (!IsEqualCLSID(rclsid, want)) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(riid, ppv);
}

HRESULT STDAPICALLTYPE DllCanUnloadNow() { return g_refs.load() <= 0 ? S_OK : S_FALSE; }

HRESULT STDAPICALLTYPE DllRegisterServer() {
    if (!register_server(g_inst, kProfile)) return E_FAIL;
    if (!register_profile(kProfile)) return E_FAIL;
    return S_OK;
}

HRESULT STDAPICALLTYPE DllUnregisterServer() {
    unregister_profile(kProfile);
    unregister_server(kProfile);
    return S_OK;
}

// 导出函数由 src/tsf/mo_ime.def 声明，这里只实现 DllMain。
// DllMain 不需要导出（进程加载时由 PE 加载器直接调用入口点）。

}  // namespace mo::tsf

// DllMain 里只做最小的事。窗口类注册挪到 CandidateWindow::ensure_window 懒做——
// DllMain 里调 RegisterClassExW 会加载 user32 资源，在加载器锁下有风险。
extern "C" BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID /*reserved*/) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            mo::tsf::SetDllInstance(inst);
            DisableThreadLibraryCalls(inst);
            break;
        case DLL_PROCESS_DETACH:
            break;
    }
    return TRUE;
}
