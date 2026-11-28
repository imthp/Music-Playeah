#include "core/audio/waveform.hpp"

#include <algorithm>
#include <cmath>

#include "core/audio/decoder.hpp"
#include "core/library/database.hpp"

namespace mp::core::audio {

namespace {

std::uint8_t encode(double level) {
    const double v = std::sqrt(std::clamp(level, 0.0, 1.0)) * 255.0;
    return static_cast<std::uint8_t>(std::lround(v));
}

}  // namespace

WaveformBuilder::WaveformBuilder(int channels) : channels_(std::max(1, channels)) {}

void WaveformBuilder::push(const float* samples, std::size_t frames) {
    if (samples == nullptr) {
        return;
    }
    const auto ch = static_cast<std::size_t>(channels_);
    for (std::size_t f = 0; f < frames; ++f) {
        float peak = 0;
        double squares = 0;
        for (std::size_t c = 0; c < ch; ++c) {
            float s = samples[f * ch + c];
            if (!std::isfinite(s)) s = 0;
            peak = std::max(peak, std::abs(s));
            squares += static_cast<double>(s) * s;
        }
        blockPeak_ = std::max(blockPeak_, peak);
        blockSquares_ += squares / static_cast<double>(ch);
        ++frames_;
        if (++inBlock_ == kBlockFrames) {
            closeBlock();
        }
    }
}

void WaveformBuilder::closeBlock() {
    if (inBlock_ == 0) {
        return;
    }
    peaks_.push_back(std::min(1.0f, blockPeak_));
    squares_.push_back(blockSquares_);
    counts_.push_back(static_cast<std::uint32_t>(inBlock_));
    inBlock_ = 0;
    blockPeak_ = 0;
    blockSquares_ = 0;
}

std::vector<std::uint8_t> WaveformBuilder::finish() {
    closeBlock();
    std::vector<std::uint8_t> out(static_cast<std::size_t>(kWaveformBins) * 2, 0);
    const std::size_t blocks = peaks_.size();
    if (blocks == 0) {
        return out;
    }
    for (std::size_t bin = 0; bin < static_cast<std::size_t>(kWaveformBins); ++bin) {
        // Blocks [first, last) belong to this bin; at least one, so a short track repeats blocks rather than leaving holes.
        std::size_t first = bin * blocks / kWaveformBins;
        std::size_t last = (bin + 1) * blocks / kWaveformBins;
        if (last <= first) last = first + 1;
        first = std::min(first, blocks - 1);
        last = std::min(last, blocks);
        float peak = 0;
        double squares = 0;
        std::uint64_t count = 0;
        for (std::size_t b = first; b < last; ++b) {
            peak = std::max(peak, peaks_[b]);
            squares += squares_[b];
            count += counts_[b];
        }
        const double rms = count > 0 ? std::sqrt(squares / static_cast<double>(count)) : 0.0;
        out[bin * 2] = encode(peak);
        out[bin * 2 + 1] = encode(rms);
    }
    return out;
}

std::vector<float> waveformLevels(const std::vector<std::uint8_t>& bins, int count) {
    if (bins.size() != static_cast<std::size_t>(kWaveformBins) * 2 || count <= 0) {
        return {};
    }
    std::vector<float> out(static_cast<std::size_t>(count), 0.0f);
    std::uint8_t loudest = 0;
    for (int bar = 0; bar < count; ++bar) {
        std::size_t first = static_cast<std::size_t>(bar) * kWaveformBins / static_cast<std::size_t>(count);
        std::size_t last = static_cast<std::size_t>(bar + 1) * kWaveformBins / static_cast<std::size_t>(count);
        if (last <= first) last = first + 1;
        std::uint8_t v = 0;
        for (std::size_t b = first; b < last && b < static_cast<std::size_t>(kWaveformBins); ++b) {
            v = std::max(v, bins[b * 2 + 1]);
        }
        out[static_cast<std::size_t>(bar)] = v;
        loudest = std::max(loudest, v);
    }
    for (float& v : out) {
        v = loudest > 0 ? v / loudest : 0.0f;
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> computeWaveform(const std::string& utf8Path, const std::atomic<bool>& cancel,
                                                         std::string& error) {
    auto decoder = Decoder::open(utf8Path, kWaveformRate, 1, error);
    if (!decoder) {
        return std::nullopt;
    }
    WaveformBuilder builder(decoder->outChannels());
    std::vector<float> buffer(4096 * static_cast<std::size_t>(decoder->outChannels()));
    while (true) {
        if (cancel.load(std::memory_order_relaxed)) {
            error = "cancelled";
            return std::nullopt;
        }
        const std::size_t got = decoder->read(buffer.data(), 4096);
        builder.push(buffer.data(), got);
        if (got < 4096 || decoder->finished()) {
            break;
        }
    }
    if (builder.frames() == 0) {
        error = "no audio decoded";
        return std::nullopt;
    }
    return builder.finish();
}

std::optional<std::vector<std::uint8_t>> WaveformStore::get(std::int64_t trackId) {
    auto s = db_.prepare("SELECT bins FROM waveforms WHERE track_id = ?");
    s.bind(1, trackId);
    if (!s.step()) {
        return std::nullopt;
    }
    auto bins = s.getBlob(0);
    if (bins.size() != static_cast<std::size_t>(kWaveformBins) * 2) {
        return std::nullopt;  // an older or damaged row: made again
    }
    return bins;
}

void WaveformStore::put(std::int64_t trackId, const std::vector<std::uint8_t>& bins, std::int64_t madeAt) {
    auto s = db_.prepare("INSERT OR REPLACE INTO waveforms(track_id, bins, made_at) VALUES (?, ?, ?)");
    s.bind(1, trackId);
    s.bindBlob(2, bins);
    s.bind(3, madeAt);
    s.run();
}

int WaveformStore::clear() {
    const auto n = db_.scalarInt("SELECT COUNT(*) FROM waveforms");
    db_.exec("DELETE FROM waveforms");
    return static_cast<int>(n);
}

}  // namespace mp::core::audio
