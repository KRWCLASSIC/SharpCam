// Producer side shared by both Windows backends: owns the shared memory ring and converts pushed frames into it.
#pragma once

#include <memory>
#include <mutex>
#include <string>

#include "backend.h"
#include "shm.h"

namespace sc {

class WinBackendBase : public Backend {
public:
    sharpcam_result push(const sharpcam_frame& frame) override;
    uint32_t client_count() override;

protected:
    // Creates the per user folder and the shared memory file; frames can be pushed right after.
    sharpcam_result init_transport(const Config& cfg);

    Config cfg_;
    std::wstring sid_;
    std::wstring wuuid_;
    shm::Producer producer_;

private:
    std::mutex push_mutex_;
};

// Backend factories (implemented next to each backend).
std::unique_ptr<Backend> make_mf_backend(const Config& cfg, sharpcam_result& result);
std::unique_ptr<Backend> make_dshow_backend(const Config& cfg, sharpcam_result& result);

}  // namespace sc
