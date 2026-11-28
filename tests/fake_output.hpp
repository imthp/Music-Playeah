#pragma once

// Test helper (M11): an "exclusive" sound card that accepts only some rates, runs its own audio thread a little faster
// than real time and records every byte it was given, so tests can check rate switching and bit-exact output.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "core/audio/output_backend.hpp"
#include "core/audio/renderer.hpp"

namespace mp::test {

using namespace mp::core::audio;

struct FakeLog {
    std::mutex m;
    struct Open {
        int rate;
        int channels;
        SampleFormat format;
    };
    std::vector<Open> opens;
    // Bytes per open (index matches `opens`).
    std::vector<std::vector<std::uint8_t>> bytes;
    int refusals = 0;

    std::vector<Open> openList() {
        std::lock_guard l(m);
        return opens;
    }
    std::vector<std::uint8_t> bytesOf(std::size_t i) {
        std::lock_guard l(m);
        return i < bytes.size() ? bytes[i] : std::vector<std::uint8_t>{};
    }
};

class FakeExclusiveOutput : public OutputBackend {
public:
    FakeExclusiveOutput(FakeLog& log, std::set<int> rates, std::string refuse = {})
        : log_(log), rates_(std::move(rates)), refuse_(std::move(refuse)) {}
    ~FakeExclusiveOutput() override { close(); }

    bool open(const OutputRequest& r, OutputFormat& actual, std::string& error) override {
        close();
        if (!refuse_.empty()) {
            std::lock_guard l(log_.m);
            ++log_.refusals;
            error = refuse_;
            return false;
        }
        if (!r.exclusive || rates_.count(r.sampleRate) == 0 || r.channels != 2) {
            error = "format not supported";
            return false;
        }
        actual = {};
        actual.sampleRate = r.sampleRate;
        actual.channels = r.channels;
        actual.format = r.bits <= 16 ? SampleFormat::S16 : r.bits <= 24 ? SampleFormat::S24 : SampleFormat::S32;
        actual.validBits = r.bits <= 16 ? 16 : r.bits <= 24 ? 24 : 32;
        actual.exclusive = true;
        actual.deviceName = "Fake DAC";
        actual.api = "fake exclusive";
        fmt_ = actual;
        std::lock_guard l(log_.m);
        log_.opens.push_back({actual.sampleRate, actual.channels, actual.format});
        log_.bytes.emplace_back();
        index_ = log_.opens.size() - 1;
        return true;
    }

    bool start(Renderer& renderer, std::string&) override {
        running_ = true;
        thread_ = std::thread([this, &renderer] {
            constexpr std::size_t kPeriod = 512;
            const std::size_t frameBytes = static_cast<std::size_t>(fmt_.channels * bytesPerSample(fmt_.format));
            std::vector<std::uint8_t> buf(kPeriod * frameBytes);
            std::vector<float> scratch(256 * static_cast<std::size_t>(fmt_.channels));
            const auto period = std::chrono::microseconds(static_cast<long long>(kPeriod * 1e6 / fmt_.sampleRate / 2));
            auto next = std::chrono::steady_clock::now();
            while (running_) {
                renderInto(renderer, buf.data(), kPeriod, static_cast<std::size_t>(fmt_.channels), fmt_.format,
                           scratch.data(), 256);
                {
                    std::lock_guard l(log_.m);
                    auto& b = log_.bytes[index_];
                    b.insert(b.end(), buf.begin(), buf.end());
                }
                next += period;
                std::this_thread::sleep_until(next);
            }
        });
        return true;
    }

    void close() override {
        running_ = false;
        if (thread_.joinable()) thread_.join();
    }

private:
    FakeLog& log_;
    std::set<int> rates_;
    std::string refuse_;
    OutputFormat fmt_;
    std::size_t index_ = 0;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

}  // namespace mp::test
