// Linux backend: a PipeWire "Video/Source" node created in user space. libpipewire-0.3.so.0 is loaded with dlopen, so
// the library builds and loads on machines without PipeWire and then fails cleanly with SHARPCAM_ERR_NO_BACKEND.
// The headers are only used for types, inline helpers (SPA pod builder, loop utils) and constants; no symbol of
// libpipewire is linked.
#include "pw_backend.h"

#include <dlfcn.h>
#include <time.h>

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>

#include "error.h"
#include "pixel.h"

namespace sc {

namespace {

// ---- the slice of libpipewire we use --------------------------------------------------------------------------------

struct PwApi {
    void* lib = nullptr;
    decltype(&::pw_init) init = nullptr;
    decltype(&::pw_get_library_version) library_version = nullptr;
    decltype(&::pw_loop_new) loop_new = nullptr;
    decltype(&::pw_loop_destroy) loop_destroy = nullptr;
    decltype(&::pw_context_new) context_new = nullptr;
    decltype(&::pw_context_connect) context_connect = nullptr;
    decltype(&::pw_context_destroy) context_destroy = nullptr;
    decltype(&::pw_core_disconnect) core_disconnect = nullptr;
    decltype(&::pw_thread_loop_new) tl_new = nullptr;
    decltype(&::pw_thread_loop_destroy) tl_destroy = nullptr;
    decltype(&::pw_thread_loop_start) tl_start = nullptr;
    decltype(&::pw_thread_loop_stop) tl_stop = nullptr;
    decltype(&::pw_thread_loop_lock) tl_lock = nullptr;
    decltype(&::pw_thread_loop_unlock) tl_unlock = nullptr;
    decltype(&::pw_thread_loop_get_loop) tl_get_loop = nullptr;
    decltype(&::pw_properties_new) props_new = nullptr;
    decltype(&::pw_properties_set) props_set = nullptr;
    decltype(&::pw_stream_new_simple) stream_new = nullptr;
    decltype(&::pw_stream_destroy) stream_destroy = nullptr;
    decltype(&::pw_stream_connect) stream_connect = nullptr;
    decltype(&::pw_stream_disconnect) stream_disconnect = nullptr;
    decltype(&::pw_stream_dequeue_buffer) stream_dequeue = nullptr;
    decltype(&::pw_stream_queue_buffer) stream_queue = nullptr;
    decltype(&::pw_stream_update_params) stream_update_params = nullptr;
    decltype(&::pw_stream_update_properties) stream_update_properties = nullptr;
    decltype(&::pw_stream_trigger_process) stream_trigger = nullptr;
};

// Loads the library once it succeeded; a failure is retried on the next call (PipeWire may be installed meanwhile).
const PwApi* load_api(std::string& error) {
    static std::mutex mutex;
    static PwApi api;
    static bool loaded = false;
    std::lock_guard<std::mutex> lock(mutex);
    if (loaded) return &api;

    void* lib = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        const char* why = dlerror();
        error = std::string("libpipewire-0.3.so.0 could not be loaded (is PipeWire installed?): ") + (why ? why : "unknown error");
        return nullptr;
    }
    PwApi next;
    next.lib = lib;
    const char* missing = nullptr;
#define SC_LOAD(member, symbol)                                                     \
    do {                                                                            \
        next.member = reinterpret_cast<decltype(next.member)>(dlsym(lib, #symbol)); \
        if (!next.member && !missing) missing = #symbol;                            \
    } while (0)
    SC_LOAD(init, pw_init);
    SC_LOAD(library_version, pw_get_library_version);
    SC_LOAD(loop_new, pw_loop_new);
    SC_LOAD(loop_destroy, pw_loop_destroy);
    SC_LOAD(context_new, pw_context_new);
    SC_LOAD(context_connect, pw_context_connect);
    SC_LOAD(context_destroy, pw_context_destroy);
    SC_LOAD(core_disconnect, pw_core_disconnect);
    SC_LOAD(tl_new, pw_thread_loop_new);
    SC_LOAD(tl_destroy, pw_thread_loop_destroy);
    SC_LOAD(tl_start, pw_thread_loop_start);
    SC_LOAD(tl_stop, pw_thread_loop_stop);
    SC_LOAD(tl_lock, pw_thread_loop_lock);
    SC_LOAD(tl_unlock, pw_thread_loop_unlock);
    SC_LOAD(tl_get_loop, pw_thread_loop_get_loop);
    SC_LOAD(props_new, pw_properties_new);
    SC_LOAD(props_set, pw_properties_set);
    SC_LOAD(stream_new, pw_stream_new_simple);
    SC_LOAD(stream_destroy, pw_stream_destroy);
    SC_LOAD(stream_connect, pw_stream_connect);
    SC_LOAD(stream_disconnect, pw_stream_disconnect);
    SC_LOAD(stream_dequeue, pw_stream_dequeue_buffer);
    SC_LOAD(stream_queue, pw_stream_queue_buffer);
    SC_LOAD(stream_update_params, pw_stream_update_params);
    SC_LOAD(stream_update_properties, pw_stream_update_properties);
    SC_LOAD(stream_trigger, pw_stream_trigger_process);
#undef SC_LOAD
    if (missing) {
        error = std::string("the installed PipeWire is too old, symbol ") + missing + " is missing (0.3.50 or newer is required)";
        dlclose(lib);
        return nullptr;
    }
    next.init(nullptr, nullptr);
    api = next;
    loaded = true;
    return &api;
}

// ---- the stream ---------------------------------------------------------------------------------------------------

class PwBackend final : public Backend {
public:
    PwBackend(const PwApi* api, const Config& cfg) : api_(api), cfg_(cfg), name_(cfg.device.name) {
        // Until the first frame arrives consumers get black.
        const size_t frame_bytes = pix::nv12_size(cfg_.width, cfg_.height);
        latest_.resize(frame_bytes);
        staging_.resize(frame_bytes);
        pix::nv12_black(latest_.data(), cfg_.width, latest_.data() + static_cast<size_t>(cfg_.width) * cfg_.height, cfg_.width, cfg_.width, cfg_.height);
        std::memset(&events_, 0, sizeof(events_));
        events_.version = PW_VERSION_STREAM_EVENTS;
        events_.state_changed = &PwBackend::on_state_changed;
        events_.param_changed = &PwBackend::on_param_changed;
        events_.process = &PwBackend::on_process;
    }
    ~PwBackend() override { stop(); }

    sharpcam_result start() override {
        if (loop_) return SHARPCAM_OK;

        loop_ = api_->tl_new("sharpcam", nullptr);
        if (!loop_) return fail(SHARPCAM_ERR_FAILED, "pw_thread_loop_new failed");
        if (api_->tl_start(loop_) != 0) {
            api_->tl_destroy(loop_);
            loop_ = nullptr;
            return fail(SHARPCAM_ERR_FAILED, "pw_thread_loop_start failed");
        }

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            state_ = PW_STREAM_STATE_UNCONNECTED;
            error_.clear();
        }

        api_->tl_lock(loop_);
        pw_properties* props = api_->props_new(nullptr, nullptr);  // empty list: NULL key + NULL sentinel
        const std::string node_name = "sharpcam." + cfg_.device.id;
        api_->props_set(props, PW_KEY_MEDIA_CLASS, "Video/Source");
        api_->props_set(props, PW_KEY_MEDIA_TYPE, "Video");
        api_->props_set(props, PW_KEY_MEDIA_CATEGORY, "Capture");
        api_->props_set(props, PW_KEY_MEDIA_ROLE, "Camera");
        api_->props_set(props, PW_KEY_NODE_NAME, node_name.c_str());
        api_->props_set(props, PW_KEY_NODE_DESCRIPTION, name_.c_str());
        api_->props_set(props, PW_KEY_NODE_NICK, name_.c_str());
        api_->props_set(props, PW_KEY_NODE_VIRTUAL, "true");
        api_->props_set(props, PW_KEY_APP_NAME, "SharpCam");
        if (!cfg_.device.manufacturer.empty()) api_->props_set(props, PW_KEY_DEVICE_VENDOR_NAME, cfg_.device.manufacturer.c_str());

        stream_ = api_->stream_new(api_->tl_get_loop(loop_), node_name.c_str(), props, &events_, this);
        if (!stream_) {
            api_->tl_unlock(loop_);
            teardown();
            return fail(SHARPCAM_ERR_FAILED, "pw_stream_new_simple failed");
        }

        uint8_t pod_buffer[1024];
        spa_pod_builder builder;
        spa_pod_builder_init(&builder, pod_buffer, sizeof(pod_buffer));
        spa_video_info_raw info;
        std::memset(&info, 0, sizeof(info));
        info.format = SPA_VIDEO_FORMAT_NV12;
        info.size = spa_rectangle{cfg_.width, cfg_.height};
        info.framerate = spa_fraction{cfg_.fps_num, cfg_.fps_den};
        const spa_pod* params[1];
        params[0] = spa_format_video_raw_build(&builder, SPA_PARAM_EnumFormat, &info);

        int rc = api_->stream_connect(stream_, PW_DIRECTION_OUTPUT, PW_ID_ANY, static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS), params, 1);
        if (rc < 0) {
            api_->tl_unlock(loop_);
            teardown();
            return fail(SHARPCAM_ERR_NO_BACKEND, "cannot connect the PipeWire stream: %s", std::strerror(-rc));
        }
        api_->tl_unlock(loop_);

        // Wait until the daemon accepted the node.
        {
            std::unique_lock<std::mutex> lock(state_mutex_);
            const bool settled = state_cv_.wait_for(lock, std::chrono::seconds(5), [&] { return state_ == PW_STREAM_STATE_PAUSED || state_ == PW_STREAM_STATE_STREAMING || state_ == PW_STREAM_STATE_ERROR; });
            if (!settled || state_ == PW_STREAM_STATE_ERROR) {
                const std::string why = !settled ? "timed out waiting for the PipeWire daemon" : error_;
                lock.unlock();
                teardown();
                return fail(SHARPCAM_ERR_NO_BACKEND, "PipeWire refused the camera node: %s", why.c_str());
            }
        }

        // The node drives the graph: one cycle per frame.
        api_->tl_lock(loop_);
        pw_loop* loop = api_->tl_get_loop(loop_);
        timer_ = pw_loop_add_timer(loop, &PwBackend::on_timer, this);
        timespec first{0, 1};
        const uint64_t interval_ns = 1000000000ull * cfg_.fps_den / cfg_.fps_num;
        timespec interval{static_cast<time_t>(interval_ns / 1000000000ull), static_cast<long>(interval_ns % 1000000000ull)};
        pw_loop_update_timer(loop, timer_, &first, &interval, false);
        api_->tl_unlock(loop_);
        return SHARPCAM_OK;
    }

    sharpcam_result stop() override {
        teardown();
        return SHARPCAM_OK;
    }

    sharpcam_result rename(const std::string& new_name) override {
        name_ = new_name;
        if (!loop_ || !stream_) return SHARPCAM_OK;  // applied when the node is created
        spa_dict_item items[2] = {SPA_DICT_ITEM_INIT(PW_KEY_NODE_DESCRIPTION, new_name.c_str()), SPA_DICT_ITEM_INIT(PW_KEY_NODE_NICK, new_name.c_str())};
        spa_dict dict = SPA_DICT_INIT(items, 2);
        api_->tl_lock(loop_);
        api_->stream_update_properties(stream_, &dict);
        api_->tl_unlock(loop_);
        return SHARPCAM_OK;
    }

    sharpcam_result push(const sharpcam_frame& f) override {
        if (const char* why = pix::validate_frame(f)) return fail(SHARPCAM_ERR_INVALID_ARG, "%s", why);
        if (f.width > cfg_.max_width || f.height > cfg_.max_height) {
            return fail(SHARPCAM_ERR_INVALID_ARG, "frame %ux%u is larger than the configured maximum %ux%u", f.width, f.height, cfg_.max_width, cfg_.max_height);
        }
        std::lock_guard<std::mutex> push_lock(push_mutex_);
        scratch_.resize(pix::nv12_size(f.width, f.height));
        uint8_t* y = scratch_.data();
        uint8_t* uv = y + static_cast<size_t>(f.width) * f.height;
        pix::to_nv12(f, y, f.width, uv, f.width);

        // Convert and scale completely off frame_mutex_ into staging_, then swap pointers in O(1)
        // so PipeWire's realtime process callback never blocks behind pixel conversion or scaling.
        pix::Nv12View src{y, f.width, uv, f.width, f.width, f.height};
        pix::Nv12Target dst{staging_.data(), cfg_.width, staging_.data() + static_cast<size_t>(cfg_.width) * cfg_.height, cfg_.width, cfg_.width, cfg_.height};
        pix::nv12_fit(src, dst);

        std::lock_guard<std::mutex> frame_lock(frame_mutex_);
        latest_.swap(staging_);
        return SHARPCAM_OK;
    }

    // PipeWire does not tell a producer how many consumers are linked; STREAMING means at least one is pulling.
    uint32_t client_count() override {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return state_ == PW_STREAM_STATE_STREAMING ? 1 : 0;
    }

private:
    void teardown() {
        if (!loop_) return;
        api_->tl_lock(loop_);
        if (timer_) {
            pw_loop_destroy_source(api_->tl_get_loop(loop_), timer_);
            timer_ = nullptr;
        }
        if (stream_) {
            api_->stream_destroy(stream_);
            stream_ = nullptr;
        }
        api_->tl_unlock(loop_);
        api_->tl_stop(loop_);
        api_->tl_destroy(loop_);
        loop_ = nullptr;
        std::lock_guard<std::mutex> lock(state_mutex_);
        state_ = PW_STREAM_STATE_UNCONNECTED;
    }

    // ---- callbacks, all on the PipeWire thread loop ---------------------------------------------------------------

    static void on_state_changed(void* data, pw_stream_state, pw_stream_state state, const char* error) {
        auto* self = static_cast<PwBackend*>(data);
        {
            std::lock_guard<std::mutex> lock(self->state_mutex_);
            self->state_ = state;
            if (state == PW_STREAM_STATE_ERROR) self->error_ = error ? error : "unknown error";
        }
        self->state_cv_.notify_all();
    }

    static void on_param_changed(void* data, uint32_t id, const spa_pod* param) {
        auto* self = static_cast<PwBackend*>(data);
        if (!param || id != SPA_PARAM_Format) return;
        const int frame_size = static_cast<int>(pix::nv12_size(self->cfg_.width, self->cfg_.height));
        uint8_t pod_buffer[512];
        spa_pod_builder builder;
        spa_pod_builder_init(&builder, pod_buffer, sizeof(pod_buffer));
        const spa_pod* params[1];
        params[0] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
            &builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(8, 2, 16),
            SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1), SPA_PARAM_BUFFERS_size, SPA_POD_Int(frame_size), SPA_PARAM_BUFFERS_stride,
            SPA_POD_Int(static_cast<int>(self->cfg_.width)), SPA_PARAM_BUFFERS_align, SPA_POD_Int(16)));
        self->api_->stream_update_params(self->stream_, params, 1);
    }

    static void on_timer(void* data, uint64_t) {
        auto* self = static_cast<PwBackend*>(data);
        if (self->stream_) self->api_->stream_trigger(self->stream_);
    }

    static void on_process(void* data) {
        auto* self = static_cast<PwBackend*>(data);
        pw_buffer* b = self->api_->stream_dequeue(self->stream_);
        if (!b) return;  // no consumer buffer available this cycle
        spa_data& d = b->buffer->datas[0];
        const size_t size = pix::nv12_size(self->cfg_.width, self->cfg_.height);
        if (d.data && d.maxsize >= size && d.chunk) {
            {
                std::lock_guard<std::mutex> lock(self->frame_mutex_);
                std::memcpy(d.data, self->latest_.data(), size);  // the latched frame, repeated every cycle
            }
            d.chunk->offset = 0;
            d.chunk->size = static_cast<uint32_t>(size);
            d.chunk->stride = static_cast<int32_t>(self->cfg_.width);
        }
        self->api_->stream_queue(self->stream_, b);
    }

    const PwApi* api_;
    Config cfg_;
    std::string name_;

    pw_thread_loop* loop_ = nullptr;
    pw_stream* stream_ = nullptr;
    spa_source* timer_ = nullptr;
    pw_stream_events events_;

    std::mutex state_mutex_;
    std::condition_variable state_cv_;
    pw_stream_state state_ = PW_STREAM_STATE_UNCONNECTED;
    std::string error_;

    std::mutex push_mutex_;
    std::vector<uint8_t> scratch_;
    std::vector<uint8_t> staging_;
    std::mutex frame_mutex_;
    std::vector<uint8_t> latest_;
};

}  // namespace

sharpcam_result pw_probe() {
    std::string error;
    const PwApi* api = load_api(error);
    if (!api) return fail(SHARPCAM_ERR_NO_BACKEND, "%s", error.c_str());

    // The library is there; is a daemon answering?
    pw_loop* loop = api->loop_new(nullptr);
    if (!loop) return fail(SHARPCAM_ERR_NO_BACKEND, "pw_loop_new failed");
    pw_context* context = api->context_new(loop, nullptr, 0);
    if (!context) {
        api->loop_destroy(loop);
        return fail(SHARPCAM_ERR_NO_BACKEND, "pw_context_new failed");
    }
    errno = 0;
    pw_core* core = api->context_connect(context, nullptr, 0);
    const int err = errno;
    if (core) api->core_disconnect(core);
    api->context_destroy(context);
    api->loop_destroy(loop);
    if (!core) {
        const char* runtime = std::getenv("XDG_RUNTIME_DIR");
        return fail(SHARPCAM_ERR_NO_BACKEND, "no PipeWire daemon is reachable: %s (XDG_RUNTIME_DIR=%s)", err ? std::strerror(err) : "connect failed",
                    runtime ? runtime : "unset");
    }
    return SHARPCAM_OK;
}

std::unique_ptr<Backend> make_pw_backend(const Config& cfg, sharpcam_result& result) {
    std::string error;
    const PwApi* api = load_api(error);
    if (!api) {
        result = fail(SHARPCAM_ERR_NO_BACKEND, "%s", error.c_str());
        return nullptr;
    }
    result = SHARPCAM_OK;
    return std::make_unique<PwBackend>(api, cfg);
}

}  // namespace sc
