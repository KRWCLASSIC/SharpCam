// DirectShow source filter, written without the DirectShow base classes (they are not part of the Windows SDK and
// we want a dependency free DLL). One filter object = one SharpCam device (its CLSID is the device id); it has a
// single output pin that offers NV12, YUY2 and RGB32 and pushes the frame it reads from the shared memory transport.
#include "dshow_filter.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "com_base.h"
#include "frame_feeder.h"
#include "pixel.h"
#include "shm.h"
#include "uuid.h"
#include "winutil.h"

#include <amvideo.h>
#include <strmif.h>
#include <vfwmsgs.h>

namespace sc {

namespace {

// Spelled out so the DLL needs no strmiids.lib / uuid.lib.
constexpr GUID kMediaTypeVideo = {0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr GUID kSubtypeNv12 = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr GUID kSubtypeYuy2 = {0x32595559, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr GUID kSubtypeRgb32 = {0xe436eb7e, 0x524f, 0x11ce, {0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
constexpr GUID kFormatVideoInfo = {0x05589f80, 0xc356, 0x11ce, {0xbf, 0x01, 0x00, 0xaa, 0x00, 0x55, 0x59, 0x5a}};
constexpr GUID kPinCategoryCapture = {0xfb6c4281, 0x0353, 0x11d1, {0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba}};
constexpr GUID kPropSetPin = {0x9b00f101, 0x1567, 0x11d1, {0xb3, 0xf1, 0x00, 0xaa, 0x00, 0x37, 0x61, 0xc5}};
constexpr GUID kClsidMemoryAllocator = {0x1e651cc0, 0xb199, 0x11d0, {0x82, 0x12, 0x00, 0xc0, 0x4f, 0xc3, 0x2c, 0x45}};
constexpr DWORD kFourccNv12 = 0x3231564E;
constexpr DWORD kFourccYuy2 = 0x32595559;
constexpr DWORD kAmPropertyPinCategory = 0;
constexpr DWORD kPropSupportGet = 1;

enum class Fmt { Nv12, Yuy2, Rgb32 };

struct Mode {
    Fmt fmt;
    uint32_t w;
    uint32_t h;
};

struct Rate {
    uint32_t num = 30;
    uint32_t den = 1;
    LONGLONG frame_100ns() const { return 10000000LL * den / num; }
};

const GUID& subtype_of(Fmt f) { return f == Fmt::Nv12 ? kSubtypeNv12 : (f == Fmt::Yuy2 ? kSubtypeYuy2 : kSubtypeRgb32); }

uint32_t image_size(const Mode& m) {
    switch (m.fmt) {
        case Fmt::Nv12: return m.w * m.h * 3 / 2;
        case Fmt::Yuy2: return m.w * m.h * 2;
        case Fmt::Rgb32: return m.w * m.h * 4;
    }
    return 0;
}

// Fills an AM_MEDIA_TYPE; pbFormat is allocated with CoTaskMemAlloc (the receiver frees it).
HRESULT make_media_type(const Mode& m, const Rate& r, AM_MEDIA_TYPE* mt) {
    std::memset(mt, 0, sizeof(*mt));
    auto* vih = static_cast<VIDEOINFOHEADER*>(CoTaskMemAlloc(sizeof(VIDEOINFOHEADER)));
    if (!vih) return E_OUTOFMEMORY;
    std::memset(vih, 0, sizeof(*vih));
    const uint32_t size = image_size(m);
    vih->dwBitRate = static_cast<DWORD>(static_cast<uint64_t>(size) * 8 * r.num / r.den);
    vih->AvgTimePerFrame = r.frame_100ns();
    vih->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    vih->bmiHeader.biWidth = static_cast<LONG>(m.w);
    vih->bmiHeader.biHeight = static_cast<LONG>(m.h);
    vih->bmiHeader.biPlanes = 1;
    vih->bmiHeader.biBitCount = m.fmt == Fmt::Nv12 ? 12 : (m.fmt == Fmt::Yuy2 ? 16 : 32);
    vih->bmiHeader.biCompression = m.fmt == Fmt::Nv12 ? kFourccNv12 : (m.fmt == Fmt::Yuy2 ? kFourccYuy2 : BI_RGB);
    vih->bmiHeader.biSizeImage = size;

    mt->majortype = kMediaTypeVideo;
    mt->subtype = subtype_of(m.fmt);
    mt->bFixedSizeSamples = TRUE;
    mt->bTemporalCompression = FALSE;
    mt->lSampleSize = size;
    mt->formattype = kFormatVideoInfo;
    mt->cbFormat = sizeof(VIDEOINFOHEADER);
    mt->pbFormat = reinterpret_cast<BYTE*>(vih);
    return S_OK;
}

void free_media_type(AM_MEDIA_TYPE& mt) {
    if (mt.pbFormat) CoTaskMemFree(mt.pbFormat);
    if (mt.pUnk) mt.pUnk->Release();
    std::memset(&mt, 0, sizeof(mt));
}

// Does `mt` describe exactly one of our modes? top_down is set for RGB32 with a negative height.
bool match_mode(const AM_MEDIA_TYPE* mt, const std::vector<Mode>& modes, Mode* found, bool* top_down) {
    if (!mt || !IsEqualGUID(mt->majortype, kMediaTypeVideo) || !IsEqualGUID(mt->formattype, kFormatVideoInfo)) return false;
    if (!mt->pbFormat || mt->cbFormat < sizeof(VIDEOINFOHEADER)) return false;
    const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(mt->pbFormat);
    const LONG w = vih->bmiHeader.biWidth;
    const LONG h = vih->bmiHeader.biHeight < 0 ? -vih->bmiHeader.biHeight : vih->bmiHeader.biHeight;
    for (const Mode& m : modes) {
        if (!IsEqualGUID(mt->subtype, subtype_of(m.fmt)) || static_cast<LONG>(m.w) != w || static_cast<LONG>(m.h) != h) continue;
        if (found) *found = m;
        if (top_down) *top_down = m.fmt == Fmt::Rgb32 && vih->bmiHeader.biHeight < 0;
        return true;
    }
    return false;
}

class DShowFilter;

// ---- enumerators ----------------------------------------------------------------------------------------------------

class EnumMediaTypes final : public win::ComObject<IEnumMediaTypes> {
public:
    EnumMediaTypes(std::vector<Mode> modes, Rate rate, size_t pos = 0) : modes_(std::move(modes)), rate_(rate), pos_(pos) {}

    STDMETHODIMP Next(ULONG count, AM_MEDIA_TYPE** types, ULONG* fetched) override {
        if (!types) return E_POINTER;
        ULONG got = 0;
        while (got < count && pos_ < modes_.size()) {
            auto* mt = static_cast<AM_MEDIA_TYPE*>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
            if (!mt) break;
            if (FAILED(make_media_type(modes_[pos_], rate_, mt))) {
                CoTaskMemFree(mt);
                break;
            }
            types[got++] = mt;
            ++pos_;
        }
        if (fetched) *fetched = got;
        return got == count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG count) override {
        pos_ += count;
        return pos_ <= modes_.size() ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override {
        pos_ = 0;
        return S_OK;
    }
    STDMETHODIMP Clone(IEnumMediaTypes** out) override {
        if (!out) return E_POINTER;
        *out = new EnumMediaTypes(modes_, rate_, pos_);
        return S_OK;
    }

private:
    std::vector<Mode> modes_;
    Rate rate_;
    size_t pos_;
};

// ---- the output pin -------------------------------------------------------------------------------------------------

// Lifetime: the pin is a member of its filter and shares the filter's reference count.
class DShowPin final : public IPin, public IKsPropertySet, public IAMStreamConfig {
public:
    DShowPin(DShowFilter* filter, std::vector<Mode> modes, Rate rate, FrameFeeder* feeder) : filter_(filter), modes_(std::move(modes)), rate_(rate), feeder_(feeder) {}
    ~DShowPin() { deactivate(); disconnect_locked(); }

    // IUnknown (forwarded to the filter)
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // IPin
    STDMETHODIMP Connect(IPin* receive, const AM_MEDIA_TYPE* mt) override;
    STDMETHODIMP ReceiveConnection(IPin*, const AM_MEDIA_TYPE*) override { return E_UNEXPECTED; }
    STDMETHODIMP Disconnect() override;
    STDMETHODIMP ConnectedTo(IPin** pin) override {
        if (!pin) return E_POINTER;
        std::lock_guard<std::mutex> lock(mutex_);
        *pin = connected_;
        if (!connected_) return VFW_E_NOT_CONNECTED;
        connected_->AddRef();
        return S_OK;
    }
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE* mt) override {
        if (!mt) return E_POINTER;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) return VFW_E_NOT_CONNECTED;
        return make_media_type(active_, rate_, mt);
    }
    STDMETHODIMP QueryPinInfo(PIN_INFO* info) override;
    STDMETHODIMP QueryDirection(PIN_DIRECTION* dir) override {
        if (!dir) return E_POINTER;
        *dir = PINDIR_OUTPUT;
        return S_OK;
    }
    STDMETHODIMP QueryId(LPWSTR* id) override {
        if (!id) return E_POINTER;
        const wchar_t text[] = L"Capture";
        *id = static_cast<LPWSTR>(CoTaskMemAlloc(sizeof(text)));
        if (!*id) return E_OUTOFMEMORY;
        std::memcpy(*id, text, sizeof(text));
        return S_OK;
    }
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE* mt) override { return match_mode(mt, modes_, nullptr, nullptr) ? S_OK : S_FALSE; }
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes** out) override {
        if (!out) return E_POINTER;
        *out = new sc::EnumMediaTypes(ordered_modes(), rate_);
        return S_OK;
    }
    STDMETHODIMP QueryInternalConnections(IPin**, ULONG*) override { return E_NOTIMPL; }
    STDMETHODIMP EndOfStream() override { return E_UNEXPECTED; }
    STDMETHODIMP BeginFlush() override { return E_UNEXPECTED; }
    STDMETHODIMP EndFlush() override { return E_UNEXPECTED; }
    STDMETHODIMP NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override { return E_UNEXPECTED; }

    // IKsPropertySet: only the pin category (PIN_CATEGORY_CAPTURE) so applications treat this as a capture pin.
    STDMETHODIMP Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Get(REFGUID set, DWORD id, LPVOID, DWORD, LPVOID data, DWORD data_len, DWORD* returned) override {
        if (!IsEqualGUID(set, kPropSetPin)) return E_PROP_SET_UNSUPPORTED;
        if (id != kAmPropertyPinCategory) return E_PROP_ID_UNSUPPORTED;
        if (!data && !returned) return E_POINTER;
        if (returned) *returned = sizeof(GUID);
        if (!data) return S_OK;
        if (data_len < sizeof(GUID)) return E_UNEXPECTED;
        *static_cast<GUID*>(data) = kPinCategoryCapture;
        return S_OK;
    }
    STDMETHODIMP QuerySupported(REFGUID set, DWORD id, DWORD* support) override {
        if (!IsEqualGUID(set, kPropSetPin)) return E_PROP_SET_UNSUPPORTED;
        if (id != kAmPropertyPinCategory) return E_PROP_ID_UNSUPPORTED;
        if (support) *support = kPropSupportGet;
        return S_OK;
    }

    // IAMStreamConfig
    STDMETHODIMP SetFormat(AM_MEDIA_TYPE* mt) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (connected_) return VFW_E_ALREADY_CONNECTED;
        if (!mt) {
            preferred_ = modes_[0];
            return S_OK;
        }
        Mode m;
        if (!match_mode(mt, modes_, &m, nullptr)) return VFW_E_INVALIDMEDIATYPE;
        preferred_ = m;
        return S_OK;
    }
    STDMETHODIMP GetFormat(AM_MEDIA_TYPE** out) override {
        if (!out) return E_POINTER;
        auto* mt = static_cast<AM_MEDIA_TYPE*>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
        if (!mt) return E_OUTOFMEMORY;
        std::lock_guard<std::mutex> lock(mutex_);
        HRESULT hr = make_media_type(connected_ ? active_ : preferred_, rate_, mt);
        if (FAILED(hr)) {
            CoTaskMemFree(mt);
            return hr;
        }
        *out = mt;
        return S_OK;
    }
    STDMETHODIMP GetNumberOfCapabilities(int* count, int* size) override {
        if (!count || !size) return E_POINTER;
        *count = static_cast<int>(modes_.size());
        *size = sizeof(VIDEO_STREAM_CONFIG_CAPS);
        return S_OK;
    }
    STDMETHODIMP GetStreamCaps(int index, AM_MEDIA_TYPE** out, BYTE* caps) override {
        if (!out || !caps) return E_POINTER;
        if (index < 0 || static_cast<size_t>(index) >= modes_.size()) return S_FALSE;
        const Mode& m = modes_[static_cast<size_t>(index)];
        auto* mt = static_cast<AM_MEDIA_TYPE*>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
        if (!mt) return E_OUTOFMEMORY;
        HRESULT hr = make_media_type(m, rate_, mt);
        if (FAILED(hr)) {
            CoTaskMemFree(mt);
            return hr;
        }
        auto* c = reinterpret_cast<VIDEO_STREAM_CONFIG_CAPS*>(caps);
        std::memset(c, 0, sizeof(*c));
        c->guid = kFormatVideoInfo;
        c->InputSize = {static_cast<LONG>(m.w), static_cast<LONG>(m.h)};
        c->MinCroppingSize = c->MaxCroppingSize = c->InputSize;
        c->CropGranularityX = 1;
        c->CropGranularityY = 1;
        c->MinOutputSize = c->MaxOutputSize = c->InputSize;
        c->MinFrameInterval = c->MaxFrameInterval = rate_.frame_100ns();
        c->MinBitsPerSecond = c->MaxBitsPerSecond = static_cast<LONG>(static_cast<uint64_t>(image_size(m)) * 8 * rate_.num / rate_.den);
        *out = mt;
        return S_OK;
    }

    // Called by the filter on Pause/Run (start delivering) and Stop (stop delivering).
    HRESULT activate();
    void deactivate();

private:
    struct StopSignal {
        HANDLE event = nullptr;
        explicit StopSignal(HANDLE h) : event(h) {}
        ~StopSignal() {
            if (event) CloseHandle(event);
        }
        StopSignal(const StopSignal&) = delete;
        StopSignal& operator=(const StopSignal&) = delete;
        void signal() const {
            if (event) SetEvent(event);
        }
    };

    struct ThreadLaunch {
        DShowPin* pin = nullptr;
        std::shared_ptr<StopSignal> stop;
    };

    std::vector<Mode> ordered_modes() const {
        std::vector<Mode> out;
        out.push_back(preferred_);
        for (const Mode& m : modes_) {
            if (!(m.fmt == preferred_.fmt && m.w == preferred_.w && m.h == preferred_.h)) out.push_back(m);
        }
        return out;
    }

    HRESULT try_connect(IPin* receive, const Mode& mode, bool top_down);
    void disconnect_locked();
    static DWORD WINAPI thread_main(LPVOID arg);
    void run(const std::shared_ptr<StopSignal>& stop_signal);

    DShowFilter* filter_;
    std::vector<Mode> modes_;
    Rate rate_;
    FrameFeeder* feeder_;

    std::mutex mutex_;
    Mode preferred_{Fmt::Nv12, 0, 0};
    Mode active_{Fmt::Nv12, 0, 0};
    bool rgb_top_down_ = false;
    IPin* connected_ = nullptr;
    IMemInputPin* mem_input_ = nullptr;
    IMemAllocator* allocator_ = nullptr;
    HANDLE thread_ = nullptr;
    std::shared_ptr<StopSignal> stop_signal_;

    friend class DShowFilter;
};

// ---- enumerator for the single pin ------------------------------------------------------------------------------

class EnumPins final : public win::ComObject<IEnumPins> {
public:
    EnumPins(IBaseFilter* filter, IPin* pin, ULONG pos = 0) : filter_(filter), pin_(pin), pos_(pos) { filter_->AddRef(); }
    ~EnumPins() override { filter_->Release(); }

    STDMETHODIMP Next(ULONG count, IPin** pins, ULONG* fetched) override {
        if (!pins) return E_POINTER;
        ULONG got = 0;
        if (count > 0 && pos_ == 0) {
            pins[0] = pin_;
            pin_->AddRef();
            got = 1;
            pos_ = 1;
        }
        if (fetched) *fetched = got;
        return got == count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG count) override {
        pos_ += count;
        return pos_ <= 1 ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override {
        pos_ = 0;
        return S_OK;
    }
    STDMETHODIMP Clone(IEnumPins** out) override {
        if (!out) return E_POINTER;
        *out = new EnumPins(filter_, pin_, pos_);
        return S_OK;
    }

private:
    IBaseFilter* filter_;
    IPin* pin_;
    ULONG pos_;
};

// ---- the filter -----------------------------------------------------------------------------------------------------

class DShowFilter final : public win::ComObject<IBaseFilter, IAMFilterMiscFlags> {
public:
    DShowFilter(const GUID& clsid, const std::string& uuid) : clsid_(clsid), feeder_(user_dir(win::widen(uuid)), win::widen(uuid)) {
        Rate rate;
        uint32_t w = 1280, h = 720;
        uint32_t num = 30, den = 1;
        if (feeder_.producer_defaults(w, h, num, den)) {
            rate.num = num;
            rate.den = den;
        } else {
            w = 1280;
            h = 720;
        }
        w &= ~1u;
        h &= ~1u;

        // The producer's size first, then the usual sizes; every size in NV12, YUY2 and RGB32.
        std::vector<std::pair<uint32_t, uint32_t>> sizes{{w, h}, {1920, 1080}, {1280, 720}, {640, 480}, {640, 360}};
        std::vector<Mode> modes;
        for (size_t i = 0; i < sizes.size(); ++i) {
            bool dup = false;
            for (size_t j = 0; j < i; ++j) dup |= sizes[j] == sizes[i];
            if (dup) continue;
            for (Fmt f : {Fmt::Nv12, Fmt::Yuy2, Fmt::Rgb32}) modes.push_back({f, sizes[i].first, sizes[i].second});
        }
        pin_ = new DShowPin(this, std::move(modes), rate, &feeder_);
        pin_->preferred_ = pin_->modes_[0];
    }
    ~DShowFilter() override {
        pin_->deactivate();
        delete pin_;
        if (IReferenceClock* c = clock_.exchange(nullptr)) c->Release();
    }

    // IPersist
    STDMETHODIMP GetClassID(CLSID* id) override {
        if (!id) return E_POINTER;
        *id = clsid_;
        return S_OK;
    }

    // IMediaFilter
    STDMETHODIMP Stop() override {
        pin_->deactivate();
        state_ = State_Stopped;
        return S_OK;
    }
    STDMETHODIMP Pause() override {
        if (state_ == State_Stopped) {
            HRESULT hr = pin_->activate();
            if (FAILED(hr)) return hr;
        }
        state_ = State_Paused;
        return S_OK;
    }
    STDMETHODIMP Run(REFERENCE_TIME start) override {
        if (state_ == State_Stopped) {
            HRESULT hr = pin_->activate();
            if (FAILED(hr)) return hr;
        }
        start_time_ = start;
        state_ = State_Running;
        return S_OK;
    }
    STDMETHODIMP GetState(DWORD, FILTER_STATE* state) override {
        if (!state) return E_POINTER;
        *state = state_;
        return state_ == State_Paused ? VFW_S_CANT_CUE : S_OK;  // a live source cannot preroll
    }
    STDMETHODIMP SetSyncSource(IReferenceClock* clock) override {
        if (clock) clock->AddRef();
        IReferenceClock* old = clock_.exchange(clock);
        if (old) old->Release();
        return S_OK;
    }
    STDMETHODIMP GetSyncSource(IReferenceClock** clock) override {
        if (!clock) return E_POINTER;
        *clock = clock_;
        if (*clock) (*clock)->AddRef();
        return S_OK;
    }

    // IBaseFilter
    STDMETHODIMP EnumPins(IEnumPins** out) override {
        if (!out) return E_POINTER;
        *out = new sc::EnumPins(this, pin_);
        return S_OK;
    }
    STDMETHODIMP FindPin(LPCWSTR id, IPin** pin) override {
        if (!pin) return E_POINTER;
        if (id && std::wcscmp(id, L"Capture") == 0) {
            *pin = pin_;
            pin_->AddRef();
            return S_OK;
        }
        *pin = nullptr;
        return VFW_E_NOT_FOUND;
    }
    STDMETHODIMP QueryFilterInfo(FILTER_INFO* info) override {
        if (!info) return E_POINTER;
        wcsncpy_s(info->achName, name_.c_str(), _TRUNCATE);
        info->pGraph = graph_;
        if (graph_) graph_->AddRef();
        return S_OK;
    }
    STDMETHODIMP JoinFilterGraph(IFilterGraph* graph, LPCWSTR name) override {
        graph_ = graph;  // no AddRef: the graph owns the filter
        name_ = name ? name : L"";
        return S_OK;
    }
    STDMETHODIMP QueryVendorInfo(LPWSTR*) override { return E_NOTIMPL; }

    // IAMFilterMiscFlags
    STDMETHODIMP_(ULONG) GetMiscFlags() override { return AM_FILTER_MISC_FLAGS_IS_SOURCE; }

    FILTER_STATE state() const { return state_; }
    REFERENCE_TIME start_time() const { return start_time_; }
    IReferenceClock* clock_ref() {  // AddRef'd, may be null
        IReferenceClock* c = clock_;
        if (c) c->AddRef();
        return c;
    }
    IPin* pin_iface() { return static_cast<IPin*>(pin_); }

protected:
    bool query_extra(REFIID riid, void** ppv) override {
        if (IsEqualIID(riid, __uuidof(IPersist))) *ppv = static_cast<IPersist*>(static_cast<IBaseFilter*>(this));
        else if (IsEqualIID(riid, __uuidof(IMediaFilter))) *ppv = static_cast<IMediaFilter*>(static_cast<IBaseFilter*>(this));
        return *ppv != nullptr;
    }

private:
    static std::wstring user_dir(const std::wstring& wuuid) {
        std::wstring sid;
        std::wstring base = shm::device_base_dir(wuuid);
        if (base.empty() || !shm::current_user_sid(sid) || !shm::valid_sid_text(sid)) return L"";
        return base + L"\\" + sid;
    }

    GUID clsid_;
    FrameFeeder feeder_;
    DShowPin* pin_ = nullptr;
    std::atomic<FILTER_STATE> state_{State_Stopped};
    REFERENCE_TIME start_time_ = 0;
    std::atomic<IReferenceClock*> clock_{nullptr};
    IFilterGraph* graph_ = nullptr;
    std::wstring name_ = L"SharpCam";
};

// ---- DShowPin implementation (needs the complete filter type) -----------------------------------------------------------

STDMETHODIMP DShowPin::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IPin))) *ppv = static_cast<IPin*>(this);
    else if (IsEqualIID(riid, __uuidof(IKsPropertySet))) *ppv = static_cast<IKsPropertySet*>(this);
    else if (IsEqualIID(riid, __uuidof(IAMStreamConfig))) *ppv = static_cast<IAMStreamConfig*>(this);
    if (!*ppv) return E_NOINTERFACE;
    AddRef();
    return S_OK;
}
STDMETHODIMP_(ULONG) DShowPin::AddRef() { return static_cast<IBaseFilter*>(filter_)->AddRef(); }
STDMETHODIMP_(ULONG) DShowPin::Release() { return static_cast<IBaseFilter*>(filter_)->Release(); }

STDMETHODIMP DShowPin::QueryPinInfo(PIN_INFO* info) {
    if (!info) return E_POINTER;
    info->pFilter = static_cast<IBaseFilter*>(filter_);
    info->pFilter->AddRef();
    info->dir = PINDIR_OUTPUT;
    wcsncpy_s(info->achName, L"Capture", _TRUNCATE);
    return S_OK;
}

HRESULT DShowPin::try_connect(IPin* receive, const Mode& mode, bool top_down) {
    AM_MEDIA_TYPE mt;
    HRESULT hr = make_media_type(mode, rate_, &mt);
    if (FAILED(hr)) return hr;
    if (top_down && mode.fmt == Fmt::Rgb32) reinterpret_cast<VIDEOINFOHEADER*>(mt.pbFormat)->bmiHeader.biHeight = -static_cast<LONG>(mode.h);

    hr = receive->ReceiveConnection(static_cast<IPin*>(this), &mt);
    if (FAILED(hr)) {
        free_media_type(mt);
        return hr;
    }

    // Agree on the allocator with the downstream pin.
    IMemInputPin* input = nullptr;
    IMemAllocator* allocator = nullptr;
    hr = receive->QueryInterface(__uuidof(IMemInputPin), reinterpret_cast<void**>(&input));
    if (SUCCEEDED(hr)) {
        ALLOCATOR_PROPERTIES request{};
        input->GetAllocatorRequirements(&request);  // optional
        hr = input->GetAllocator(&allocator);
        if (FAILED(hr)) hr = CoCreateInstance(kClsidMemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IMemAllocator), reinterpret_cast<void**>(&allocator));
        if (SUCCEEDED(hr)) {
            ALLOCATOR_PROPERTIES want{};
            want.cBuffers = std::max<long>(request.cBuffers, 4);
            want.cbBuffer = std::max<long>(request.cbBuffer, static_cast<long>(image_size(mode)));
            want.cbAlign = std::max<long>(request.cbAlign, 1);
            want.cbPrefix = request.cbPrefix;
            ALLOCATOR_PROPERTIES actual{};
            hr = allocator->SetProperties(&want, &actual);
            if (SUCCEEDED(hr) && actual.cbBuffer < static_cast<long>(image_size(mode))) hr = VFW_E_BUFFER_OVERFLOW;
            if (SUCCEEDED(hr)) hr = input->NotifyAllocator(allocator, FALSE);
        }
    }
    free_media_type(mt);

    if (FAILED(hr)) {
        if (allocator) allocator->Release();
        if (input) input->Release();
        receive->Disconnect();
        return hr;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    connected_ = receive;
    connected_->AddRef();
    mem_input_ = input;
    allocator_ = allocator;
    active_ = mode;
    rgb_top_down_ = top_down;
    return S_OK;
}

STDMETHODIMP DShowPin::Connect(IPin* receive, const AM_MEDIA_TYPE* mt) {
    if (!receive) return E_POINTER;
    std::vector<Mode> candidates;
    bool top_down = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (connected_) return VFW_E_ALREADY_CONNECTED;
    }
    if (filter_->state() != State_Stopped) return VFW_E_NOT_STOPPED;

    // The caller may pin down the type fully, partially (only the subtype / size) or not at all.
    const bool has_format = mt && IsEqualGUID(mt->majortype, kMediaTypeVideo) && mt->pbFormat && mt->cbFormat >= sizeof(VIDEOINFOHEADER);
    const bool has_subtype = mt && !IsEqualGUID(mt->subtype, GUID_NULL);
    if (mt && !IsEqualGUID(mt->majortype, GUID_NULL) && !IsEqualGUID(mt->majortype, kMediaTypeVideo)) return VFW_E_TYPE_NOT_ACCEPTED;
    if (has_format && has_subtype) {
        Mode m;
        if (!match_mode(mt, modes_, &m, &top_down)) return VFW_E_TYPE_NOT_ACCEPTED;
        candidates.push_back(m);
    } else {
        for (const Mode& m : ordered_modes()) {
            if (has_subtype && !IsEqualGUID(mt->subtype, subtype_of(m.fmt))) continue;
            if (has_format) {
                const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(mt->pbFormat);
                LONG h = vih->bmiHeader.biHeight < 0 ? -vih->bmiHeader.biHeight : vih->bmiHeader.biHeight;
                if ((vih->bmiHeader.biWidth && vih->bmiHeader.biWidth != static_cast<LONG>(m.w)) || (h && h != static_cast<LONG>(m.h))) continue;
            }
            candidates.push_back(m);
        }
    }

    HRESULT hr = VFW_E_NO_ACCEPTABLE_TYPES;
    for (const Mode& m : candidates) {
        hr = try_connect(receive, m, top_down);
        if (SUCCEEDED(hr)) return S_OK;
    }
    return hr;
}

void DShowPin::disconnect_locked() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (allocator_) allocator_->Release();
    if (mem_input_) mem_input_->Release();
    if (connected_) connected_->Release();
    allocator_ = nullptr;
    mem_input_ = nullptr;
    connected_ = nullptr;
}

STDMETHODIMP DShowPin::Disconnect() {
    if (filter_->state() != State_Stopped) return VFW_E_NOT_STOPPED;
    IPin* peer = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) return S_FALSE;
        peer = connected_;
        peer->AddRef();
    }
    disconnect_locked();
    peer->Release();
    return S_OK;
}

HRESULT DShowPin::activate() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!connected_ || thread_) return S_OK;
    if (!allocator_) return VFW_E_NO_ALLOCATOR;

    HRESULT hr = allocator_->Commit();
    if (FAILED(hr)) return hr;

    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) {
        const DWORD err = GetLastError();
        allocator_->Decommit();
        return err ? HRESULT_FROM_WIN32(err) : E_FAIL;
    }

    auto stop = std::make_shared<StopSignal>(ev);
    auto* launch = new (std::nothrow) ThreadLaunch{this, stop};
    if (!launch) {
        allocator_->Decommit();
        return E_OUTOFMEMORY;
    }

    // Keep the filter (and its pin/feeder) alive until thread_main exits, even if a
    // misbehaving downstream Receive() blocks past deactivate()'s wait timeout.
    static_cast<IBaseFilter*>(filter_)->AddRef();
    HANDLE th = CreateThread(nullptr, 0, &DShowPin::thread_main, launch, 0, nullptr);
    if (!th) {
        const DWORD err = GetLastError();
        static_cast<IBaseFilter*>(filter_)->Release();
        delete launch;
        allocator_->Decommit();
        return err ? HRESULT_FROM_WIN32(err) : E_FAIL;
    }

    stop_signal_ = std::move(stop);
    thread_ = th;
    return S_OK;
}

void DShowPin::deactivate() {
    HANDLE thread = nullptr;
    std::shared_ptr<StopSignal> stop;
    IMemAllocator* allocator = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!thread_) return;
        thread = thread_;
        stop = std::move(stop_signal_);
        allocator = allocator_;
        if (allocator) allocator->AddRef();
        thread_ = nullptr;
    }
    if (stop) stop->signal();
    if (allocator) {
        allocator->Decommit();  // releases a GetBuffer that waits for a free sample
        allocator->Release();
    }
    // Wait for clean shutdown; if a stuck downstream filter delays exit past 5 s, the thread
    // still holds its own filter ref and shared_ptr<StopSignal>, preventing use-after-free.
    WaitForSingleObject(thread, 5000);
    CloseHandle(thread);
}

DWORD WINAPI DShowPin::thread_main(LPVOID arg) {
    std::unique_ptr<ThreadLaunch> launch(static_cast<ThreadLaunch*>(arg));
    DShowPin* pin = launch->pin;
    auto stop = std::move(launch->stop);
    launch.reset();

    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    pin->run(stop);
    if (SUCCEEDED(com_hr)) CoUninitialize();
    static_cast<IBaseFilter*>(pin->filter_)->Release();
    return 0;
}

void DShowPin::run(const std::shared_ptr<StopSignal>& stop_signal) {
    IPin* peer = nullptr;
    IMemInputPin* input = nullptr;
    IMemAllocator* allocator = nullptr;
    HANDLE stop = stop_signal ? stop_signal->event : nullptr;
    Mode mode;
    bool top_down;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        peer = connected_;
        input = mem_input_;
        allocator = allocator_;
        if (peer) peer->AddRef();
        if (input) input->AddRef();
        if (allocator) allocator->AddRef();
        mode = active_;
        top_down = rgb_top_down_;
    }
    struct ComReleaseGuard {
        IPin* p;
        IMemInputPin* i;
        IMemAllocator* a;
        ~ComReleaseGuard() {
            if (a) a->Release();
            if (i) i->Release();
            if (p) p->Release();
        }
    } guard{peer, input, allocator};

    if (!peer || !input || !allocator || !stop) return;
    peer->NewSegment(0, 0x7fffffffffffffffLL, 1.0);

    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);

    const LONGLONG frame = rate_.frame_100ns();
    const int64_t t0 = win::now_ns();
    LONGLONG index = 0;
    bool first = true;
    for (;;) {
        // Absolute schedule: no drift, and a late frame does not shift all later ones.
        const LONGLONG due_ns = t0 + (index + 1) * frame * 100;
        const LONGLONG wait_100ns = (due_ns - win::now_ns()) / 100;
        if (wait_100ns > 0 && timer) {
            LARGE_INTEGER due;
            due.QuadPart = -wait_100ns;
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            HANDLE handles[2] = {stop, timer};
            if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0) break;
        } else if (WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) {
            break;
        }
        ++index;
        if (win::now_ns() - due_ns > frame * 100 * 4) index = (win::now_ns() - t0) / (frame * 100);  // far behind: skip ahead

        IMediaSample* sample = nullptr;
        if (FAILED(allocator->GetBuffer(&sample, nullptr, nullptr, 0)) || !sample) break;

        BYTE* data = nullptr;
        sample->GetPointer(&data);
        const long capacity = sample->GetSize();
        const long length = static_cast<long>(image_size(mode));
        if (!data || capacity < length) {
            sample->Release();
            break;
        }
        const uint8_t* nv12 = feeder_->get(mode.w, mode.h);
        switch (mode.fmt) {
            case Fmt::Nv12: std::memcpy(data, nv12, static_cast<size_t>(length)); break;
            case Fmt::Yuy2: pix::nv12_to_yuy2(nv12, mode.w, nv12 + static_cast<size_t>(mode.w) * mode.h, mode.w, mode.w, mode.h, data, mode.w * 2); break;
            case Fmt::Rgb32: pix::nv12_to_bgra(nv12, mode.w, nv12 + static_cast<size_t>(mode.w) * mode.h, mode.w, mode.w, mode.h, data, mode.w * 4, !top_down); break;
        }
        sample->SetActualDataLength(length);
        sample->SetSyncPoint(TRUE);
        sample->SetDiscontinuity(first);
        first = false;

        // Stream time: graph clock when the graph runs one, our own monotonic clock otherwise.
        REFERENCE_TIME start;
        IReferenceClock* clock = filter_->state() == State_Running ? filter_->clock_ref() : nullptr;
        if (clock && SUCCEEDED(clock->GetTime(&start))) {
            start -= filter_->start_time();
        } else {
            start = (win::now_ns() - t0) / 100;
        }
        if (clock) clock->Release();
        REFERENCE_TIME end = start + frame;
        sample->SetTime(&start, &end);

        HRESULT hr = input->Receive(sample);
        sample->Release();
        if (hr != S_OK) break;  // S_FALSE: downstream is flushing / stopped
    }
    if (timer) CloseHandle(timer);
}

}  // namespace

IUnknown* create_dshow_filter(const GUID& clsid, const std::string& canonical_uuid) {
    return static_cast<IBaseFilter*>(new DShowFilter(clsid, canonical_uuid));
}

}  // namespace sc
