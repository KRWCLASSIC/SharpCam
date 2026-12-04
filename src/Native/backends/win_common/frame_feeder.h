// Consumer side of the shared memory transport, used by both the Media Foundation source (inside FrameServer) and
// the DirectShow filter (inside any application): keeps the newest frame, reconnects when the producer restarts, and
// hands out an NV12 image of exactly the size the consumer negotiated.
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "shm.h"

namespace sc {

class FrameFeeder {
public:
    // dir = "%ProgramData%\SharpCam\<sid>" (already validated), uuid = canonical device id.
    FrameFeeder(std::wstring dir, std::wstring uuid) : dir_(std::move(dir)), uuid_(std::move(uuid)) {}

    // The newest frame scaled/letterboxed to w x h as packed NV12 (stride == w); black until the first frame. The
    // returned pointer stays valid until the next call. Call from one thread only.
    const uint8_t* get(uint32_t w, uint32_t h);

    // Size and rate the producer announced (false while no producer is running).
    bool producer_defaults(uint32_t& w, uint32_t& h, uint32_t& fps_num, uint32_t& fps_den);

    // Releases the shared memory reader (and its counted reader slot) until the next get().
    void close();

private:
    void reconnect_if_needed();

    std::wstring dir_;
    std::wstring uuid_;
    std::unique_ptr<shm::Reader> reader_;
    std::chrono::steady_clock::time_point last_try_{};
    std::vector<uint8_t> scratch_;
    uint64_t last_frame_id_ = 0;
    shm::FrameInfo src_{};
    bool have_frame_ = false;
    std::vector<uint8_t> composed_;
    uint32_t composed_w_ = 0;
    uint32_t composed_h_ = 0;
};

}  // namespace sc
