#include "frame_feeder.h"

#include "pixel.h"

namespace sc {

void FrameFeeder::reconnect_if_needed() {
    const auto now = std::chrono::steady_clock::now();
    const bool needed = !reader_ || reader_->producer_closed();
    if (!needed || now - last_try_ < std::chrono::milliseconds(500)) return;
    last_try_ = now;

    auto candidate = std::make_unique<shm::Reader>();
    if (candidate->open(dir_, uuid_) != 0 || candidate->producer_closed()) return;
    scratch_.assign(static_cast<size_t>(candidate->header()->slot_capacity), 0);
    last_frame_id_ = 0;
    reader_ = std::move(candidate);
}

bool FrameFeeder::producer_defaults(uint32_t& w, uint32_t& h, uint32_t& fps_num, uint32_t& fps_den) {
    reconnect_if_needed();
    if (!reader_ || !reader_->header()) return false;
    const shm::Header* hdr = reader_->header();
    w = hdr->def_width;
    h = hdr->def_height;
    fps_num = hdr->fps_num;
    fps_den = hdr->fps_den;
    return w >= 2 && h >= 2 && fps_num > 0 && fps_den > 0;
}

void FrameFeeder::close() {
    reader_.reset();
    last_try_ = {};
    last_frame_id_ = 0;
}

const uint8_t* FrameFeeder::get(uint32_t w, uint32_t h) {
    reconnect_if_needed();

    bool dirty = composed_.empty() || composed_w_ != w || composed_h_ != h;
    if (reader_) {
        shm::FrameInfo info;
        if (reader_->poll(scratch_.data(), scratch_.size(), info, last_frame_id_) == shm::Reader::Poll::NewFrame) {
            src_ = info;
            have_frame_ = true;
            dirty = true;
        }
    }
    if (dirty) {
        composed_w_ = w;
        composed_h_ = h;
        composed_.resize(pix::nv12_size(w, h));
        pix::Nv12Target dst{composed_.data(), w, composed_.data() + static_cast<size_t>(w) * h, w, w, h};
        if (have_frame_) {
            pix::Nv12View src{scratch_.data(), src_.stride_y, scratch_.data() + static_cast<size_t>(src_.stride_y) * src_.height, src_.stride_uv, src_.width, src_.height};
            pix::nv12_fit(src, dst);
        } else {
            pix::nv12_black(dst.y, dst.y_stride, dst.uv, dst.uv_stride, w, h);
        }
    }
    return composed_.data();
}

}  // namespace sc
