// Tiny COM helper: ComObject<I1, I2, ...> implements IUnknown for any set of interfaces. No ATL / WRL, no CRT extras.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>

#include <atomic>
#include <tuple>

namespace sc::win {

inline std::atomic<long> g_live_objects{0};

template <class... Is>
class ComObject : public Is... {
    using First = std::tuple_element_t<0, std::tuple<Is...>>;

public:
    ComObject() { g_live_objects.fetch_add(1); }
    virtual ~ComObject() { g_live_objects.fetch_sub(1); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, __uuidof(IUnknown))) {
            *ppv = static_cast<IUnknown*>(static_cast<First*>(this));
        } else {
            ((IsEqualIID(riid, __uuidof(Is)) ? (*ppv = static_cast<Is*>(this), true) : false) || ...);
            if (!*ppv && !query_extra(riid, ppv)) return E_NOINTERFACE;
        }
        if (!*ppv) return E_NOINTERFACE;
        static_cast<IUnknown*>(static_cast<First*>(this))->AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(ref_.fetch_add(1) + 1); }
    STDMETHODIMP_(ULONG) Release() override {
        long r = ref_.fetch_sub(1) - 1;
        if (r == 0) delete this;
        return static_cast<ULONG>(r);
    }

protected:
    // Hook for interfaces the object answers to that are bases of the listed ones (IMFMediaSource under IMFMediaSourceEx...).
    virtual bool query_extra(REFIID, void**) { return false; }

private:
    std::atomic<long> ref_{1};
};

}  // namespace sc::win
