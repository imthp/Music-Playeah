#pragma once

#include <memory>

#include "core/audio/output_backend.hpp"

namespace mp::app::platform {

// Bit-perfect output (M11, D106): a sound card opened in exclusive mode at each track's own rate and bit depth, so the
// system mixer and its resampler are bypassed. Windows: WASAPI exclusive (platform/win/wasapi_exclusive_win.cpp).
// Elsewhere: none yet (`create` returns nullptr and the engine stays in shared mode, D22); macOS (CoreAudio hog mode)
// and Linux (ALSA hw) come with their milestones.
std::unique_ptr<core::audio::OutputBackend> createExclusiveOutput();
bool exclusiveOutputAvailable();

}  // namespace mp::app::platform
