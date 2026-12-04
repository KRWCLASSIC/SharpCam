// Internal contract between the C ABI dispatcher (api.cpp) and the per OS code.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "sharpcam/sharpcam.h"

namespace sc {

// Validated device description: id is the canonical lower case UUID.
struct Device {
    std::string id;
    std::string name;
    std::string manufacturer;
};

struct Config {
    Device device;
    uint32_t width = 1280;
    uint32_t height = 720;
    uint32_t fps_num = 30;
    uint32_t fps_den = 1;
    uint32_t max_width = 3840;
    uint32_t max_height = 2160;
};

// One running virtual camera.
class Backend {
public:
    virtual ~Backend() = default;
    virtual sharpcam_result start() = 0;
    virtual sharpcam_result stop() = 0;
    virtual sharpcam_result rename(const std::string& name) = 0;
    virtual sharpcam_result push(const sharpcam_frame& frame) = 0;
    virtual uint32_t client_count() = 0;
};

// ---- implemented once per OS (platform_win.cpp / platform_linux.cpp) ----------------------------------------------

// AUTO becomes the backend of this OS; an explicit backend of another OS is UNSUPPORTED_OS.
sharpcam_result platform_resolve_backend(sharpcam_backend requested, sharpcam_backend& resolved);

// Fills info (caps, versions, installed, update_required) and returns OK / NOT_INSTALLED / UPDATE_REQUIRED / ...
sharpcam_result platform_probe(const Device& dev, sharpcam_backend backend, sharpcam_info& info);

sharpcam_result platform_install(const Device& dev, sharpcam_backend backend, const std::string& install_dir,
                                 const std::string& transport_dir);
sharpcam_result platform_uninstall(const Device& dev, sharpcam_backend backend);
sharpcam_result platform_create(const Config& cfg, sharpcam_backend backend, std::unique_ptr<Backend>& out);

}  // namespace sc
