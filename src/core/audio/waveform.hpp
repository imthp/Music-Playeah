#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace mp::core::library {
class Database;
}

namespace mp::core::audio {

// Waveform peaks for the progress bar (D15, D100). A waveform is kBins bins of two bytes, (peak, RMS), as stored in the
// `waveforms` table (schema v1). Both are square-root encoded (byte = round(sqrt(level) * 255), level 0..1 linear), so
// quiet passages keep some resolution in 8 bits.
inline constexpr int kWaveformBins = 2048;
// Decoding for a waveform runs at this rate, mono: the bins are ~0.1 s wide on a 4-minute track, so nothing is lost,
// and resampling to a low rate makes the decode cheaper.
inline constexpr int kWaveformRate = 11025;

// Collects levels from a stream of samples whose length is not known in advance (durations in tags lie): it keeps one
// (peak, sum of squares) per block of kBlockFrames, then spreads the blocks over kWaveformBins at the end.
class WaveformBuilder {
public:
    static constexpr std::size_t kBlockFrames = 256;

    explicit WaveformBuilder(int channels = 1);

    // Interleaved float samples, `frames` frames of `channels`. Channels are folded together by taking the largest
    // absolute value (peak) and the mean of squares (RMS).
    void push(const float* samples, std::size_t frames);

    std::int64_t frames() const noexcept { return frames_; }

    // The kWaveformBins * 2 bytes. A track shorter than kWaveformBins blocks repeats blocks; an empty one gives zeros.
    std::vector<std::uint8_t> finish();

private:
    void closeBlock();

    int channels_;
    std::int64_t frames_ = 0;
    std::size_t inBlock_ = 0;
    float blockPeak_ = 0;
    double blockSquares_ = 0;
    std::vector<float> peaks_;
    std::vector<double> squares_;  // per block, sum over its samples
    std::vector<std::uint32_t> counts_;  // samples per block (the last one may be short)
};

// Bar heights for drawing: `count` values 0..1, each the loudest RMS of the bins it covers, scaled so that the track's
// loudest bar is 1 (a quiet recording still shows its shape). Empty when `bins` is not a waveform.
std::vector<float> waveformLevels(const std::vector<std::uint8_t>& bins, int count);

// Decodes `utf8Path` (any format the Decoder opens) and builds its waveform. Returns nullopt and fills `error` when the
// file cannot be opened, or when `cancel` became true (error is then "cancelled"). Runs as fast as the CPU allows:
// call it on a background thread.
std::optional<std::vector<std::uint8_t>> computeWaveform(const std::string& utf8Path, const std::atomic<bool>& cancel,
                                                         std::string& error);

// The `waveforms` table.
class WaveformStore {
public:
    explicit WaveformStore(library::Database& db) : db_(db) {}
    std::optional<std::vector<std::uint8_t>> get(std::int64_t trackId);
    void put(std::int64_t trackId, const std::vector<std::uint8_t>& bins, std::int64_t madeAt);
    // Removes every stored waveform ("Forget waveforms" in Settings). Returns how many there were.
    int clear();

private:
    library::Database& db_;
};

}  // namespace mp::core::audio
