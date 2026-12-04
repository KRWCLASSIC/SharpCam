// The Media Foundation media source that Windows 11's FrameServer (LocalService, session 0) loads for every SharpCam
// virtual camera. It never touches the producer directly: it reads the latest NV12 frame from the file-backed shared
// memory (shm.h) and repeats it at the negotiated frame rate. Everything here runs inside FrameServer.
#include "mf_source.h"

#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "com_base.h"
#include "frame_feeder.h"
#include "pixel.h"
#include "shm.h"
#include "win_ids.h"
#include "winutil.h"

#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>

namespace sc {

namespace {

// Standard resolutions announced to applications (all NV12). The producer's announced default size/rate comes first.
struct SizeDef {
    UINT32 w, h;
};
constexpr SizeDef kStandardSizes[] = {{1280, 720}, {1920, 1080}, {640, 480}, {640, 360}, {960, 540}, {320, 240}};

struct ModeDef {
    UINT32 w, h, fps_num, fps_den;
};

void debug_print(const wchar_t* msg) { OutputDebugStringW(msg); }

HRESULT make_media_type(UINT32 w, UINT32 h, UINT32 fps_num, UINT32 fps_den, IMFMediaType** out) {
    IMFMediaType* mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr)) return hr;
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(mt, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(mt, MF_MT_FRAME_RATE, fps_num, fps_den);
    MFSetAttributeRatio(mt, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    mt->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    mt->SetUINT32(MF_MT_DEFAULT_STRIDE, w);
    mt->SetUINT32(MF_MT_SAMPLE_SIZE, w * h * 3 / 2);
    mt->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601);
    mt->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_SMPTE170M);
    *out = mt;
    return S_OK;
}

class MediaSource;

// ---- the video stream -----------------------------------------------------------------------------------------------

class MediaStream final : public win::ComObject<IMFMediaStream2, IKsControl> {
public:
    MediaStream(IMFMediaSource* source, std::wstring dir, std::wstring uuid) : source_(source), feeder_(std::move(dir), std::move(uuid)) {
        source_->AddRef();
    }
    ~MediaStream() override {
        stop_thread();
        detach();
        if (queue_) queue_->Release();
        if (descriptor_) descriptor_->Release();
    }

    HRESULT initialize() {
        HRESULT hr = MFCreateEventQueue(&queue_);
        if (FAILED(hr)) return hr;

        uint32_t def_w = 1280, def_h = 720, def_num = 30, def_den = 1;
        if (feeder_.producer_defaults(def_w, def_h, def_num, def_den)) {
            def_w &= ~1u;
            def_h &= ~1u;
        }
        // Release the reader slot right away: only count as a reader once streaming actually starts.
        feeder_.close();

        std::vector<ModeDef> modes;
        auto add_mode = [&](UINT32 w, UINT32 h, UINT32 num, UINT32 den) {
            if (w < 2 || h < 2 || num == 0 || den == 0) return;
            for (const auto& existing : modes) {
                if (existing.w == w && existing.h == h && static_cast<uint64_t>(existing.fps_num) * den == static_cast<uint64_t>(num) * existing.fps_den) return;
            }
            modes.push_back({w, h, num, den});
        };
        add_mode(def_w, def_h, def_num, def_den);
        for (const auto& sz : kStandardSizes) add_mode(sz.w, sz.h, def_num, def_den);
        if (static_cast<uint64_t>(def_num) != 30ull * def_den) {
            add_mode(def_w, def_h, 30, 1);
            for (const auto& sz : kStandardSizes) add_mode(sz.w, sz.h, 30, 1);
        }

        std::vector<IMFMediaType*> types(modes.size(), nullptr);
        for (size_t i = 0; i < modes.size(); ++i) {
            hr = make_media_type(modes[i].w, modes[i].h, modes[i].fps_num, modes[i].fps_den, &types[i]);
            if (FAILED(hr)) break;
        }
        if (SUCCEEDED(hr)) hr = MFCreateStreamDescriptor(0, static_cast<DWORD>(types.size()), types.data(), &descriptor_);
        if (SUCCEEDED(hr)) {
            IMFMediaTypeHandler* handler = nullptr;
            hr = descriptor_->GetMediaTypeHandler(&handler);
            if (SUCCEEDED(hr)) {
                hr = handler->SetCurrentMediaType(types[0]);
                handler->Release();
            }
        }
        for (auto* t : types) {
            if (t) t->Release();
        }
        if (FAILED(hr)) return hr;

        width_ = modes[0].w;
        height_ = modes[0].h;
        fps_num_ = modes[0].fps_num;
        fps_den_ = modes[0].fps_den;

        // Stream attributes live on the stream descriptor.
        descriptor_->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, win::kPinNameVideoCapture);
        descriptor_->SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0);
        descriptor_->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
        return S_OK;
    }

    IMFStreamDescriptor* descriptor() const { return descriptor_; }

    void detach() {
        if (source_) {
            source_->Release();
            source_ = nullptr;
        }
    }

    HRESULT shutdown() {
        stop_thread();
        feeder_.close();
        if (queue_) queue_->Shutdown();
        detach();
        return S_OK;
    }

    HRESULT start(const PROPVARIANT* start_pos) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            state_ = MF_STREAM_STATE_RUNNING;
        }
        read_current_type();
        queue_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, start_pos);
        start_thread();
        return S_OK;
    }

    HRESULT stop() {
        stop_thread();
        feeder_.close();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            state_ = MF_STREAM_STATE_STOPPED;
        }
        queue_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
        return S_OK;
    }

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override { return queue_ ? queue_->GetEvent(flags, event) : MF_E_SHUTDOWN; }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) override { return queue_ ? queue_->BeginGetEvent(cb, state) : MF_E_SHUTDOWN; }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override { return queue_ ? queue_->EndGetEvent(result, event) : MF_E_SHUTDOWN; }
    STDMETHODIMP QueueEvent(MediaEventType met, REFGUID ext, HRESULT status, const PROPVARIANT* value) override {
        return queue_ ? queue_->QueueEventParamVar(met, ext, status, value) : MF_E_SHUTDOWN;
    }

    // IMFMediaStream
    STDMETHODIMP GetMediaSource(IMFMediaSource** out) override {
        if (!out) return E_POINTER;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!source_) return MF_E_SHUTDOWN;
        *out = source_;
        source_->AddRef();
        return S_OK;
    }
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** out) override {
        if (!out) return E_POINTER;
        *out = descriptor_;
        descriptor_->AddRef();
        return S_OK;
    }
    STDMETHODIMP RequestSample(IUnknown* token) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
        if (requests_.size() >= 32) return MF_E_INVALIDREQUEST;
        if (token) token->AddRef();
        requests_.push_back(token);
        return S_OK;
    }

    // IMFMediaStream2
    STDMETHODIMP SetStreamState(MF_STREAM_STATE state) override {
        if (state != MF_STREAM_STATE_RUNNING && state != MF_STREAM_STATE_STOPPED && state != MF_STREAM_STATE_PAUSED) return E_INVALIDARG;
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = state;
        return S_OK;
    }
    STDMETHODIMP GetStreamState(MF_STREAM_STATE* state) override {
        if (!state) return E_POINTER;
        std::lock_guard<std::mutex> lock(mutex_);
        *state = state_;
        return S_OK;
    }

    // IKsControl: no camera controls.
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }

protected:
    bool query_extra(REFIID riid, void** ppv) override {
        if (IsEqualIID(riid, __uuidof(IMFMediaStream))) *ppv = static_cast<IMFMediaStream*>(this);
        else if (IsEqualIID(riid, __uuidof(IMFMediaEventGenerator))) *ppv = static_cast<IMFMediaEventGenerator*>(static_cast<IMFMediaStream*>(this));
        return *ppv != nullptr;
    }

private:
    void read_current_type() {
        IMFMediaTypeHandler* handler = nullptr;
        IMFMediaType* type = nullptr;
        UINT32 w = kStandardSizes[0].w, h = kStandardSizes[0].h, num = 30, den = 1;
        if (SUCCEEDED(descriptor_->GetMediaTypeHandler(&handler))) {
            if (SUCCEEDED(handler->GetCurrentMediaType(&type))) {
                MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h);
                MFGetAttributeRatio(type, MF_MT_FRAME_RATE, &num, &den);
                type->Release();
            }
            handler->Release();
        }
        width_ = w & ~1u;
        height_ = h & ~1u;
        fps_num_ = num ? num : 30;
        fps_den_ = den ? den : 1;
    }

    void start_thread() {
        if (thread_) return;
        stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        thread_ = CreateThread(nullptr, 0, &MediaStream::thread_main, this, 0, nullptr);
    }

    void stop_thread() {
        if (!thread_) return;
        SetEvent(stop_event_);
        WaitForSingleObject(thread_, 5000);
        CloseHandle(thread_);
        CloseHandle(stop_event_);
        thread_ = nullptr;
        stop_event_ = nullptr;
        std::lock_guard<std::mutex> lock(mutex_);
        for (IUnknown* t : requests_) {
            if (t) t->Release();
        }
        requests_.clear();
    }

    static DWORD WINAPI thread_main(LPVOID self) {
        static_cast<MediaStream*>(self)->run();
        return 0;
    }

    void run() {
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        const LONGLONG interval = 10000000LL * fps_den_ / fps_num_;  // 100 ns units
        LONGLONG next = MFGetSystemTime() + interval;
        for (;;) {
            LONGLONG delay = next - MFGetSystemTime();
            if (delay > 0 && timer) {
                LARGE_INTEGER due;
                due.QuadPart = -delay;
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                HANDLE handles[2] = {stop_event_, timer};
                if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0) break;
            } else if (WaitForSingleObject(stop_event_, 0) == WAIT_OBJECT_0) {
                break;
            }
            LONGLONG now = MFGetSystemTime();
            next += interval;
            if (next < now) next = now + interval;  // fell behind: resynchronise instead of bursting
            produce_sample();
        }
        if (timer) CloseHandle(timer);
    }

    void produce_sample() {
        IUnknown* token = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_ != MF_STREAM_STATE_RUNNING || requests_.empty()) return;  // nobody asked for a frame yet
            token = requests_.front();
            requests_.pop_front();
        }

        const uint8_t* image = feeder_.get(width_, height_);
        const DWORD image_size = static_cast<DWORD>(pix::nv12_size(width_, height_));

        IMFMediaBuffer* buffer = nullptr;
        IMFSample* sample = nullptr;
        HRESULT hr = MFCreateMemoryBuffer(image_size, &buffer);
        if (SUCCEEDED(hr)) {
            BYTE* data = nullptr;
            hr = buffer->Lock(&data, nullptr, nullptr);
            if (SUCCEEDED(hr)) {
                std::memcpy(data, image, image_size);
                buffer->Unlock();
                buffer->SetCurrentLength(image_size);
                hr = MFCreateSample(&sample);
            }
        }
        if (SUCCEEDED(hr)) {
            sample->AddBuffer(buffer);
            sample->SetSampleTime(MFGetSystemTime());
            sample->SetSampleDuration(10000000LL * fps_den_ / fps_num_);
            sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            if (token) sample->SetUnknown(MFSampleExtension_Token, token);
            queue_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample);
        }
        if (sample) sample->Release();
        if (buffer) buffer->Release();
        if (token) token->Release();
    }

    IMFMediaSource* source_;
    IMFMediaEventQueue* queue_ = nullptr;
    IMFStreamDescriptor* descriptor_ = nullptr;

    std::mutex mutex_;
    MF_STREAM_STATE state_ = MF_STREAM_STATE_STOPPED;
    std::deque<IUnknown*> requests_;
    HANDLE thread_ = nullptr;
    HANDLE stop_event_ = nullptr;

    // Negotiated format.
    UINT32 width_ = kStandardSizes[0].w, height_ = kStandardSizes[0].h, fps_num_ = 30, fps_den_ = 1;

    // Frame source (only touched by the streaming thread).
    FrameFeeder feeder_;
};

// ---- the media source -------------------------------------------------------------------------------------------------

class MediaSource final : public win::ComObject<IMFMediaSourceEx, IMFGetService, IKsControl, IMFSampleAllocatorControl> {
public:
    ~MediaSource() override {
        shutdown();
        if (queue_) queue_->Release();
        if (descriptor_) descriptor_->Release();
        if (attributes_) attributes_->Release();
        if (stream_) stream_->Release();
        if (mf_started_) MFShutdown();
    }

    // `attrs` are the attributes the producer set on the IMFVirtualCamera (device id and user SID).
    HRESULT initialize(IMFAttributes* attrs) {
        HRESULT mf_hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        if (FAILED(mf_hr)) return mf_hr;
        mf_started_ = true;

        WCHAR uuid[64] = {};
        WCHAR sid[200] = {};
        UINT32 len = 0;
        if (!attrs || FAILED(attrs->GetString(win::kAttrDeviceId, uuid, ARRAYSIZE(uuid), &len)) || FAILED(attrs->GetString(win::kAttrUserSid, sid, ARRAYSIZE(sid), &len))) {
            debug_print(L"SharpCam: the media source was activated without the device id / user SID attributes (FrameServer did not forward them)\n");
            return MF_E_ATTRIBUTENOTFOUND;
        }
        // Both values name files below %ProgramData%\SharpCam: accept nothing that is not exactly a SID / UUID.
        if (!shm::valid_uuid_text(uuid) || !shm::valid_sid_text(sid)) {
            debug_print(L"SharpCam: rejected a malformed device id / user SID\n");
            return E_INVALIDARG;
        }
        std::wstring base = shm::device_base_dir(uuid);
        if (base.empty()) return E_FAIL;

        HRESULT hr = MFCreateEventQueue(&queue_);
        if (FAILED(hr)) return hr;
        hr = MFCreateAttributes(&attributes_, 1);
        if (FAILED(hr)) return hr;

        stream_ = new MediaStream(this, base + L"\\" + sid, uuid);
        hr = stream_->initialize();
        if (FAILED(hr)) return hr;

        IMFStreamDescriptor* sd = stream_->descriptor();
        hr = MFCreatePresentationDescriptor(1, &sd, &descriptor_);
        if (FAILED(hr)) return hr;
        return descriptor_->SelectStream(0);
    }

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override {
        IMFMediaEventQueue* q = event_queue();
        if (!q) return MF_E_SHUTDOWN;
        HRESULT hr = q->GetEvent(flags, event);
        q->Release();
        return hr;
    }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) override {
        IMFMediaEventQueue* q = event_queue();
        if (!q) return MF_E_SHUTDOWN;
        HRESULT hr = q->BeginGetEvent(cb, state);
        q->Release();
        return hr;
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override {
        IMFMediaEventQueue* q = event_queue();
        if (!q) return MF_E_SHUTDOWN;
        HRESULT hr = q->EndGetEvent(result, event);
        q->Release();
        return hr;
    }
    STDMETHODIMP QueueEvent(MediaEventType met, REFGUID ext, HRESULT status, const PROPVARIANT* value) override {
        IMFMediaEventQueue* q = event_queue();
        if (!q) return MF_E_SHUTDOWN;
        HRESULT hr = q->QueueEventParamVar(met, ext, status, value);
        q->Release();
        return hr;
    }

    // IMFMediaSource
    STDMETHODIMP GetCharacteristics(DWORD* characteristics) override {
        if (!characteristics) return E_POINTER;
        *characteristics = MFMEDIASOURCE_IS_LIVE;
        return S_OK;
    }
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** out) override {
        if (!out) return E_POINTER;
        std::lock_guard<std::mutex> lock(mutex_);
        if (shut_down_) return MF_E_SHUTDOWN;
        return descriptor_->Clone(out);
    }
    STDMETHODIMP Start(IMFPresentationDescriptor* pd, const GUID* time_format, const PROPVARIANT* start_pos) override {
        if (!pd) return E_INVALIDARG;
        if (time_format && !IsEqualGUID(*time_format, GUID_NULL)) return MF_E_UNSUPPORTED_TIME_FORMAT;

        std::lock_guard<std::mutex> lock(mutex_);
        if (shut_down_) return MF_E_SHUTDOWN;

        BOOL selected = FALSE;
        IMFStreamDescriptor* sd = nullptr;
        HRESULT hr = pd->GetStreamDescriptorByIndex(0, &selected, &sd);
        if (FAILED(hr)) return hr;
        sd->Release();

        if (selected) {
            // Adopt the media type the pipeline chose on the presentation descriptor.
            IMFMediaTypeHandler* h1 = nullptr;
            IMFMediaTypeHandler* h2 = nullptr;
            IMFMediaType* chosen = nullptr;
            IMFStreamDescriptor* sd2 = nullptr;
            if (SUCCEEDED(pd->GetStreamDescriptorByIndex(0, &selected, &sd2))) {
                if (SUCCEEDED(sd2->GetMediaTypeHandler(&h1)) && SUCCEEDED(h1->GetCurrentMediaType(&chosen))) {
                    if (SUCCEEDED(stream_->descriptor()->GetMediaTypeHandler(&h2))) {
                        h2->SetCurrentMediaType(chosen);
                        h2->Release();
                    }
                    chosen->Release();
                }
                if (h1) h1->Release();
                sd2->Release();
            }
        }

        const MediaEventType stream_event = started_once_ ? MEUpdatedStream : MENewStream;
        started_once_ = true;
        if (selected) {
            queue_->QueueEventParamUnk(stream_event, GUID_NULL, S_OK, static_cast<IMFMediaStream*>(stream_));
            hr = stream_->start(start_pos);
            if (FAILED(hr)) return hr;
        }
        return queue_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, start_pos);
    }
    STDMETHODIMP Stop() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shut_down_) return MF_E_SHUTDOWN;
        stream_->stop();
        return queue_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
    }
    STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }  // live source
    STDMETHODIMP Shutdown() override { return shutdown(); }

    // IMFMediaSourceEx
    STDMETHODIMP GetSourceAttributes(IMFAttributes** out) override {
        if (!out) return E_POINTER;
        *out = attributes_;
        attributes_->AddRef();
        return S_OK;
    }
    STDMETHODIMP GetStreamAttributes(DWORD id, IMFAttributes** out) override {
        if (!out) return E_POINTER;
        if (id != 0) return MF_E_INVALIDSTREAMNUMBER;
        return stream_->descriptor()->QueryInterface(IID_PPV_ARGS(out));
    }
    STDMETHODIMP SetD3DManager(IUnknown*) override { return S_OK; }

    // IMFGetService
    STDMETHODIMP GetService(REFGUID, REFIID, LPVOID*) override { return MF_E_UNSUPPORTED_SERVICE; }

    // IKsControl: no camera controls.
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) override { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }

    // IMFSampleAllocatorControl: we allocate our own system memory samples.
    STDMETHODIMP SetDefaultAllocator(DWORD, IUnknown*) override { return S_OK; }
    STDMETHODIMP GetAllocatorUsage(DWORD output_stream, DWORD* input_stream, MFSampleAllocatorUsage* usage) override {
        if (!input_stream || !usage) return E_POINTER;
        *input_stream = output_stream;
        *usage = MFSampleAllocatorUsage_DoesNotAllocate;
        return S_OK;
    }

protected:
    bool query_extra(REFIID riid, void** ppv) override {
        if (IsEqualIID(riid, __uuidof(IMFMediaSource))) *ppv = static_cast<IMFMediaSource*>(this);
        else if (IsEqualIID(riid, __uuidof(IMFMediaEventGenerator))) *ppv = static_cast<IMFMediaEventGenerator*>(static_cast<IMFMediaSource*>(this));
        return *ppv != nullptr;
    }

private:
    IMFMediaEventQueue* event_queue() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shut_down_ || !queue_) return nullptr;
        queue_->AddRef();
        return queue_;
    }

    HRESULT shutdown() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shut_down_) return S_OK;
        shut_down_ = true;
        if (stream_) stream_->shutdown();
        if (queue_) queue_->Shutdown();
        return S_OK;
    }

    std::mutex mutex_;
    bool mf_started_ = false;
    bool shut_down_ = false;
    bool started_once_ = false;
    IMFMediaEventQueue* queue_ = nullptr;
    IMFAttributes* attributes_ = nullptr;
    IMFPresentationDescriptor* descriptor_ = nullptr;
    MediaStream* stream_ = nullptr;
};

// ---- the activator FrameServer creates through the registered CLSID ----------------------------------------------

#define SC_FORWARD(call) return attrs_->call

class Activator final : public win::ComObject<IMFActivate, IPersistStream> {
public:
    Activator() { MFCreateAttributes(&attrs_, 8); }
    ~Activator() override {
        if (source_) source_->Release();
        if (attrs_) attrs_->Release();
    }

    // IMFActivate
    STDMETHODIMP ActivateObject(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!source_) {
            auto* src = new MediaSource();
            HRESULT hr = src->initialize(attrs_);
            if (FAILED(hr)) {
                src->Release();
                return hr;
            }
            source_ = src;
        }
        return source_->QueryInterface(riid, ppv);
    }
    STDMETHODIMP ShutdownObject() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (source_) {
            source_->Shutdown();
            source_->Release();
            source_ = nullptr;
        }
        return S_OK;
    }
    STDMETHODIMP DetachObject() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (source_) {
            source_->Release();
            source_ = nullptr;
        }
        return S_OK;
    }

    // IPersistStream: FrameServer may move the activator (and the attributes on it) through a stream.
    STDMETHODIMP GetClassID(CLSID* clsid) override {
        if (!clsid) return E_POINTER;
        *clsid = win::kClsidMfSource;
        return S_OK;
    }
    STDMETHODIMP IsDirty() override { return S_OK; }
    STDMETHODIMP Load(IStream* stream) override { return MFDeserializeAttributesFromStream(attrs_, 0, stream); }
    STDMETHODIMP Save(IStream* stream, BOOL) override { return MFSerializeAttributesToStream(attrs_, 0, stream); }
    STDMETHODIMP GetSizeMax(ULARGE_INTEGER* size) override {
        if (!size) return E_POINTER;
        UINT32 bytes = 0;
        HRESULT hr = MFGetAttributesAsBlobSize(attrs_, &bytes);
        size->QuadPart = bytes + 64;
        return hr;
    }

    // IMFAttributes: plain forwarding to the attribute store.
    STDMETHODIMP GetItem(REFGUID k, PROPVARIANT* v) override { SC_FORWARD(GetItem(k, v)); }
    STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE* t) override { SC_FORWARD(GetItemType(k, t)); }
    STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL* r) override { SC_FORWARD(CompareItem(k, v, r)); }
    STDMETHODIMP Compare(IMFAttributes* o, MF_ATTRIBUTES_MATCH_TYPE t, BOOL* r) override { SC_FORWARD(Compare(o, t, r)); }
    STDMETHODIMP GetUINT32(REFGUID k, UINT32* v) override { SC_FORWARD(GetUINT32(k, v)); }
    STDMETHODIMP GetUINT64(REFGUID k, UINT64* v) override { SC_FORWARD(GetUINT64(k, v)); }
    STDMETHODIMP GetDouble(REFGUID k, double* v) override { SC_FORWARD(GetDouble(k, v)); }
    STDMETHODIMP GetGUID(REFGUID k, GUID* v) override { SC_FORWARD(GetGUID(k, v)); }
    STDMETHODIMP GetStringLength(REFGUID k, UINT32* n) override { SC_FORWARD(GetStringLength(k, n)); }
    STDMETHODIMP GetString(REFGUID k, LPWSTR b, UINT32 c, UINT32* n) override { SC_FORWARD(GetString(k, b, c, n)); }
    STDMETHODIMP GetAllocatedString(REFGUID k, LPWSTR* b, UINT32* n) override { SC_FORWARD(GetAllocatedString(k, b, n)); }
    STDMETHODIMP GetBlobSize(REFGUID k, UINT32* n) override { SC_FORWARD(GetBlobSize(k, n)); }
    STDMETHODIMP GetBlob(REFGUID k, UINT8* b, UINT32 c, UINT32* n) override { SC_FORWARD(GetBlob(k, b, c, n)); }
    STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8** b, UINT32* n) override { SC_FORWARD(GetAllocatedBlob(k, b, n)); }
    STDMETHODIMP GetUnknown(REFGUID k, REFIID i, LPVOID* o) override { SC_FORWARD(GetUnknown(k, i, o)); }
    STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { SC_FORWARD(SetItem(k, v)); }
    STDMETHODIMP DeleteItem(REFGUID k) override { SC_FORWARD(DeleteItem(k)); }
    STDMETHODIMP DeleteAllItems() override { SC_FORWARD(DeleteAllItems()); }
    STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { SC_FORWARD(SetUINT32(k, v)); }
    STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { SC_FORWARD(SetUINT64(k, v)); }
    STDMETHODIMP SetDouble(REFGUID k, double v) override { SC_FORWARD(SetDouble(k, v)); }
    STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { SC_FORWARD(SetGUID(k, v)); }
    STDMETHODIMP SetString(REFGUID k, LPCWSTR v) override { SC_FORWARD(SetString(k, v)); }
    STDMETHODIMP SetBlob(REFGUID k, const UINT8* b, UINT32 n) override { SC_FORWARD(SetBlob(k, b, n)); }
    STDMETHODIMP SetUnknown(REFGUID k, IUnknown* u) override { SC_FORWARD(SetUnknown(k, u)); }
    STDMETHODIMP LockStore() override { SC_FORWARD(LockStore()); }
    STDMETHODIMP UnlockStore() override { SC_FORWARD(UnlockStore()); }
    STDMETHODIMP GetCount(UINT32* n) override { SC_FORWARD(GetCount(n)); }
    STDMETHODIMP GetItemByIndex(UINT32 i, GUID* k, PROPVARIANT* v) override { SC_FORWARD(GetItemByIndex(i, k, v)); }
    STDMETHODIMP CopyAllItems(IMFAttributes* d) override { SC_FORWARD(CopyAllItems(d)); }

protected:
    bool query_extra(REFIID riid, void** ppv) override {
        if (IsEqualIID(riid, __uuidof(IMFAttributes))) *ppv = static_cast<IMFAttributes*>(static_cast<IMFActivate*>(this));
        else if (IsEqualIID(riid, __uuidof(IPersist))) *ppv = static_cast<IPersist*>(static_cast<IPersistStream*>(this));
        return *ppv != nullptr;
    }

private:
    std::mutex mutex_;
    IMFAttributes* attrs_ = nullptr;
    IMFMediaSource* source_ = nullptr;
};

#undef SC_FORWARD

}  // namespace

IUnknown* create_mf_activator() { return static_cast<IMFActivate*>(new Activator()); }

}  // namespace sc
