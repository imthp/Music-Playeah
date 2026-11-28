#include "core/audio/output.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#include <miniaudio.h>  // implementation is compiled once, in miniaudio_impl.cpp

#include "core/audio/renderer.hpp"

namespace mp::core::audio {

namespace {

// UTF-16 (WASAPI endpoint ids are wchar_t on Windows) to UTF-8, surrogate pairs included.
template <typename Char>
std::string utf16ToUtf8(const Char* s, std::size_t max) {
    std::string out;
    for (std::size_t i = 0; i < max && s[i] != 0; ++i) {
        std::uint32_t c = static_cast<std::uint32_t>(s[i]) & 0xFFFFu;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < max) {
            const std::uint32_t lo = static_cast<std::uint32_t>(s[i + 1]) & 0xFFFFu;
            if (lo >= 0xDC00 && lo < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                ++i;
            }
        }
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::string toHex(const void* p, std::size_t n) {
    static const char* digits = "0123456789abcdef";
    const auto* b = static_cast<const std::uint8_t*>(p);
    std::string s;
    s.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        s += digits[b[i] >> 4];
        s += digits[b[i] & 15];
    }
    return s;
}

// The id we store for a device (D107): readable for WASAPI so the exclusive backend can open the same endpoint.
std::string encodeId(ma_backend backend, const ma_device_id& id) {
#ifdef MA_SUPPORT_WASAPI
    if (backend == ma_backend_wasapi) {
        return "wasapi:" + utf16ToUtf8(id.wasapi, sizeof(id.wasapi) / sizeof(id.wasapi[0]));
    }
#else
    (void)backend;
#endif
    // Trailing zero bytes are not part of the id: keeps it short and stable.
    std::size_t n = sizeof(ma_device_id);
    const auto* b = reinterpret_cast<const std::uint8_t*>(&id);
    while (n > 0 && b[n - 1] == 0) --n;
    return "ma:" + toHex(&id, n);
}

const char* backendName(ma_backend b) {
    switch (b) {
        case ma_backend_wasapi: return "WASAPI shared";
        case ma_backend_dsound: return "DirectSound";
        case ma_backend_coreaudio: return "CoreAudio";
        case ma_backend_pulseaudio: return "PulseAudio";
        case ma_backend_alsa: return "ALSA";
        case ma_backend_jack: return "JACK";
        case ma_backend_null: return "null";
        default: return "shared";
    }
}

}  // namespace

struct AudioOutput::Impl {
    bool nullDevice = false;
    ma_context context{};
    ma_device device{};
    bool contextOpened = false;
    bool opened = false;
    std::atomic<Renderer*> renderer{nullptr};
    std::atomic<bool> lost{false};
    std::atomic<bool> stopping{false};

    static void callback(ma_device* device, void* output, const void* /*input*/, ma_uint32 frames) {
        auto* self = static_cast<Impl*>(device->pUserData);
        auto* out = static_cast<float*>(output);
        if (Renderer* r = self->renderer.load(std::memory_order_acquire)) {
            r->render(out, frames);
        } else {
            std::memset(out, 0, sizeof(float) * frames * device->playback.channels);
        }
    }

    static void notification(const ma_device_notification* n) {
        auto* self = static_cast<Impl*>(n->pDevice->pUserData);
        // "Stopped" without us asking: the device went away. (Default-device changes are rerouted by miniaudio.)
        if (n->type == ma_device_notification_type_stopped && !self->stopping.load()) {
            self->lost.store(true);
        }
    }

    bool ensureContext(std::string& error) {
        if (contextOpened) {
            return true;
        }
        ma_result r;
        if (nullDevice) {
            const ma_backend backends[] = {ma_backend_null};
            r = ma_context_init(backends, 1, nullptr, &context);
        } else {
            r = ma_context_init(nullptr, 0, nullptr, &context);
        }
        if (r != MA_SUCCESS) {
            error = std::string("Can't create audio context: ") + ma_result_description(r);
            return false;
        }
        contextOpened = true;
        return true;
    }
};

AudioOutput::AudioOutput(bool nullDevice) : d_(std::make_unique<Impl>()) { d_->nullDevice = nullDevice; }
AudioOutput::~AudioOutput() {
    close();
    if (d_->contextOpened) {
        ma_context_uninit(&d_->context);
    }
}

bool AudioOutput::open(const OutputRequest& request, OutputFormat& actual, std::string& error) {
    close();
    if (request.exclusive) {
        error = "Exclusive mode is not available through this output";
        return false;
    }
    if (!d_->ensureContext(error)) {
        return false;
    }

    // Find the chosen device by its stored id (D107).
    ma_device_id chosen{};
    bool haveChosen = false;
    if (!request.deviceId.empty()) {
        ma_device_info* infos = nullptr;
        ma_uint32 count = 0;
        if (ma_context_get_devices(&d_->context, &infos, &count, nullptr, nullptr) == MA_SUCCESS) {
            for (ma_uint32 i = 0; i < count; ++i) {
                if (encodeId(d_->context.backend, infos[i].id) == request.deviceId) {
                    chosen = infos[i].id;
                    haveChosen = true;
                    break;
                }
            }
        }
    }

    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.playback.pDeviceID = haveChosen ? &chosen : nullptr;
    config.sampleRate = 0;  // 0 = the device's own rate: no resampling in the OS mixer
    config.dataCallback = &Impl::callback;
    config.notificationCallback = &Impl::notification;
    config.pUserData = d_.get();
    config.performanceProfile = ma_performance_profile_low_latency;

    const ma_result r = ma_device_init(&d_->context, &config, &d_->device);
    if (r != MA_SUCCESS) {
        error = std::string("Can't open audio device: ") + ma_result_description(r);
        return false;
    }
    d_->opened = true;
    d_->lost.store(false);

    actual = {};
    actual.sampleRate = static_cast<int>(d_->device.sampleRate);
    actual.channels = static_cast<int>(d_->device.playback.channels);
    actual.format = SampleFormat::F32;
    actual.validBits = 32;
    actual.exclusive = false;
    char name[MA_MAX_DEVICE_NAME_LENGTH + 1] = {};
    ma_device_get_name(&d_->device, ma_device_type_playback, name, sizeof(name), nullptr);
    actual.deviceName = name;
    actual.api = backendName(d_->context.backend);
    if (!request.deviceId.empty() && !haveChosen) {
        error = "The chosen output device was not found; using the default device";  // a note, not a failure
    }
    return true;
}

bool AudioOutput::start(Renderer& renderer, std::string& error) {
    if (!d_->opened) {
        error = "Audio device not open";
        return false;
    }
    d_->renderer.store(&renderer, std::memory_order_release);
    const ma_result r = ma_device_start(&d_->device);
    if (r != MA_SUCCESS) {
        error = std::string("Can't start audio device: ") + ma_result_description(r);
        return false;
    }
    return true;
}

void AudioOutput::close() {
    if (d_->opened) {
        d_->stopping.store(true);
        ma_device_uninit(&d_->device);  // stops the callback and waits for it to return
        d_->stopping.store(false);
        d_->opened = false;
    }
    d_->renderer.store(nullptr, std::memory_order_release);
}

bool AudioOutput::lost() const { return d_->lost.load(); }

std::vector<OutputDevice> AudioOutput::listDevices(std::string& error) {
    std::vector<OutputDevice> out;
    ma_context context;
    const ma_result r = ma_context_init(nullptr, 0, nullptr, &context);
    if (r != MA_SUCCESS) {
        error = std::string("Can't create audio context: ") + ma_result_description(r);
        return out;
    }
    ma_device_info* infos = nullptr;
    ma_uint32 count = 0;
    if (ma_context_get_devices(&context, &infos, &count, nullptr, nullptr) == MA_SUCCESS) {
        for (ma_uint32 i = 0; i < count; ++i) {
            OutputDevice d{encodeId(context.backend, infos[i].id), infos[i].name, infos[i].isDefault != 0};
            if (d.isDefault) {
                out.insert(out.begin(), std::move(d));
            } else {
                out.push_back(std::move(d));
            }
        }
    } else {
        error = "Can't list audio devices";
    }
    ma_context_uninit(&context);
    return out;
}

// -------------------------------------------------------------------- shared helper

void renderInto(Renderer& renderer, void* out, std::size_t frames, std::size_t channels, SampleFormat f,
                float* scratch, std::size_t scratchFrames) noexcept {
    if (f == SampleFormat::F32) {
        renderer.render(static_cast<float*>(out), frames);
        return;
    }
    auto* bytes = static_cast<std::uint8_t*>(out);
    const std::size_t frameBytes = channels * static_cast<std::size_t>(bytesPerSample(f));
    std::size_t done = 0;
    while (done < frames) {
        const std::size_t n = std::min(scratchFrames, frames - done);
        renderer.render(scratch, n);
        convertFloat(scratch, n * channels, f, bytes + done * frameBytes);
        done += n;
    }
}

}  // namespace mp::core::audio
