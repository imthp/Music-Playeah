#pragma once

#include <cstdint>
#include <string>

#include "core/audio/replaygain.hpp"

namespace mp::core::audio {

// What the engine is asked to play. `id` is chosen by the caller (later: the library's track id)
// and comes back in events, so the engine never has to compare paths.
struct TrackRequest {
    std::uint64_t id = 0;
    std::string path;  // UTF-8
    // M11 (ReplayGain "Auto", D108): true when the track plays as part of its album in order (not shuffled), so album
    // gain is used; false = track gain.
    bool albumContext = false;
};

// Facts about the source file, filled in by the decoder when it opens a track.
struct TrackInfo {
    std::string codec;          // display name: "FLAC", "MP3", "AAC", "ALAC", "WAV", "AIFF", "DSD", "Opus", "Vorbis"
    int sampleRate = 0;         // source rate in Hz (for DSD: the DSD rate, e.g. 2'822'400)
    int bitDepth = 0;           // 0 for lossy codecs
    int channels = 0;
    int bitrateKbps = 0;        // 0 if unknown
    std::int64_t durationMs = 0;  // 0 if unknown
    bool lossless = false;
    bool dsd = false;
    ReplayGainTags replayGain;  // M11: read from the file's tags by the decoder
};

}  // namespace mp::core::audio
