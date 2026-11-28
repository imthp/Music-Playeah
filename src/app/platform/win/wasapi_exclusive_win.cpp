// WASAPI exclusive output (M11, D106). Windows only; the engine reaches it through core::audio::OutputBackend.
//
// The device is opened with exactly the format the engine asks for (rate, channels, bits) or not at all: unlike
// miniaudio's exclusive mode (which always takes the format set in the Windows sound panel and converts to it), nothing
// here converts, so what the engine renders is what the DAC gets. Event-driven: Windows signals an event every period
// and the render thread fills exactly one period (the buffer size), under MMCSS "Pro Audio" priority.
#include "platform/exclusive_output.hpp"

#include <windows.h>

#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "core/audio/renderer.hpp"

using Microsoft::WRL::ComPtr;
using namespace mp::core::audio;

namespace mp::app::platform {

namespace {

// PKEY_Device_FriendlyName, spelled out so no INITGUID / propsys linking is needed.
const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const wchar_t* w) {
    if (w == nullptr || *w == 0) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::string describe(HRESULT hr) {
    switch (hr) {
        case AUDCLNT_E_DEVICE_IN_USE: return "the device is in use by another program in exclusive mode";
        case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED:
            return "exclusive mode is turned off for this device (Windows Sound settings → device → Advanced)";
        case AUDCLNT_E_UNSUPPORTED_FORMAT: return "the device does not take this format";
        case AUDCLNT_E_DEVICE_INVALIDATED: return "the device was removed";
        case AUDCLNT_E_ENDPOINT_CREATE_FAILED: return "the device could not be opened";
        case E_OUTOFMEMORY: return "out of memory";
        default: {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "error 0x%08lX", static_cast<unsigned long>(hr));
            return buf;
        }
    }
}

// COM for the calling thread (the engine thread), once per thread, multithreaded so the render thread can use the
// same objects.
void ensureCom() {
    thread_local const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    (void)hr;  // S_FALSE (already) and RPC_E_CHANGED_MODE (an STA thread) still let us create MTA-agile audio objects
}

WAVEFORMATEXTENSIBLE makeFormat(int rate, int channels, int container, int valid) {
    WAVEFORMATEXTENSIBLE w{};
    w.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    w.Format.nChannels = static_cast<WORD>(channels);
    w.Format.nSamplesPerSec = static_cast<DWORD>(rate);
    w.Format.wBitsPerSample = static_cast<WORD>(container);
    w.Format.nBlockAlign = static_cast<WORD>(channels * container / 8);
    w.Format.nAvgBytesPerSec = w.Format.nSamplesPerSec * w.Format.nBlockAlign;
    w.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    w.Samples.wValidBitsPerSample = static_cast<WORD>(valid);
    switch (channels) {
        case 1: w.dwChannelMask = SPEAKER_FRONT_CENTER; break;
        case 2: w.dwChannelMask = KSAUDIO_SPEAKER_STEREO; break;
        case 4: w.dwChannelMask = KSAUDIO_SPEAKER_QUAD; break;
        case 6: w.dwChannelMask = KSAUDIO_SPEAKER_5POINT1; break;
        case 8: w.dwChannelMask = KSAUDIO_SPEAKER_7POINT1_SURROUND; break;
        default: w.dwChannelMask = 0; break;
    }
    w.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    return w;
}

class WasapiExclusiveOutput final : public OutputBackend {
public:
    ~WasapiExclusiveOutput() override { close(); }

    bool open(const OutputRequest& req, OutputFormat& actual, std::string& error) override {
        close();
        ensureCom();
        ComPtr<IMMDeviceEnumerator> en;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
        if (FAILED(hr)) {
            error = "can't list audio devices (" + describe(hr) + ")";
            return false;
        }
        // "wasapi:{endpoint id}" is what the miniaudio output stores for a chosen device (D107).
        if (req.deviceId.rfind("wasapi:", 0) == 0) {
            hr = en->GetDevice(widen(req.deviceId.substr(7)).c_str(), &device_);
        }
        if (!device_) {
            hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &device_);
        }
        if (FAILED(hr) || !device_) {
            error = "no output device (" + describe(hr) + ")";
            return false;
        }
        std::string name;
        ComPtr<IPropertyStore> props;
        if (SUCCEEDED(device_->OpenPropertyStore(STGM_READ, &props))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR) name = narrow(v.pwszVal);
            PropVariantClear(&v);
        }

        hr = device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client_.GetAddressOf()));
        if (FAILED(hr)) {
            error = describe(hr);
            close();
            return false;
        }

        // Containers to try for the wanted bits, best first (24-bit material in a 32-bit container is what most USB
        // DACs take; 16-bit material is padded, which keeps it bit-identical).
        struct Try { int container; int valid; };
        std::vector<Try> tries;
        if (req.bits <= 16) tries = {{16, 16}, {24, 24}, {32, 24}, {32, 32}};
        else if (req.bits <= 24) tries = {{24, 24}, {32, 24}, {32, 32}};
        else tries = {{32, 32}, {32, 24}, {24, 24}};

        WAVEFORMATEXTENSIBLE wfx{};
        bool found = false;
        HRESULT lastHr = AUDCLNT_E_UNSUPPORTED_FORMAT;
        for (const Try& t : tries) {
            wfx = makeFormat(req.sampleRate, req.channels, t.container, t.valid);
            const HRESULT r = client_->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &wfx.Format, nullptr);
            if (r == S_OK) {
                found = true;
                break;
            }
            lastHr = r;
            if (r == AUDCLNT_E_DEVICE_IN_USE || r == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED) break;  // no format will do
        }
        if (!found) {
            error = describe(lastHr);
            close();
            return false;
        }

        REFERENCE_TIME defPeriod = 0, minPeriod = 0;
        client_->GetDevicePeriod(&defPeriod, &minPeriod);
        REFERENCE_TIME period = defPeriod > 0 ? defPeriod : 100'000;  // 10 ms
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST;
        hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, flags, period, period, &wfx.Format, nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
            // The documented dance: take the aligned buffer size, turn it back into a period, start over.
            UINT32 frames = 0;
            client_->GetBufferSize(&frames);
            period = static_cast<REFERENCE_TIME>(10'000'000.0 * frames / req.sampleRate + 0.5);
            client_.Reset();
            hr = device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client_.GetAddressOf()));
            if (SUCCEEDED(hr)) {
                hr = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, flags, period, period, &wfx.Format, nullptr);
            }
        }
        if (FAILED(hr)) {
            error = describe(hr);
            close();
            return false;
        }
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (event_ == nullptr || FAILED(client_->SetEventHandle(event_)) || FAILED(client_->GetBufferSize(&bufferFrames_)) ||
            FAILED(client_->GetService(IID_PPV_ARGS(&render_)))) {
            error = "can't set up the exclusive stream";
            close();
            return false;
        }

        fmt_ = {};
        fmt_.sampleRate = req.sampleRate;
        fmt_.channels = req.channels;
        fmt_.format = wfx.Format.wBitsPerSample == 16 ? SampleFormat::S16
                      : wfx.Format.wBitsPerSample == 24 ? SampleFormat::S24
                                                         : SampleFormat::S32;
        fmt_.validBits = wfx.Samples.wValidBitsPerSample;
        fmt_.exclusive = true;
        fmt_.deviceName = name;
        fmt_.api = "WASAPI exclusive";
        actual = fmt_;
        scratch_.assign(1024 * static_cast<std::size_t>(req.channels), 0.0f);
        lost_ = false;
        return true;
    }

    bool start(Renderer& renderer, std::string& error) override {
        if (!client_ || !render_) {
            error = "not open";
            return false;
        }
        BYTE* data = nullptr;
        if (SUCCEEDED(render_->GetBuffer(bufferFrames_, &data))) {
            render_->ReleaseBuffer(bufferFrames_, AUDCLNT_BUFFERFLAGS_SILENT);  // one period of silence before Start
        }
        running_ = true;
        thread_ = std::thread([this, &renderer] { loop(renderer); });
        const HRESULT hr = client_->Start();
        if (FAILED(hr)) {
            error = describe(hr);
            close();
            return false;
        }
        return true;
    }

    void close() override {
        running_ = false;
        if (event_ != nullptr) SetEvent(event_);
        if (thread_.joinable()) thread_.join();
        if (client_) client_->Stop();
        render_.Reset();
        client_.Reset();
        device_.Reset();
        if (event_ != nullptr) {
            CloseHandle(event_);
            event_ = nullptr;
        }
        bufferFrames_ = 0;
    }

    bool lost() const override { return lost_.load(); }

private:
    void loop(Renderer& renderer) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD taskIndex = 0;
        HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        const auto channels = static_cast<std::size_t>(fmt_.channels);
        const std::size_t scratchFrames = scratch_.size() / channels;
        while (running_) {
            const DWORD w = WaitForSingleObject(event_, 2000);
            if (!running_) break;
            if (w != WAIT_OBJECT_0) {
                lost_ = true;  // no period event for 2 s: the stream stalled
                break;
            }
            BYTE* data = nullptr;
            const HRESULT hr = render_->GetBuffer(bufferFrames_, &data);
            if (FAILED(hr)) {
                if (hr == AUDCLNT_E_DEVICE_INVALIDATED) lost_ = true;
                if (hr != AUDCLNT_E_BUFFER_TOO_LARGE) break;
                continue;
            }
            renderInto(renderer, data, bufferFrames_, channels, fmt_.format, scratch_.data(), scratchFrames);
            render_->ReleaseBuffer(bufferFrames_, 0);
        }
        if (task != nullptr) AvRevertMmThreadCharacteristics(task);
        CoUninitialize();
    }

    ComPtr<IMMDevice> device_;
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioRenderClient> render_;
    HANDLE event_ = nullptr;
    UINT32 bufferFrames_ = 0;
    OutputFormat fmt_;
    std::vector<float> scratch_;
    std::atomic<bool> running_{false};
    std::atomic<bool> lost_{false};
    std::thread thread_;
};

}  // namespace

std::unique_ptr<OutputBackend> createExclusiveOutput() { return std::make_unique<WasapiExclusiveOutput>(); }
bool exclusiveOutputAvailable() { return true; }

}  // namespace mp::app::platform
