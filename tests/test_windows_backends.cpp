// In-process tests of the two Windows consumers, without registering anything: the Media Foundation source is created
// through the DLL's own DllGetClassObject (what FrameServer does) and driven like a pipeline would; the DirectShow
// filter is connected to a small test sink pin. %ProgramData% is redirected to a scratch folder for the process.
#include <windows.h>

#include <amvideo.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <strmif.h>
#include <vfwmsgs.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "com_base.h"
#include "dshow_filter.h"
#include "shm.h"
#include "win_ids.h"

namespace {

constexpr const char* kUuid = "3f2504e0-4f89-11d3-9a0c-0305e82c3302";
const std::wstring kWUuid = L"3f2504e0-4f89-11d3-9a0c-0305e82c3302";

// Redirects %ProgramData% and creates "<scratch>\SharpCam\<sid>" like sharpcam_install + the producer would.
struct Env {
    std::wstring root, dir, sid;
    Env() {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        root = std::wstring(tmp) + L"sharpcam-be-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        CreateDirectoryW(root.c_str(), nullptr);
        SetEnvironmentVariableW(L"ProgramData", root.c_str());
        CreateDirectoryW(sc::shm::base_dir().c_str(), nullptr);
        sc::shm::current_user_sid(sid);
        dir = sc::shm::base_dir() + L"\\" + sid;
        CreateDirectoryW(dir.c_str(), nullptr);
    }
    ~Env() {
        RemoveDirectoryW(dir.c_str());
        RemoveDirectoryW(sc::shm::base_dir().c_str());
        RemoveDirectoryW(root.c_str());
    }
};

void push(sc::shm::Producer& prod, uint32_t w, uint32_t h, uint8_t y, uint8_t u, uint8_t v) {
    sc::shm::Producer::Slot s;
    prod.begin(w, h, s);
    std::memset(s.y, y, static_cast<size_t>(w) * h);
    for (size_t i = 0; i < static_cast<size_t>(w) * h / 2; i += 2) {
        s.uv[i] = u;
        s.uv[i + 1] = v;
    }
    prod.commit(s, 1);
}

sc::shm::Params params(uint32_t w, uint32_t h) {
    sc::shm::Params p;
    p.max_width = 1920;
    p.max_height = 1080;
    p.def_width = w;
    p.def_height = h;
    return p;
}

// ---- Media Foundation helpers -----------------------------------------------------------------------------------

template <class Generator>
bool wait_event(Generator* gen, MediaEventType want, IMFMediaEvent** out, int timeout_ms = 4000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        IMFMediaEvent* ev = nullptr;
        HRESULT hr = gen->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        if (FAILED(hr)) return false;
        MediaEventType type = MEUnknown;
        ev->GetType(&type);
        if (type == want) {
            *out = ev;
            return true;
        }
        ev->Release();
    }
    return false;
}

struct Sample {
    std::vector<uint8_t> bytes;
    LONGLONG time = 0;
};

// Requests one sample on the stream and returns its bytes.
bool pull_sample(IMFMediaStream* stream, Sample& out) {
    if (FAILED(stream->RequestSample(nullptr))) return false;
    IMFMediaEvent* ev = nullptr;
    if (!wait_event(stream, MEMediaSample, &ev)) return false;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    ev->GetValue(&pv);
    IMFSample* sample = nullptr;
    pv.punkVal->QueryInterface(IID_PPV_ARGS(&sample));
    PropVariantClear(&pv);
    ev->Release();
    if (!sample) return false;
    sample->GetSampleTime(&out.time);
    IMFMediaBuffer* buf = nullptr;
    sample->ConvertToContiguousBuffer(&buf);
    BYTE* data = nullptr;
    DWORD len = 0;
    buf->Lock(&data, nullptr, &len);
    out.bytes.assign(data, data + len);
    buf->Unlock();
    buf->Release();
    sample->Release();
    return true;
}

}  // namespace

TEST(mf_source_serves_shared_memory_frames_like_framserver_would) {
    // Windows Server images ship without Media Foundation: that is a skip, not a failure.
    if (!LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        std::printf("    skipped: Media Foundation is not installed on this machine\n");
        return;
    }
    Env env;
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || true);
    CHECK(SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE)));

    sc::shm::Producer prod;
    CHECK_EQ(prod.create(env.dir, kUuid, params(1280, 720)), SHARPCAM_OK);

    // The factory the library exports for FrameServer.
    using GetClassObjectFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
    HMODULE lib = GetModuleHandleW(L"sharpcam.dll");
    if (!lib) lib = GetModuleHandleW(L"sharpcam_x86.dll");  // the 32 bit build carries a different name
    CHECK(lib != nullptr);
    auto get_class = reinterpret_cast<GetClassObjectFn>(reinterpret_cast<void*>(GetProcAddress(lib, "DllGetClassObject")));
    CHECK(get_class != nullptr);
    if (!get_class) return;

    IClassFactory* factory = nullptr;
    CHECK(SUCCEEDED(get_class(sc::win::kClsidMfSource, IID_PPV_ARGS(&factory))));
    IMFActivate* activator = nullptr;
    CHECK(SUCCEEDED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&activator))));
    factory->Release();

    // Activation without the attributes must fail cleanly...
    IMFMediaSource* none = nullptr;
    CHECK(FAILED(activator->ActivateObject(IID_PPV_ARGS(&none))));
    // ... and a path trick in the attributes must be refused.
    activator->SetString(sc::win::kAttrDeviceId, L"..\\..\\evil");
    activator->SetString(sc::win::kAttrUserSid, env.sid.c_str());
    CHECK(FAILED(activator->ActivateObject(IID_PPV_ARGS(&none))));
    activator->SetString(sc::win::kAttrDeviceId, kWUuid.c_str());
    activator->SetString(sc::win::kAttrUserSid, L"S-1-5-21\\..\\x");
    CHECK(FAILED(activator->ActivateObject(IID_PPV_ARGS(&none))));

    // The real thing: the attributes the producer puts on the IMFVirtualCamera.
    activator->SetString(sc::win::kAttrUserSid, env.sid.c_str());
    IMFMediaSource* source = nullptr;
    CHECK(SUCCEEDED(activator->ActivateObject(IID_PPV_ARGS(&source))));
    if (!source) return;

    DWORD characteristics = 0;
    source->GetCharacteristics(&characteristics);
    CHECK((characteristics & MFMEDIASOURCE_IS_LIVE) != 0);

    IMFPresentationDescriptor* pd = nullptr;
    CHECK(SUCCEEDED(source->CreatePresentationDescriptor(&pd)));
    PROPVARIANT start;
    PropVariantInit(&start);
    CHECK(SUCCEEDED(source->Start(pd, nullptr, &start)));

    IMFMediaEvent* ev = nullptr;
    CHECK(wait_event(source, MENewStream, &ev));
    PROPVARIANT pv;
    PropVariantInit(&pv);
    ev->GetValue(&pv);
    IMFMediaStream* stream = nullptr;
    pv.punkVal->QueryInterface(IID_PPV_ARGS(&stream));
    PropVariantClear(&pv);
    ev->Release();
    CHECK(stream != nullptr);
    CHECK(wait_event(source, MESourceStarted, &ev));
    ev->Release();
    if (!stream) return;

    // Nothing pushed yet: black (limited range) at the default 1280x720.
    Sample s;
    CHECK(pull_sample(stream, s));
    CHECK_EQ(s.bytes.size(), 1280u * 720u * 3u / 2u);
    CHECK_EQ(s.bytes[0], 16);
    CHECK_EQ(s.bytes[1280 * 720], 128);

    // A frame of the same size arrives bit for bit.
    push(prod, 1280, 720, 0x70, 0x55, 0x66);
    bool got = false;
    LONGLONG last_time = 0;
    for (int i = 0; i < 30 && !got; ++i) {
        CHECK(pull_sample(stream, s));
        if (s.bytes[0] == 0x70) got = true;
        CHECK(s.time >= last_time);  // time stamps never go backwards
        last_time = s.time;
    }
    CHECK(got);
    CHECK_EQ(s.bytes[1280 * 720 - 1], 0x70);
    CHECK_EQ(s.bytes[1280 * 720], 0x55);
    CHECK_EQ(s.bytes[1280 * 720 + 1], 0x66);

    // A smaller frame with the same aspect ratio is scaled to the negotiated size (hot resolution change).
    push(prod, 640, 360, 0x30, 0x80, 0x80);
    got = false;
    for (int i = 0; i < 30 && !got; ++i) {
        CHECK(pull_sample(stream, s));
        got = s.bytes[0] == 0x30;
    }
    CHECK(got);
    CHECK_EQ(s.bytes[360 * 1280 + 640], 0x30);
    CHECK_EQ(s.bytes[1280 * 720 - 1], 0x30);

    // A different aspect ratio is letterboxed, never stretched: 4:3 into 16:9 leaves black columns left and right.
    push(prod, 640, 480, 0x90, 0x80, 0x80);
    got = false;
    for (int i = 0; i < 30 && !got; ++i) {
        CHECK(pull_sample(stream, s));
        got = s.bytes[640] == 0x90;
    }
    CHECK(got);
    CHECK_EQ(s.bytes[0], 16);        // left border
    CHECK_EQ(s.bytes[1279], 16);     // right border

    CHECK(prod.count_readers() == 1);  // the source counts as a reader while it streams

    CHECK(SUCCEEDED(source->Stop()));
    CHECK(wait_event(source, MESourceStopped, &ev));
    ev->Release();
    CHECK_EQ(prod.count_readers(), 0u);  // reader slot released as soon as the stream stops
    stream->Release();
    pd->Release();
    activator->ShutdownObject();
    source->Release();
    activator->Release();
    MFShutdown();
}

namespace {

// A receiving pin that records what the filter delivers.
class Sink final : public sc::win::ComObject<IPin, IMemInputPin> {
public:
    GUID subtype{};
    LONG width = 0, height = 0;
    std::atomic<int> received{0};
    std::vector<uint8_t> first;
    std::mutex mutex;

    STDMETHODIMP Connect(IPin*, const AM_MEDIA_TYPE*) override { return E_UNEXPECTED; }
    STDMETHODIMP ReceiveConnection(IPin* pin, const AM_MEDIA_TYPE* mt) override {
        if (!mt || !mt->pbFormat) return E_POINTER;
        const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(mt->pbFormat);
        subtype = mt->subtype;
        width = vih->bmiHeader.biWidth;
        height = vih->bmiHeader.biHeight;
        peer_ = pin;
        return S_OK;
    }
    STDMETHODIMP Disconnect() override {
        peer_ = nullptr;
        return S_OK;
    }
    STDMETHODIMP ConnectedTo(IPin** p) override {
        *p = peer_;
        return peer_ ? S_OK : VFW_E_NOT_CONNECTED;
    }
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryPinInfo(PIN_INFO*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryDirection(PIN_DIRECTION* d) override {
        *d = PINDIR_INPUT;
        return S_OK;
    }
    STDMETHODIMP QueryId(LPWSTR*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE*) override { return S_OK; }
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes**) override { return E_NOTIMPL; }
    STDMETHODIMP QueryInternalConnections(IPin**, ULONG*) override { return E_NOTIMPL; }
    STDMETHODIMP EndOfStream() override { return S_OK; }
    STDMETHODIMP BeginFlush() override { return S_OK; }
    STDMETHODIMP EndFlush() override { return S_OK; }
    STDMETHODIMP NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override { return S_OK; }

    STDMETHODIMP GetAllocator(IMemAllocator**) override { return VFW_E_NO_ALLOCATOR; }  // the filter brings its own
    STDMETHODIMP NotifyAllocator(IMemAllocator*, BOOL) override { return S_OK; }
    STDMETHODIMP GetAllocatorRequirements(ALLOCATOR_PROPERTIES*) override { return E_NOTIMPL; }
    STDMETHODIMP Receive(IMediaSample* sample) override {
        BYTE* data = nullptr;
        sample->GetPointer(&data);
        const long len = sample->GetActualDataLength();
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (first.empty()) first.assign(data, data + len);
        }
        received.fetch_add(1);
        return S_OK;
    }
    STDMETHODIMP ReceiveMultiple(IMediaSample**, long, long* done) override {
        *done = 0;
        return E_NOTIMPL;
    }
    STDMETHODIMP ReceiveCanBlock() override { return S_FALSE; }

private:
    IPin* peer_ = nullptr;
};

constexpr GUID kSubNv12 = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr GUID kSubYuy2 = {0x32595559, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr GUID kSubRgb32 = {0xe436eb7e, 0x524f, 0x11ce, {0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
constexpr GUID kTypeVideo = {0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

// Connects the filter's pin to a fresh sink (optionally pinning the subtype), runs the graph for a moment.
struct Run {
    std::unique_ptr<Sink, void (*)(Sink*)> sink{nullptr, [](Sink* s) { if (s) s->Release(); }};
    bool connected = false;
    int frames = 0;
};

Run run_filter(IBaseFilter* filter, const GUID* subtype) {
    Run r;
    IEnumPins* pins = nullptr;
    filter->EnumPins(&pins);
    IPin* out = nullptr;
    ULONG n = 0;
    pins->Next(1, &out, &n);
    pins->Release();

    r.sink.reset(new Sink());
    AM_MEDIA_TYPE want{};
    want.majortype = kTypeVideo;
    if (subtype) want.subtype = *subtype;
    HRESULT hr = out->Connect(static_cast<IPin*>(r.sink.get()), subtype ? &want : nullptr);
    r.connected = SUCCEEDED(hr);
    if (r.connected) {
        filter->Pause();
        filter->Run(0);
        for (int i = 0; i < 200 && r.sink->received.load() < 5; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        filter->Stop();
        r.frames = r.sink->received.load();
        out->Disconnect();
    }
    out->Release();
    return r;
}

}  // namespace

TEST(dshow_filter_delivers_nv12_yuy2_and_rgb32_samples) {
    Env env;
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || true);
    sc::shm::Producer prod;
    CHECK_EQ(prod.create(env.dir, kUuid, params(64, 48)), SHARPCAM_OK);
    push(prod, 64, 48, 112, 128, 128);  // neutral grey

    const GUID clsid = {0x3f2504e0, 0x4f89, 0x11d3, {0x9a, 0x0c, 0x03, 0x05, 0xe8, 0x2c, 0x33, 0x02}};
    IUnknown* unknown = sc::create_dshow_filter(clsid, kUuid);
    IBaseFilter* filter = nullptr;
    CHECK(SUCCEEDED(unknown->QueryInterface(IID_PPV_ARGS(&filter))));
    unknown->Release();
    if (!filter) return;

    CLSID id{};
    filter->GetClassID(&id);
    CHECK(IsEqualGUID(id, clsid));
    IAMFilterMiscFlags* flags = nullptr;
    CHECK(SUCCEEDED(filter->QueryInterface(IID_PPV_ARGS(&flags))));
    if (flags) {
        CHECK((flags->GetMiscFlags() & AM_FILTER_MISC_FLAGS_IS_SOURCE) != 0);
        flags->Release();
    }
    FILTER_STATE st;
    filter->Pause();
    CHECK_EQ(filter->GetState(0, &st), VFW_S_CANT_CUE);  // live source: cannot preroll
    filter->Stop();

    // The pin advertises the producer's size first, in all three formats.
    {
        IEnumPins* pins = nullptr;
        filter->EnumPins(&pins);
        IPin* pin = nullptr;
        ULONG n = 0;
        pins->Next(1, &pin, &n);
        CHECK_EQ(n, 1u);
        IAMStreamConfig* cfg = nullptr;
        CHECK(SUCCEEDED(pin->QueryInterface(IID_PPV_ARGS(&cfg))));
        int count = 0, size = 0;
        cfg->GetNumberOfCapabilities(&count, &size);
        CHECK(count >= 3);
        CHECK_EQ(size, static_cast<int>(sizeof(VIDEO_STREAM_CONFIG_CAPS)));
        std::vector<BYTE> caps(sizeof(VIDEO_STREAM_CONFIG_CAPS));
        AM_MEDIA_TYPE* mt = nullptr;
        CHECK_EQ(cfg->GetStreamCaps(0, &mt, caps.data()), S_OK);
        const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(mt->pbFormat);
        CHECK_EQ(vih->bmiHeader.biWidth, 64);
        CHECK_EQ(vih->bmiHeader.biHeight, 48);
        CHECK(IsEqualGUID(mt->subtype, kSubNv12));
        CoTaskMemFree(mt->pbFormat);
        CoTaskMemFree(mt);
        IKsPropertySet* props = nullptr;
        CHECK(SUCCEEDED(pin->QueryInterface(IID_PPV_ARGS(&props))));
        GUID category{};
        DWORD returned = 0;
        CHECK(SUCCEEDED(props->Get({0x9b00f101, 0x1567, 0x11d1, {0xb3, 0xf1, 0x00, 0xaa, 0x00, 0x37, 0x61, 0xc5}}, 0, nullptr, 0, &category, sizeof(category), &returned)));
        CHECK(IsEqualGUID(category, GUID{0xfb6c4281, 0x0353, 0x11d1, {0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba}}));  // PIN_CATEGORY_CAPTURE
        props->Release();
        cfg->Release();
        pin->Release();
        pins->Release();
    }

    {  // NV12 (the default)
        Run r = run_filter(filter, nullptr);
        CHECK(r.connected);
        CHECK(r.frames >= 5);
        CHECK(IsEqualGUID(r.sink->subtype, kSubNv12));
        CHECK_EQ(r.sink->first.size(), 64u * 48u * 3u / 2u);
        CHECK_EQ(r.sink->first[0], 112);
        CHECK_EQ(r.sink->first[64 * 48], 128);
    }
    {  // YUY2: Y U Y V
        Run r = run_filter(filter, &kSubYuy2);
        CHECK(r.connected);
        CHECK(r.frames >= 5);
        CHECK(IsEqualGUID(r.sink->subtype, kSubYuy2));
        CHECK_EQ(r.sink->first.size(), 64u * 48u * 2u);
        CHECK_EQ(r.sink->first[0], 112);
        CHECK_EQ(r.sink->first[1], 128);
        CHECK_EQ(r.sink->first[2], 112);
        CHECK_EQ(r.sink->first[3], 128);
    }
    {  // RGB32: opaque grey
        Run r = run_filter(filter, &kSubRgb32);
        CHECK(r.connected);
        CHECK(r.frames >= 5);
        CHECK(IsEqualGUID(r.sink->subtype, kSubRgb32));
        CHECK_EQ(r.sink->first.size(), 64u * 48u * 4u);
        CHECK_NEAR(r.sink->first[0], 112, 2);
        CHECK_NEAR(r.sink->first[1], 112, 2);
        CHECK_NEAR(r.sink->first[2], 112, 2);
        CHECK_EQ(r.sink->first[3], 255);
    }
    {  // a type the filter does not offer is refused
        IEnumPins* pins = nullptr;
        filter->EnumPins(&pins);
        IPin* pin = nullptr;
        ULONG n = 0;
        pins->Next(1, &pin, &n);
        pins->Release();
        auto* sink = new Sink();
        AM_MEDIA_TYPE bad{};
        bad.majortype = {0x73647561, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};  // MEDIATYPE_Audio
        CHECK(FAILED(pin->Connect(static_cast<IPin*>(sink), &bad)));
        sink->Release();
        pin->Release();
    }
    filter->Release();
}

namespace {

class FailingCommitAllocator final : public sc::win::ComObject<IMemAllocator> {
public:
    STDMETHODIMP SetProperties(ALLOCATOR_PROPERTIES* req, ALLOCATOR_PROPERTIES* actual) override {
        if (!req || !actual) return E_POINTER;
        *actual = *req;
        return S_OK;
    }
    STDMETHODIMP GetProperties(ALLOCATOR_PROPERTIES* props) override {
        if (!props) return E_POINTER;
        std::memset(props, 0, sizeof(*props));
        return S_OK;
    }
    STDMETHODIMP Commit() override { return E_OUTOFMEMORY; }
    STDMETHODIMP Decommit() override { return S_OK; }
    STDMETHODIMP GetBuffer(IMediaSample**, REFERENCE_TIME*, REFERENCE_TIME*, DWORD) override { return E_FAIL; }
    STDMETHODIMP ReleaseBuffer(IMediaSample*) override { return S_OK; }
};

class FailingAllocatorSink final : public sc::win::ComObject<IPin, IMemInputPin> {
public:
    STDMETHODIMP Connect(IPin*, const AM_MEDIA_TYPE*) override { return E_UNEXPECTED; }
    STDMETHODIMP ReceiveConnection(IPin* pin, const AM_MEDIA_TYPE*) override {
        peer_ = pin;
        return S_OK;
    }
    STDMETHODIMP Disconnect() override {
        peer_ = nullptr;
        return S_OK;
    }
    STDMETHODIMP ConnectedTo(IPin** p) override {
        *p = peer_;
        return peer_ ? S_OK : VFW_E_NOT_CONNECTED;
    }
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryPinInfo(PIN_INFO*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryDirection(PIN_DIRECTION* d) override {
        *d = PINDIR_INPUT;
        return S_OK;
    }
    STDMETHODIMP QueryId(LPWSTR*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE*) override { return S_OK; }
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes**) override { return E_NOTIMPL; }
    STDMETHODIMP QueryInternalConnections(IPin**, ULONG*) override { return E_NOTIMPL; }
    STDMETHODIMP EndOfStream() override { return S_OK; }
    STDMETHODIMP BeginFlush() override { return S_OK; }
    STDMETHODIMP EndFlush() override { return S_OK; }
    STDMETHODIMP NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override { return S_OK; }
    STDMETHODIMP GetAllocator(IMemAllocator** out) override {
        *out = new FailingCommitAllocator();
        return S_OK;
    }
    STDMETHODIMP NotifyAllocator(IMemAllocator*, BOOL) override { return S_OK; }
    STDMETHODIMP GetAllocatorRequirements(ALLOCATOR_PROPERTIES*) override { return E_NOTIMPL; }
    STDMETHODIMP Receive(IMediaSample*) override { return S_OK; }
    STDMETHODIMP ReceiveMultiple(IMediaSample**, long, long* done) override {
        *done = 0;
        return E_NOTIMPL;
    }
    STDMETHODIMP ReceiveCanBlock() override { return S_FALSE; }

private:
    IPin* peer_ = nullptr;
};

}  // namespace

TEST(dshow_filter_propagates_allocator_commit_failure) {
    Env env;
    CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || true);

    const GUID clsid = {0x3f2504e0, 0x4f89, 0x11d3, {0x9a, 0x0c, 0x03, 0x05, 0xe8, 0x2c, 0x33, 0x03}};
    IUnknown* unknown = sc::create_dshow_filter(clsid, kUuid);
    IBaseFilter* filter = nullptr;
    CHECK(SUCCEEDED(unknown->QueryInterface(IID_PPV_ARGS(&filter))));
    unknown->Release();
    if (!filter) return;

    IEnumPins* pins = nullptr;
    filter->EnumPins(&pins);
    IPin* pin = nullptr;
    ULONG n = 0;
    pins->Next(1, &pin, &n);
    pins->Release();

    auto* sink = new FailingAllocatorSink();
    CHECK(SUCCEEDED(pin->Connect(static_cast<IPin*>(sink), nullptr)));
    CHECK_EQ(filter->Pause(), E_OUTOFMEMORY);
    FILTER_STATE st = State_Running;
    CHECK_EQ(filter->GetState(0, &st), S_OK);
    CHECK_EQ(st, State_Stopped);
    CHECK_EQ(filter->Run(0), E_OUTOFMEMORY);
    CHECK_EQ(filter->GetState(0, &st), S_OK);
    CHECK_EQ(st, State_Stopped);

    pin->Disconnect();
    sink->Release();
    pin->Release();
    filter->Release();
}
