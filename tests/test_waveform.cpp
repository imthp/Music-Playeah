#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <numbers>
#include <vector>

#include "core/audio/waveform.hpp"
#include "core/library/database.hpp"
#include "library_fixtures.hpp"

using namespace mp::core::audio;
using mp::core::library::Database;
using mp::test::TempDir;

namespace {

std::vector<float> sine(std::size_t frames, float amplitude, int channels = 1) {
    std::vector<float> out(frames * static_cast<std::size_t>(channels));
    for (std::size_t f = 0; f < frames; ++f) {
        const float v = amplitude * static_cast<float>(std::sin(2 * std::numbers::pi * 440.0 * f / 11025.0));
        for (int c = 0; c < channels; ++c) out[f * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)] = v;
    }
    return out;
}

int decodeByte(std::uint8_t b) { return b; }

// 16-bit mono WAV: `loud` seconds of a full-scale-ish sine, then `quiet` seconds of silence.
mp::test::fs::path writeLoudThenSilent(const mp::test::fs::path& path, int rate, double loud, double quiet) {
    const auto loudFrames = static_cast<std::uint32_t>(loud * rate), quietFrames = static_cast<std::uint32_t>(quiet * rate);
    const std::uint32_t frames = loudFrames + quietFrames;
    std::ofstream f(path, std::ios::binary);
    auto put32 = [&](std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto put16 = [&](std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF", 4); put32(36 + frames * 2); f.write("WAVEfmt ", 8); put32(16); put16(1); put16(1);
    put32(static_cast<std::uint32_t>(rate)); put32(static_cast<std::uint32_t>(rate * 2)); put16(2); put16(16);
    f.write("data", 4); put32(frames * 2);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double v = i < loudFrames ? 0.8 * std::sin(2 * std::numbers::pi * 220.0 * i / rate) : 0.0;
        put16(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(v * 32767))));
    }
    return path;
}

}  // namespace

TEST_CASE("Waveform bins: a loud half and a silent half", "[waveform]") {
    WaveformBuilder b;
    const auto loud = sine(11025 * 10, 0.5f);
    const std::vector<float> silent(11025 * 10, 0.0f);
    // Fed in odd-sized pieces: block boundaries must not matter.
    for (std::size_t at = 0; at < loud.size(); at += 1000) b.push(loud.data() + at, std::min<std::size_t>(1000, loud.size() - at));
    b.push(silent.data(), silent.size());
    CHECK(b.frames() == 11025 * 20);
    const auto bins = b.finish();
    REQUIRE(bins.size() == static_cast<std::size_t>(kWaveformBins) * 2);
    // First half: peak 0.5 -> sqrt(0.5) * 255 = 180; RMS 0.5 / sqrt 2 = 0.354 -> 152.
    CHECK(std::abs(decodeByte(bins[100 * 2]) - 180) <= 2);
    CHECK(std::abs(decodeByte(bins[100 * 2 + 1]) - 152) <= 3);
    CHECK(bins[1900 * 2] == 0);
    CHECK(bins[1900 * 2 + 1] == 0);
}

TEST_CASE("Waveform bins: stereo folds channels; NaN counts as silence", "[waveform]") {
    WaveformBuilder b(2);
    std::vector<float> frames(2 * 4096);
    for (std::size_t f = 0; f < 4096; ++f) {
        frames[f * 2] = 0.25f;
        frames[f * 2 + 1] = (f % 2) ? -1.0f : std::nanf("");
    }
    b.push(frames.data(), 4096);
    const auto bins = b.finish();
    CHECK(bins[0] == 255);  // the peak is the louder channel
    // RMS: mean of 0.0625 and (1 or 0): about 0.53 / 0.03 alternating -> sqrt(0.28) = 0.53 -> sqrt -> 186.
    CHECK(bins[1] > 150);
    CHECK(bins[1] < 220);
}

TEST_CASE("Waveform bins: very short and empty input", "[waveform]") {
    WaveformBuilder empty;
    const auto zeros = empty.finish();
    REQUIRE(zeros.size() == static_cast<std::size_t>(kWaveformBins) * 2);
    CHECK(std::all_of(zeros.begin(), zeros.end(), [](auto v) { return v == 0; }));

    // 300 frames = 2 blocks: every bin is one of them, no hole.
    WaveformBuilder tiny;
    const auto s = sine(300, 0.9f);
    tiny.push(s.data(), s.size());
    const auto bins = tiny.finish();
    for (int i = 0; i < kWaveformBins; ++i) {
        INFO(i);
        CHECK(bins[static_cast<std::size_t>(i) * 2] > 0);
    }
}

TEST_CASE("Waveform levels: scaled to the loudest bar, resampled to any count", "[waveform]") {
    std::vector<std::uint8_t> bins(static_cast<std::size_t>(kWaveformBins) * 2, 0);
    for (int i = 0; i < kWaveformBins; ++i) {
        bins[static_cast<std::size_t>(i) * 2 + 1] = i < kWaveformBins / 2 ? 50 : 100;  // quiet then twice as loud
    }
    const auto bars = waveformLevels(bins, 100);
    REQUIRE(bars.size() == 100);
    CHECK(bars.front() == 0.5f);
    CHECK(bars.back() == 1.0f);
    // A bar covering both halves takes the louder.
    const auto three = waveformLevels(bins, 3);
    CHECK(three[1] == 1.0f);
    // More bars than bins still works.
    CHECK(waveformLevels(bins, 5000).size() == 5000);
    CHECK(waveformLevels({1, 2, 3}, 10).empty());
    CHECK(waveformLevels(bins, 0).empty());
    // A silent track: all zero, no division by zero.
    const auto silent = waveformLevels(std::vector<std::uint8_t>(static_cast<std::size_t>(kWaveformBins) * 2, 0), 10);
    CHECK(silent[3] == 0.0f);
}

TEST_CASE("Waveform from a file through the decoder", "[waveform][decoder]") {
    TempDir dir;
    const auto path = writeLoudThenSilent(dir.path() / "half.wav", 44100, 3.0, 3.0);
    std::atomic<bool> cancel{false};
    std::string error;
    const auto bins = computeWaveform(path.string(), cancel, error);
    REQUIRE(bins.has_value());
    INFO(error);
    // Loud first half (peak 0.8 -> ~228), silent second half.
    CHECK((*bins)[200 * 2] > 200);
    CHECK((*bins)[1800 * 2] < 5);

    cancel = true;
    CHECK_FALSE(computeWaveform(path.string(), cancel, error).has_value());
    CHECK(error == "cancelled");

    std::atomic<bool> no{false};
    CHECK_FALSE(computeWaveform((dir.path() / "missing.flac").string(), no, error).has_value());
    CHECK_FALSE(error.empty());
}

TEST_CASE("Waveforms are stored per track and cleared together", "[waveform][database]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    db.exec("INSERT INTO tracks(id, path, mtime, size, added_at) VALUES (5, '/m/a.flac', 1, 1, 0), (6, '/m/b.flac', 1, 1, 0)");
    WaveformStore store(db);
    CHECK_FALSE(store.get(5).has_value());

    std::vector<std::uint8_t> bins(static_cast<std::size_t>(kWaveformBins) * 2);
    for (std::size_t i = 0; i < bins.size(); ++i) bins[i] = static_cast<std::uint8_t>(i % 251);
    store.put(5, bins, 1000);
    store.put(6, bins, 1000);
    auto back = store.get(5);
    REQUIRE(back.has_value());
    CHECK(*back == bins);

    // A row of the wrong size is treated as missing (made again).
    db.exec("UPDATE waveforms SET bins = x'0102' WHERE track_id = 6");
    CHECK_FALSE(store.get(6).has_value());

    CHECK(store.clear() == 2);
    CHECK_FALSE(store.get(5).has_value());
}
