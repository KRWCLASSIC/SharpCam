// The C ABI. Everything here validates arguments, converts them to the internal types, and dispatches to the backend
// of the running OS. No exception ever crosses the ABI.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>

#include "backend.h"
#include "error.h"
#include "sharpcam/sharpcam.h"
#include "uuid.h"

struct sharpcam_handle_s {
    std::mutex control;  // start / stop / rename
    std::mutex err_mutex;
    std::atomic<bool> has_err{false};
    std::string err;
    std::unique_ptr<sc::Backend> backend;
};

namespace {

using sc::fail;

void remember(sharpcam_handle h, sharpcam_result r) {
    if (!h) return;
    if (r == SHARPCAM_OK) {
        if (h->has_err.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lock(h->err_mutex);
            h->err.clear();
            h->has_err.store(false, std::memory_order_relaxed);
        }
        return;
    }
    std::lock_guard<std::mutex> lock(h->err_mutex);
    h->err = sc::get_error();
    h->has_err.store(!h->err.empty(), std::memory_order_relaxed);
}

// Copies a validated device description. struct_size may be larger (newer caller) but never smaller than v1.
sharpcam_result read_device(const sharpcam_device_desc* d, sc::Device& out) {
    if (!d) return fail(SHARPCAM_ERR_INVALID_ARG, "device description is NULL");
    if (d->struct_size < SHARPCAM_STRUCT_SIZE(sharpcam_device_desc)) {
        return fail(SHARPCAM_ERR_ABI_MISMATCH, "sharpcam_device_desc.struct_size %u is smaller than %u", d->struct_size,
                    SHARPCAM_STRUCT_SIZE(sharpcam_device_desc));
    }
    if (!d->id || !sc::normalize_uuid(d->id, out.id)) {
        return fail(SHARPCAM_ERR_INVALID_ARG, "device id must be a UUID like xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx");
    }
    if (!d->friendly_name || !d->friendly_name[0]) return fail(SHARPCAM_ERR_INVALID_ARG, "friendly_name must not be empty");
    if (std::strlen(d->friendly_name) > 200) return fail(SHARPCAM_ERR_INVALID_ARG, "friendly_name is longer than 200 bytes");
    out.name = d->friendly_name;
    out.manufacturer = d->manufacturer ? d->manufacturer : "";
    return SHARPCAM_OK;
}

void copy_text(char* dst, size_t cap, const char* src) {
    std::snprintf(dst, cap, "%s", src);
}

template <class F>
sharpcam_result guarded(F&& f) {
    try {
        return f();
    } catch (const std::exception& e) {
        return fail(SHARPCAM_ERR_FAILED, "internal error: %s", e.what());
    } catch (...) {
        return fail(SHARPCAM_ERR_FAILED, "internal error");
    }
}

}  // namespace

extern "C" {

SHARPCAM_API uint32_t SHARPCAM_CALL sharpcam_abi_version(void) { return SHARPCAM_ABI_VERSION; }

SHARPCAM_API const char* SHARPCAM_CALL sharpcam_result_name(sharpcam_result r) {
    switch (r) {
        case SHARPCAM_OK: return "SHARPCAM_OK";
        case SHARPCAM_ERR_INVALID_ARG: return "SHARPCAM_ERR_INVALID_ARG";
        case SHARPCAM_ERR_ABI_MISMATCH: return "SHARPCAM_ERR_ABI_MISMATCH";
        case SHARPCAM_ERR_UNSUPPORTED_OS: return "SHARPCAM_ERR_UNSUPPORTED_OS";
        case SHARPCAM_ERR_NO_BACKEND: return "SHARPCAM_ERR_NO_BACKEND";
        case SHARPCAM_ERR_NOT_INSTALLED: return "SHARPCAM_ERR_NOT_INSTALLED";
        case SHARPCAM_ERR_UPDATE_REQUIRED: return "SHARPCAM_ERR_UPDATE_REQUIRED";
        case SHARPCAM_ERR_ACCESS_DENIED: return "SHARPCAM_ERR_ACCESS_DENIED";
        case SHARPCAM_ERR_BUSY: return "SHARPCAM_ERR_BUSY";
        case SHARPCAM_ERR_FAILED: return "SHARPCAM_ERR_FAILED";
    }
    return "SHARPCAM_ERR_UNKNOWN";
}

SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_probe(const sharpcam_device_desc* dev, sharpcam_backend backend, sharpcam_info* out) {
    return guarded([&]() -> sharpcam_result {
        sc::clear_error();
        if (!out) return fail(SHARPCAM_ERR_INVALID_ARG, "out is NULL");
        if (out->struct_size < SHARPCAM_STRUCT_SIZE(sharpcam_info)) {
            return fail(SHARPCAM_ERR_ABI_MISMATCH, "sharpcam_info.struct_size %u is smaller than %u", out->struct_size, SHARPCAM_STRUCT_SIZE(sharpcam_info));
        }
        sc::Device device;
        if (auto r = read_device(dev, device); r != SHARPCAM_OK) return r;

        sharpcam_backend resolved;
        if (auto r = sc::platform_resolve_backend(backend, resolved); r != SHARPCAM_OK) return r;

        sharpcam_info info{};
        info.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_info);
        info.backend = resolved;
        copy_text(info.library_version, sizeof(info.library_version), SHARPCAM_VERSION_STRING);
        sharpcam_result r = sc::platform_probe(device, resolved, info);
        // Fill the caller's struct whenever the arguments were valid, also for NOT_INSTALLED and friends.
        const uint32_t caller_size = out->struct_size;
        std::memcpy(out, &info, sizeof(info));
        out->struct_size = caller_size;
        return r;
    });
}

SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_install(const sharpcam_device_desc* dev, sharpcam_backend backend, const char* install_dir) {
    return guarded([&]() -> sharpcam_result {
        sc::clear_error();
        sc::Device device;
        if (auto r = read_device(dev, device); r != SHARPCAM_OK) return r;
        sharpcam_backend resolved;
        if (auto r = sc::platform_resolve_backend(backend, resolved); r != SHARPCAM_OK) return r;
        return sc::platform_install(device, resolved, install_dir ? install_dir : "", "");
    });
}

SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_install_ex(const sharpcam_device_desc* dev, sharpcam_backend backend,
                                                               const sharpcam_install_options* opts) {
    return guarded([&]() -> sharpcam_result {
        sc::clear_error();
        sc::Device device;
        if (auto r = read_device(dev, device); r != SHARPCAM_OK) return r;
        std::string install_dir;
        std::string transport_dir;
        if (opts) {
            if (opts->struct_size < SHARPCAM_STRUCT_SIZE(sharpcam_install_options)) {
                return fail(SHARPCAM_ERR_ABI_MISMATCH, "sharpcam_install_options.struct_size %u is smaller than %u", opts->struct_size,
                            SHARPCAM_STRUCT_SIZE(sharpcam_install_options));
            }
            if (opts->install_dir) install_dir = opts->install_dir;
            if (opts->transport_dir) transport_dir = opts->transport_dir;
        }
        sharpcam_backend resolved;
        if (auto r = sc::platform_resolve_backend(backend, resolved); r != SHARPCAM_OK) return r;
        return sc::platform_install(device, resolved, install_dir, transport_dir);
    });
}

SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_uninstall(const sharpcam_device_desc* dev, sharpcam_backend backend) {
    return guarded([&]() -> sharpcam_result {
        sc::clear_error();
        sc::Device device;
        if (auto r = read_device(dev, device); r != SHARPCAM_OK) return r;
        sharpcam_backend resolved;
        if (auto r = sc::platform_resolve_backend(backend, resolved); r != SHARPCAM_OK) return r;
        return sc::platform_uninstall(device, resolved);
    });
}

SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_create(const sharpcam_config* cfg, sharpcam_handle* out) {
    return guarded([&]() -> sharpcam_result {
        sc::clear_error();
        if (!out) return fail(SHARPCAM_ERR_INVALID_ARG, "out is NULL");
        *out = nullptr;
        if (!cfg) return fail(SHARPCAM_ERR_INVALID_ARG, "config is NULL");
        if (cfg->struct_size < SHARPCAM_STRUCT_SIZE(sharpcam_config)) {
            return fail(SHARPCAM_ERR_ABI_MISMATCH, "sharpcam_config.struct_size %u is smaller than %u", cfg->struct_size, SHARPCAM_STRUCT_SIZE(sharpcam_config));
        }
        sc::Config config;
        if (auto r = read_device(&cfg->device, config.device); r != SHARPCAM_OK) return r;
        if (cfg->width) config.width = cfg->width;
        if (cfg->height) config.height = cfg->height;
        if (cfg->fps_num) config.fps_num = cfg->fps_num;
        if (cfg->fps_den) config.fps_den = cfg->fps_den;
        if (cfg->max_width) config.max_width = cfg->max_width;
        if (cfg->max_height) config.max_height = cfg->max_height;
        auto even = [](uint32_t v) { return v >= 2 && (v & 1) == 0; };
        if (!even(config.width) || !even(config.height) || !even(config.max_width) || !even(config.max_height)) {
            return fail(SHARPCAM_ERR_INVALID_ARG, "width, height, max_width and max_height must be even and non zero");
        }
        if (config.width > config.max_width || config.height > config.max_height) {
            return fail(SHARPCAM_ERR_INVALID_ARG, "width/height exceed max_width/max_height");
        }
        if (config.fps_num > 240 * config.fps_den) return fail(SHARPCAM_ERR_INVALID_ARG, "frame rate above 240 fps");

        sharpcam_backend resolved;
        if (auto r = sc::platform_resolve_backend(cfg->backend, resolved); r != SHARPCAM_OK) return r;

        std::unique_ptr<sc::Backend> backend;
        if (auto r = sc::platform_create(config, resolved, backend); r != SHARPCAM_OK) return r;

        auto* h = new sharpcam_handle_s();
        h->backend = std::move(backend);
        *out = h;
        return SHARPCAM_OK;
    });
}

SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_start(sharpcam_handle h) {
    sc::clear_error();
    if (!h) return fail(SHARPCAM_ERR_INVALID_ARG, "handle is NULL");
    sharpcam_result r = guarded([&]() -> sharpcam_result {
        std::lock_guard<std::mutex> lock(h->control);
        return h->backend->start();
    });
    remember(h, r);
    return r;
}

SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_stop(sharpcam_handle h) {
    sc::clear_error();
    if (!h) return fail(SHARPCAM_ERR_INVALID_ARG, "handle is NULL");
    sharpcam_result r = guarded([&]() -> sharpcam_result {
        std::lock_guard<std::mutex> lock(h->control);
        return h->backend->stop();
    });
    remember(h, r);
    return r;
}

SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_rename(sharpcam_handle h, const char* new_friendly_name) {
    sc::clear_error();
    if (!h) return fail(SHARPCAM_ERR_INVALID_ARG, "handle is NULL");
    sharpcam_result r = guarded([&]() -> sharpcam_result {
        if (!new_friendly_name || !new_friendly_name[0]) return fail(SHARPCAM_ERR_INVALID_ARG, "new_friendly_name must not be empty");
        if (std::strlen(new_friendly_name) > 200) return fail(SHARPCAM_ERR_INVALID_ARG, "new_friendly_name is longer than 200 bytes");
        std::lock_guard<std::mutex> lock(h->control);
        return h->backend->rename(new_friendly_name);
    });
    remember(h, r);
    return r;
}

SHARPCAM_API sharpcam_result SHARPCAM_CALL sharpcam_push_frame(sharpcam_handle h, const sharpcam_frame* frame) {
    sc::clear_error();
    if (!h) return fail(SHARPCAM_ERR_INVALID_ARG, "handle is NULL");
    sharpcam_result r = guarded([&]() -> sharpcam_result {
        if (!frame) return fail(SHARPCAM_ERR_INVALID_ARG, "frame is NULL");
        if (frame->struct_size < SHARPCAM_STRUCT_SIZE(sharpcam_frame)) {
            return fail(SHARPCAM_ERR_ABI_MISMATCH, "sharpcam_frame.struct_size %u is smaller than %u", frame->struct_size, SHARPCAM_STRUCT_SIZE(sharpcam_frame));
        }
        return h->backend->push(*frame);
    });
    remember(h, r);
    return r;
}

SHARPCAM_API uint32_t SHARPCAM_CALL sharpcam_client_count(sharpcam_handle h) {
    if (!h) return 0;
    try {
        return h->backend->client_count();
    } catch (...) {
        return 0;
    }
}

SHARPCAM_API void SHARPCAM_CALL sharpcam_destroy(sharpcam_handle h) {
    if (!h) return;
    try {
        h->backend.reset();
    } catch (...) {
    }
    delete h;
}

SHARPCAM_API size_t SHARPCAM_CALL sharpcam_last_error(sharpcam_handle h, char* buf, size_t buf_len) {
    std::string msg;
    if (h) {
        std::lock_guard<std::mutex> lock(h->err_mutex);
        msg = h->err;
    } else {
        msg = sc::get_error();
    }
    if (buf && buf_len) {
        size_t n = msg.size() < buf_len - 1 ? msg.size() : buf_len - 1;
        std::memcpy(buf, msg.data(), n);
        buf[n] = '\0';
    }
    return msg.size();
}

}  // extern "C"
