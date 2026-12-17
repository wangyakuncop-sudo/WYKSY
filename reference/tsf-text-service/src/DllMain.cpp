#include "SpeechTsf.h"

#include <new>
#include <stdio.h>
#include <string.h>

HINSTANCE g_wiInstance = nullptr;

namespace {

LONG g_objectCount = 0;
LONG g_lockCount   = 0;

class CClassFactory final : public IClassFactory
{
public:
    CClassFactory() : _ref(1) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_INVALIDARG;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)::InterlockedIncrement(&_ref); }

    STDMETHODIMP_(ULONG) Release() override
    {
        const ULONG n = (ULONG)::InterlockedDecrement(&_ref);
        if (n == 0) delete this;
        return n;
    }

    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
    {
        if (ppv) *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;

        IUnknown* instance = WICreateSpeechTsf();
        if (!instance) return E_OUTOFMEMORY;

        ::InterlockedIncrement(&g_objectCount);
        const HRESULT hr = instance->QueryInterface(riid, ppv);
        instance->Release();
        if (FAILED(hr)) ::InterlockedDecrement(&g_objectCount);
        return hr;
    }

    STDMETHODIMP LockServer(BOOL lock) override
    {
        if (lock) ::InterlockedIncrement(&g_lockCount);
        else      ::InterlockedDecrement(&g_lockCount);
        return S_OK;
    }

private:
    ~CClassFactory() {}

    LONG _ref;
};

HRESULT WriteStringKey(HKEY root, const wchar_t* subKey, const wchar_t* name, const wchar_t* value)
{
    HKEY key = nullptr;
    if (::RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return E_FAIL;

    const DWORD bytes = (DWORD)((wcslen(value) + 1) * sizeof(wchar_t));
    const LONG  rc = ::RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)value, bytes);
    ::RegCloseKey(key);
    return rc == ERROR_SUCCESS ? S_OK : E_FAIL;
}

void DeleteTree(HKEY root, const wchar_t* subKey)
{
    HKEY key = nullptr;
    if (::RegOpenKeyExW(root, subKey, 0, KEY_READ | KEY_WRITE, &key) != ERROR_SUCCESS) return;
    ::RegDeleteTreeW(key, nullptr);
    ::RegCloseKey(key);
    ::RegDeleteKeyW(root, subKey);
}

} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_wiInstance = module;
        ::DisableThreadLibraryCalls(module);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv)
{
    if (ppv) *ppv = nullptr;
    if (!::IsEqualCLSID(rclsid, CLSID_WISpeechTsf)) return CLASS_E_CLASSNOTAVAILABLE;

    CClassFactory* factory = new (std::nothrow) CClassFactory();
    if (!factory) return E_OUTOFMEMORY;

    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllCanUnloadNow()
{
    return (g_objectCount == 0 && g_lockCount == 0) ? S_OK : S_FALSE;
}

STDAPI DllRegisterServer()
{
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    wchar_t path[MAX_PATH] = { 0 };
    if (!::GetModuleFileNameW(g_wiInstance, path, MAX_PATH)) return E_FAIL;

    wchar_t clsidKey[128] = { 0 };
    swprintf_s(clsidKey, L"SOFTWARE\\Classes\\CLSID\\{%08lX-%04hX-%04hX-%02X%02X-%02X%02X%02X%02X%02X%02X}",
               CLSID_WISpeechTsf.Data1, CLSID_WISpeechTsf.Data2,
               CLSID_WISpeechTsf.Data3,
               CLSID_WISpeechTsf.Data4[0], CLSID_WISpeechTsf.Data4[1],
               CLSID_WISpeechTsf.Data4[2], CLSID_WISpeechTsf.Data4[3],
               CLSID_WISpeechTsf.Data4[4], CLSID_WISpeechTsf.Data4[5],
               CLSID_WISpeechTsf.Data4[6], CLSID_WISpeechTsf.Data4[7]);

    HRESULT hr = WriteStringKey(HKEY_LOCAL_MACHINE, clsidKey, nullptr, kWISpeechName);

    wchar_t inprocKey[192] = { 0 };
    swprintf_s(inprocKey, L"%s\\InprocServer32", clsidKey);
    if (SUCCEEDED(hr)) hr = WriteStringKey(HKEY_LOCAL_MACHINE, inprocKey, nullptr, path);
    if (SUCCEEDED(hr)) hr = WriteStringKey(HKEY_LOCAL_MACHINE, inprocKey, L"ThreadingModel", L"Apartment");

    // TSF 侧注册：TIP 键 + 语言 profile + 让它在输入法列表里可见
    ITfInputProcessorProfiles* profiles = nullptr;
    if (SUCCEEDED(::CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_ITfInputProcessorProfiles, (void**)&profiles)) && profiles)
    {
        profiles->Register(CLSID_WISpeechTsf);
        profiles->AddLanguageProfile(CLSID_WISpeechTsf, WISpeechLangId, GUID_WISpeechProfile,
                                     kWISpeechName, (ULONG)wcslen(kWISpeechName), nullptr, 0, 0);
        profiles->EnableLanguageProfile(CLSID_WISpeechTsf, WISpeechLangId, GUID_WISpeechProfile, TRUE);
        profiles->Release();
    } else {
        if (SUCCEEDED(hr)) hr = E_FAIL;
    }

    ::CoUninitialize();
    return hr;
}

STDAPI DllUnregisterServer()
{
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    ITfInputProcessorProfiles* profiles = nullptr;
    if (SUCCEEDED(::CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_ITfInputProcessorProfiles, (void**)&profiles)) && profiles)
    {
        profiles->EnableLanguageProfile(CLSID_WISpeechTsf, WISpeechLangId, GUID_WISpeechProfile, FALSE);
        profiles->RemoveLanguageProfile(CLSID_WISpeechTsf, WISpeechLangId, GUID_WISpeechProfile);
        profiles->Unregister(CLSID_WISpeechTsf);
        profiles->Release();
    }

    wchar_t clsidKey[128] = { 0 };
    swprintf_s(clsidKey, L"SOFTWARE\\Classes\\CLSID\\{%08lX-%04hX-%04hX-%02X%02X-%02X%02X%02X%02X%02X%02X}",
               CLSID_WISpeechTsf.Data1, CLSID_WISpeechTsf.Data2,
               CLSID_WISpeechTsf.Data3,
               CLSID_WISpeechTsf.Data4[0], CLSID_WISpeechTsf.Data4[1],
               CLSID_WISpeechTsf.Data4[2], CLSID_WISpeechTsf.Data4[3],
               CLSID_WISpeechTsf.Data4[4], CLSID_WISpeechTsf.Data4[5],
               CLSID_WISpeechTsf.Data4[6], CLSID_WISpeechTsf.Data4[7]);
    DeleteTree(HKEY_LOCAL_MACHINE, clsidKey);

    ::CoUninitialize();
    return S_OK;
}
