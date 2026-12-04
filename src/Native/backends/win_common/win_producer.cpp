#include "win_producer.h"

#include "error.h"
#include "pixel.h"
#include "winutil.h"

namespace sc {

sharpcam_result WinBackendBase::init_transport(const Config& cfg) {
    cfg_ = cfg;
    wuuid_ = win::widen(cfg.device.id);
    if (!shm::current_user_sid(sid_)) return fail(SHARPCAM_ERR_FAILED, "cannot determine the current user's SID");

    std::wstring dir;
    if (auto r = shm::ensure_user_dir(dir, shm::device_base_dir(wuuid_)); r != SHARPCAM_OK) return r;

    shm::Params params;
    params.max_width = cfg.max_width;
    params.max_height = cfg.max_height;
    params.def_width = cfg.width;
    params.def_height = cfg.height;
    params.fps_num = cfg.fps_num;
    params.fps_den = cfg.fps_den;
    return producer_.create(dir, cfg.device.id, params);
}

sharpcam_result WinBackendBase::push(const sharpcam_frame& f) {
    if (const char* why = pix::validate_frame(f)) return fail(SHARPCAM_ERR_INVALID_ARG, "%s", why);
    if (f.width > cfg_.max_width || f.height > cfg_.max_height) {
        return fail(SHARPCAM_ERR_INVALID_ARG, "frame %ux%u is larger than the configured maximum %ux%u", f.width, f.height, cfg_.max_width,
                    cfg_.max_height);
    }
    std::lock_guard<std::mutex> lock(push_mutex_);
    shm::Producer::Slot slot;
    if (!producer_.begin(f.width, f.height, slot)) return fail(SHARPCAM_ERR_INVALID_ARG, "frame does not fit the shared memory slot");
    pix::to_nv12(f, slot.y, slot.y_stride, slot.uv, slot.uv_stride);
    producer_.commit(slot, static_cast<uint64_t>(f.timestamp_ns ? f.timestamp_ns : win::now_ns()));
    return SHARPCAM_OK;
}

uint32_t WinBackendBase::client_count() { return producer_.count_readers(); }

}  // namespace sc
