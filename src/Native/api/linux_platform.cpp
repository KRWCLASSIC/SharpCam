// Linux: PipeWire only. Nothing to install, no root, no kernel module.
#include <memory>

#include "backend.h"
#include "error.h"
#include "pw_backend.h"

namespace sc {

sharpcam_result platform_resolve_backend(sharpcam_backend requested, sharpcam_backend& resolved) {
    switch (requested) {
        case SHARPCAM_BACKEND_AUTO:
        case SHARPCAM_BACKEND_LINUX_PIPEWIRE:
            resolved = SHARPCAM_BACKEND_LINUX_PIPEWIRE;
            return SHARPCAM_OK;
        case SHARPCAM_BACKEND_WIN_MF:
        case SHARPCAM_BACKEND_WIN_DSHOW:
            return fail(SHARPCAM_ERR_UNSUPPORTED_OS, "the Windows backends do not exist on Linux");
    }
    return fail(SHARPCAM_ERR_INVALID_ARG, "unknown backend %d", static_cast<int>(requested));
}

sharpcam_result platform_probe(const Device&, sharpcam_backend, sharpcam_info& info) {
    info.caps = SHARPCAM_CAP_DYNAMIC_RENAME | SHARPCAM_CAP_DYNAMIC_RESIZE;  // no install step, so no NEEDS_INSTALL
    sharpcam_result r = pw_probe();
    if (r == SHARPCAM_OK) info.installed = 1;
    return r;
}

sharpcam_result platform_install(const Device&, sharpcam_backend, const std::string&, const std::string&) { return SHARPCAM_OK; }

sharpcam_result platform_uninstall(const Device&, sharpcam_backend) { return SHARPCAM_OK; }

sharpcam_result platform_create(const Config& cfg, sharpcam_backend, std::unique_ptr<Backend>& out) {
    if (auto r = pw_probe(); r != SHARPCAM_OK) return r;
    sharpcam_result created = SHARPCAM_OK;
    out = make_pw_backend(cfg, created);
    if (created != SHARPCAM_OK) out.reset();
    return created;
}

}  // namespace sc
