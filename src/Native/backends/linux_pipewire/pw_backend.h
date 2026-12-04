#pragma once

#include <memory>

#include "backend.h"

namespace sc {

// Loads libpipewire-0.3.so.0 and checks that a PipeWire daemon answers. NO_BACKEND with the reason when not.
sharpcam_result pw_probe();

std::unique_ptr<Backend> make_pw_backend(const Config& cfg, sharpcam_result& result);

}  // namespace sc
