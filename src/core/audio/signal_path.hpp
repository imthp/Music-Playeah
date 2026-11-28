#pragma once

#include <string>
#include <vector>

#include "core/audio/output_backend.hpp"
#include "core/audio/track_info.hpp"

namespace mp::core::audio {

// How the output should be set up for one track (M11, D106). In shared mode every track plays at the device's rate,
// so only "shared" matters. In exclusive mode the device follows the track: rate, DoP and enough bits.
struct WantedFormat {
    bool exclusive = false;
    int rate = 0;          // exclusive: the rate to ask for first
    int channels = 2;
    int bits = 0;          // 16, 24 or 32
    bool dop = false;      // DSD as DoP (exclusive only)

    // Two tracks with the same key play one after another on the open device without reopening it (gapless).
    bool sameDevice(const WantedFormat& o) const {
        return exclusive == o.exclusive && (!exclusive || (rate == o.rate && dop == o.dop && channels == o.channels));
    }
};

WantedFormat wantedFormat(const TrackInfo& source, bool exclusive, bool dopEnabled);

// One exclusive attempt.
struct ExclusiveCandidate {
    int rate = 0;
    int channels = 2;
    int bits = 24;
    bool dop = false;
    bool operator==(const ExclusiveCandidate&) const = default;
};

// What to try, best first: DoP (DSD rate / 16, 24 bits, the file's channels), the track's own rate, its multiples
// (the resampler then only upsamples by a whole factor), then the common rates. Mono asks for stereo first (few DACs take
// mono in exclusive mode); more than two channels also try stereo. DSD as PCM plays at DSD rate / 32, at most 176.4 kHz.
std::vector<ExclusiveCandidate> exclusiveCandidates(const WantedFormat& w);

// Everything that decides whether the samples reach the device unchanged.
struct PathFacts {
    TrackInfo source;
    OutputFormat output;
    bool dop = false;          // DSD went out as DoP
    bool unityVolume = true;   // volume at 100 % and not muted
    double gainDb = 0.0;       // ReplayGain applied (0 = none)
    bool eq = false;           // equalizer active (M11b)
};

struct PathVerdict {
    bool bitPerfect = false;
    std::vector<std::string> reasons;  // why not, for the signal path card ("Volume below 100 %", ...)
};

// "Bit-perfect" only when nothing alters the samples (SPEC §5): exclusive output, a lossless source, the source rate,
// at least the source's bits, the same channels, volume 100 %, no ReplayGain, no EQ. DSD counts only as DoP.
PathVerdict assessPath(const PathFacts& f);

}  // namespace mp::core::audio
