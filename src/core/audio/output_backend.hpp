#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "core/audio/sample_format.hpp"

namespace mp::core::audio {

class Renderer;

// What the engine asks a sound card for (M11, D106).
//   exclusive = false: the system mixer's format (float32 at the device's rate, D5); sampleRate/bits are ignored.
//   exclusive = true:  exactly this rate, channel count and at least `bits` valid bits, or failure. A backend never
//                      converts behind the engine's back: if the device cannot take the format, open() fails and the
//                      engine tries the next candidate (exclusiveCandidates, signal_path.hpp).
struct OutputRequest {
    std::string deviceId;  // "" = the system default
    bool exclusive = false;
    int sampleRate = 0;
    int channels = 2;
    int bits = 0;          // 16, 24 or 32 (exclusive)
};

// What the device was actually opened with.
struct OutputFormat {
    int sampleRate = 0;
    int channels = 0;
    SampleFormat format = SampleFormat::F32;
    int validBits = 32;        // 24 for "24 in 32"
    bool exclusive = false;
    std::string deviceName;
    std::string api;           // "WASAPI", "WASAPI exclusive", "CoreAudio", "PulseAudio", "null", ...
};

// A playback device the user can pick (Settings → Playback).
struct OutputDevice {
    std::string id;   // stable between runs: "wasapi:{endpoint id}" on Windows, "ma:<hex>" elsewhere
    std::string name;
    bool isDefault = false;
};

// A sound card. open() and close() are called from the engine thread only; the backend's own audio thread calls
// Renderer::render and converts the floats to the device format (renderInto). D22: the miniaudio one (core, every
// platform, shared mode) and a WASAPI exclusive one (src/app/platform/win) implement this.
class OutputBackend {
public:
    virtual ~OutputBackend() = default;
    virtual bool open(const OutputRequest& request, OutputFormat& actual, std::string& error) = 0;
    // Starts pulling audio from `renderer`, which must outlive the running device (until close()).
    virtual bool start(Renderer& renderer, std::string& error) = 0;
    // Stops the audio thread (waits for it) and releases the device. Safe to call twice.
    virtual void close() = 0;
    // True once the device went away while running (unplugged, taken by another program). The engine reopens.
    virtual bool lost() const { return false; }
};

// Fills `frames` frames of the device buffer `out` (format `f`, `channels` interleaved) from the renderer, in pieces
// that fit `scratch` (float, preallocated: no allocation in the audio thread). Used by every backend's callback.
void renderInto(Renderer& renderer, void* out, std::size_t frames, std::size_t channels, SampleFormat f,
                float* scratch, std::size_t scratchFrames) noexcept;

}  // namespace mp::core::audio
