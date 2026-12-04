// Windows 10 (and later, when asked for explicitly) producer side. The camera becomes visible to applications through
// the HKLM registration made by sharpcam_install, so start/stop only gate whether the transport is live; the DirectShow
// filter inside each application reads the shared memory by itself.
#include <memory>

#include "error.h"
#include "win_platform.h"
#include "win_producer.h"

namespace sc {

namespace {

class DShowBackend final : public WinBackendBase {
public:
    sharpcam_result init(const Config& cfg) { return init_transport(cfg); }

    sharpcam_result start() override { return SHARPCAM_OK; }
    sharpcam_result stop() override { return SHARPCAM_OK; }

    // The friendly name lives in HKLM (CLSID\...\Instance): changing it needs elevation.
    sharpcam_result rename(const std::string& name) override { return dshow_set_friendly_name(cfg_.device.id, name); }
};

}  // namespace

std::unique_ptr<Backend> make_dshow_backend(const Config& cfg, sharpcam_result& result) {
    auto backend = std::make_unique<DShowBackend>();
    result = backend->init(cfg);
    return backend;
}

}  // namespace sc
