// COM entry points of sharpcam.dll. The same DLL is the Media Foundation source FrameServer loads (Windows 11) and the
// DirectShow filter applications load (Windows 10), next to the sharpcam_* C ABI.
#include <string>

#include "com_base.h"
#include <olectl.h>  // SELFREG_E_CLASS
#include "dshow_filter.h"
#include "error.h"
#include "mf_source.h"
#include "uuid.h"
#include "win_ids.h"
#include "win_platform.h"

namespace {

// GUID -> canonical lower case text (the form the Devices registry records use).
std::string guid_text(const GUID& g) {
    uint8_t b[16] = {static_cast<uint8_t>(g.Data1 >> 24), static_cast<uint8_t>(g.Data1 >> 16), static_cast<uint8_t>(g.Data1 >> 8), static_cast<uint8_t>(g.Data1),
                     static_cast<uint8_t>(g.Data2 >> 8),  static_cast<uint8_t>(g.Data2),       static_cast<uint8_t>(g.Data3 >> 8), static_cast<uint8_t>(g.Data3)};
    for (int i = 0; i < 8; ++i) b[8 + i] = g.Data4[i];
    return sc::format_uuid(b);
}

class Factory final : public sc::win::ComObject<IClassFactory> {
public:
    Factory(const GUID& clsid, bool media_foundation) : clsid_(clsid), mf_(media_foundation) {}

    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        IUnknown* object = mf_ ? sc::create_mf_activator() : sc::create_dshow_filter(clsid_, guid_text(clsid_));
        if (!object) return E_OUTOFMEMORY;
        HRESULT hr = object->QueryInterface(riid, ppv);
        object->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL) override { return S_OK; }

private:
    GUID clsid_;
    bool mf_;
};

}  // namespace

extern "C" {

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(instance);
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    try {
        const bool mf = IsEqualGUID(clsid, sc::win::kClsidMfSource) != 0;
        // Any other CLSID is a DirectShow device and must have been installed by sharpcam_install.
        if (!mf && !sc::device_registered(guid_text(clsid))) return CLASS_E_CLASSNOTAVAILABLE;
        auto* factory = new Factory(clsid, mf);
        HRESULT hr = factory->QueryInterface(riid, ppv);
        factory->Release();
        return hr;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
}

// The library hosts the C ABI as well, so it must stay loaded once an application has it: never unload on request.
STDAPI DllCanUnloadNow() { return S_FALSE; }

STDAPI DllRegisterServer() {
    try {
        return sc::com_register_self() == SHARPCAM_OK ? S_OK : SELFREG_E_CLASS;
    } catch (...) {
        return SELFREG_E_CLASS;
    }
}

STDAPI DllUnregisterServer() {
    try {
        return sc::com_unregister_self() == SHARPCAM_OK ? S_OK : SELFREG_E_CLASS;
    } catch (...) {
        return SELFREG_E_CLASS;
    }
}

}  // extern "C"
