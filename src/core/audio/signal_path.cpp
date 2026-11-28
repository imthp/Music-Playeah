#include "core/audio/signal_path.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core/format.hpp"

namespace mp::core::audio {

namespace {

int bitsFor(const TrackInfo& s) {
    if (!s.lossless || s.dsd) {
        return 24;  // decoded lossy or DSD-as-PCM: 24 bits keep every useful bit of the float result
    }
    if (s.bitDepth <= 16) return 16;
    if (s.bitDepth <= 24) return 24;
    return 32;
}

constexpr int kMaxRate = 384'000;

}  // namespace

WantedFormat wantedFormat(const TrackInfo& source, bool exclusive, bool dopEnabled) {
    WantedFormat w;
    w.exclusive = exclusive;
    if (!exclusive) {
        return w;
    }
    w.channels = std::max(1, source.channels);
    w.bits = bitsFor(source);
    if (source.dsd) {
        if (dopEnabled && source.sampleRate >= 2'822'400) {
            w.dop = true;
            w.rate = source.sampleRate / 16;  // DSD64 -> 176.4 kHz
            w.bits = 24;
        } else {
            w.rate = std::min(source.sampleRate / 32, 176'400);  // DSD64 -> 88.2 kHz
        }
    } else {
        w.rate = source.sampleRate > 0 ? source.sampleRate : 44'100;
    }
    return w;
}

std::vector<ExclusiveCandidate> exclusiveCandidates(const WantedFormat& w) {
    std::vector<ExclusiveCandidate> out;
    if (!w.exclusive) {
        return out;
    }
    auto add = [&](int rate, int channels, int bits, bool dop) {
        const ExclusiveCandidate c{rate, channels, bits, dop};
        if (rate > 0 && rate <= kMaxRate && std::find(out.begin(), out.end(), c) == out.end()) {
            out.push_back(c);
        }
    };
    std::vector<int> channelChoices;
    if (w.channels == 1) {
        channelChoices = {2, 1};
    } else if (w.channels > 2) {
        channelChoices = {w.channels, 2};
    } else {
        channelChoices = {w.channels};
    }

    if (w.dop) {
        add(w.rate, w.channels, 24, true);
        // PCM fallbacks for a DAC/driver that refuses the DoP rate.
        WantedFormat pcm = w;
        pcm.dop = false;
        pcm.rate = std::min(w.rate / 2, 176'400);
        for (const auto& c : exclusiveCandidates(pcm)) add(c.rate, c.channels, c.bits, false);
        return out;
    }

    std::vector<int> rates{w.rate};
    for (int m = 2; w.rate * m <= kMaxRate && m <= 8; m *= 2) rates.push_back(w.rate * m);
    if (w.rate > 96'000) rates.push_back(w.rate / 2);
    for (int r : {48'000, 44'100, 96'000, 88'200, 192'000, 176'400}) rates.push_back(r);
    for (int r : rates) {
        for (int ch : channelChoices) add(r, ch, w.bits, false);
    }
    return out;
}

PathVerdict assessPath(const PathFacts& f) {
    PathVerdict v;
    const TrackInfo& s = f.source;
    const OutputFormat& o = f.output;
    auto why = [&](std::string r) { v.reasons.push_back(std::move(r)); };

    if (!o.exclusive) {
        why("Shared mode: the system mixer handles the sound");
    }
    if (s.dsd && !f.dop) {
        why("DSD converted to PCM");
    } else if (!s.lossless) {
        why("Lossy source");
    }
    const int sourceRate = f.dop ? s.sampleRate / 16 : s.sampleRate;
    if (!s.dsd && o.sampleRate > 0 && sourceRate != o.sampleRate) {
        why("Resampled " + formatKilohertz(sourceRate) + " → " + formatKilohertz(o.sampleRate) + " kHz");
    }
    if (o.channels > 0 && s.channels > 0 && o.channels != s.channels) {
        why(s.channels == 1 ? "Mono sent as stereo" : "Channels changed (" + std::to_string(s.channels) + " → " +
                                                          std::to_string(o.channels) + ")");
    }
    const int needBits = f.dop ? 24 : s.bitDepth;
    if (o.format != SampleFormat::F32 && needBits > 0 && o.validBits < needBits) {
        why("Output has fewer bits (" + std::to_string(needBits) + " → " + std::to_string(o.validBits) + ")");
    }
    if (o.format == SampleFormat::F32 && o.exclusive && s.bitDepth > 24) {
        why("32-bit source through float");
    }
    if (!f.unityVolume && !f.dop) {
        why("Volume below 100 %");
    }
    if (f.gainDb != 0.0 && !f.dop) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "ReplayGain %+.1f dB", f.gainDb);
        why(buf);
    }
    if (f.eq && !f.dop) {
        why("Equalizer on");
    }
    v.bitPerfect = v.reasons.empty();
    return v;
}

}  // namespace mp::core::audio
