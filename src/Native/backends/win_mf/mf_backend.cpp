// Windows 11 producer side: owns the IMFVirtualCamera that makes FrameServer load our media source (mf_source.cpp).
#include <memory>
#include <string>

#include "error.h"
#include "win_ids.h"
#include "win_platform.h"
#include "win_producer.h"
#include "winutil.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfvirtualcamera.h>

namespace sc {

namespace {

using MFCreateVirtualCameraFn = HRESULT(WINAPI*)(MFVirtualCameraType, MFVirtualCameraLifetime, MFVirtualCameraAccess, LPCWSTR, LPCWSTR, const GUID*, ULONG,
                                                  IMFVirtualCamera**);

MFCreateVirtualCameraFn resolve_create_virtual_camera() {
    static MFCreateVirtualCameraFn fn = []() -> MFCreateVirtualCameraFn {
        HMODULE sensorgroup = LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return sensorgroup ? reinterpret_cast<MFCreateVirtualCameraFn>(reinterpret_cast<void*>(GetProcAddress(sensorgroup, "MFCreateVirtualCamera"))) : nullptr;
    }();
    return fn;
}

sharpcam_result map_hr(HRESULT hr, const char* what) {
    if (hr == E_ACCESSDENIED || hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)) return fail(SHARPCAM_ERR_ACCESS_DENIED, "%s: access denied (0x%08lx)", what, static_cast<unsigned long>(hr));
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) || hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION))
        return fail(SHARPCAM_ERR_BUSY, "%s: a camera with this name or id already exists (0x%08lx)", what, static_cast<unsigned long>(hr));
    return fail(SHARPCAM_ERR_FAILED, "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
}

class MfBackend final : public WinBackendBase {
public:
    ~MfBackend() override {
        stop();
        if (mf_started_) MFShutdown();
        if (com_initialized_ && com_thread_ == GetCurrentThreadId()) CoUninitialize();
    }

    sharpcam_result init(const Config& cfg) {
        name_ = cfg.device.name;
        return init_transport(cfg);
    }

    sharpcam_result start() override {
        if (vcam_) return SHARPCAM_OK;

        // Frames pushed before start are latched in the shared memory already; FrameServer picks them up on first use.
        if (!com_initialized_) {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return map_hr(hr, "CoInitializeEx");
            if (SUCCEEDED(hr)) {
                com_initialized_ = true;
                com_thread_ = GetCurrentThreadId();
            }
        }
        HRESULT hr = S_OK;
        if (!mf_started_) {
            hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
            if (FAILED(hr)) return map_hr(hr, "MFStartup");
            mf_started_ = true;
        }

        auto create = resolve_create_virtual_camera();
        if (!create) return fail(SHARPCAM_ERR_NO_BACKEND, "MFCreateVirtualCamera is not available on this Windows");

        const std::wstring wname = win::widen(name_);
        IMFVirtualCamera* cam = nullptr;
        // Session lifetime + CurrentUser + default categories (nullptr, 0): Windows registers the camera under both
        // KSCATEGORY_VIDEO_CAMERA (Media Foundation) and KSCATEGORY_CAPTURE/VIDEO (DirectShow: Discord, Chrome, OBS).
        hr = create(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session, MFVirtualCameraAccess_CurrentUser, wname.c_str(),
                    win::kClsidMfSourceText, nullptr, 0, &cam);
        if (FAILED(hr)) return map_hr(hr, "MFCreateVirtualCamera");

        // The media source runs inside FrameServer: this is how it learns which shared memory file to read.
        hr = cam->SetString(win::kAttrDeviceId, wuuid_.c_str());
        if (SUCCEEDED(hr)) hr = cam->SetString(win::kAttrUserSid, sid_.c_str());
        if (SUCCEEDED(hr)) hr = cam->Start(nullptr);
        if (FAILED(hr)) {
            cam->Remove();
            cam->Release();
            return map_hr(hr, "IMFVirtualCamera::Start");
        }
        vcam_ = cam;
        return SHARPCAM_OK;
    }

    sharpcam_result stop() override {
        if (!vcam_) return SHARPCAM_OK;
        vcam_->Stop();
        HRESULT hr = vcam_->Remove();
        vcam_->Release();
        vcam_ = nullptr;
        return FAILED(hr) ? map_hr(hr, "IMFVirtualCamera::Remove") : SHARPCAM_OK;
    }

    // A running virtual camera cannot change its name: remove it and create it again under the new one.
    sharpcam_result rename(const std::string& new_name) override {
        const bool was_running = vcam_ != nullptr;
        if (was_running) {
            if (auto r = stop(); r != SHARPCAM_OK) return r;
        }
        name_ = new_name;
        return was_running ? start() : SHARPCAM_OK;
    }

private:
    IMFVirtualCamera* vcam_ = nullptr;
    bool mf_started_ = false;
    bool com_initialized_ = false;
    DWORD com_thread_ = 0;
    std::string name_;
};

}  // namespace

std::unique_ptr<Backend> make_mf_backend(const Config& cfg, sharpcam_result& result) {
    auto backend = std::make_unique<MfBackend>();
    result = backend->init(cfg);
    return backend;
}

}  // namespace sc
