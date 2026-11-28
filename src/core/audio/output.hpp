#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/audio/output_backend.hpp"

namespace mp::core::audio {

// The sound card through miniaudio (WASAPI shared mode on Windows, CoreAudio on macOS, PulseAudio/ALSA on Linux).
// Float32 at the device's own rate, so Windows never resamples behind our back (D5). Shared mode only: miniaudio's
// WASAPI exclusive mode always opens the format set in the Windows sound panel and converts to it itself, so it cannot
// switch rates (D106); exclusive output is a separate backend (platform/win).
class AudioOutput : public OutputBackend {
public:
    // nullDevice: miniaudio's silent "null" backend, which runs the callback in real time without a sound card (tests).
    explicit AudioOutput(bool nullDevice = false);
    ~AudioOutput() override;

    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    // request.exclusive must be false. A deviceId that is not found falls back to the default device; `actual`
    // then names the device really used.
    bool open(const OutputRequest& request, OutputFormat& actual, std::string& error) override;
    bool start(Renderer& renderer, std::string& error) override;
    void close() override;
    bool lost() const override;

    // Playback devices, default first. Creates its own short-lived context; call from any thread except the audio one.
    static std::vector<OutputDevice> listDevices(std::string& error);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace mp::core::audio
