#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace mp::core::audio {

// ReplayGain values of one file (M11, D108). Gains in dB relative to the ReplayGain reference (89 dB SPL ~ -18 LUFS),
// peaks as linear sample values (1.0 = full scale). Missing = unknown.
struct ReplayGainTags {
    std::optional<double> trackGain;
    std::optional<double> trackPeak;
    std::optional<double> albumGain;
    std::optional<double> albumPeak;
    bool any() const { return trackGain || albumGain; }
};

// "-6.54 dB", "+1.2", "-6,54 dB" -> dB. Rejects text that is not a number and values outside +-64 dB.
std::optional<double> parseGainText(std::string_view text);
// "0.988" -> 0.988. Rejects negatives, NaN and values over 16 (garbage).
std::optional<double> parsePeakText(std::string_view text);

// Reads REPLAYGAIN_TRACK_GAIN / _PEAK / ALBUM_GAIN / _PEAK through `lookup` (a case-insensitive tag lookup; FFmpeg
// exposes Vorbis comments, ID3 TXXX and MP4 freeform atoms under these names). Opus R128_TRACK_GAIN / R128_ALBUM_GAIN
// (Q7.8 dB relative to -23 LUFS) are used when the ReplayGain ones are missing: +5 dB moves them to the ReplayGain
// reference.
ReplayGainTags readReplayGain(const std::function<std::optional<std::string>(const char* key)>& lookup);

enum class ReplayGainMode { Off, Track, Album, Auto };

const char* replayGainModeKey(ReplayGainMode m);       // "off", "track", "album", "auto"
ReplayGainMode replayGainModeFromKey(std::string_view key);  // unknown -> Off

struct ReplayGainSettings {
    ReplayGainMode mode = ReplayGainMode::Off;
    double preampDb = 0.0;         // added to tagged gains (-12..+12)
    double untaggedDb = 0.0;       // used for files without ReplayGain (-12..+12)
    bool preventClipping = true;   // never let gain push the file's peak over full scale
};

struct GainDecision {
    enum class Source { None, Track, Album, Untagged };
    Source source = Source::None;
    double db = 0.0;       // what is applied (after preamp and clipping prevention)
    float linear = 1.0f;   // 10^(db/20); exactly 1.0f when nothing is applied
    bool limited = false;  // clipping prevention lowered it
};

// The gain for one track. `albumContext` matters only in Auto: true = the album is playing in its order (not
// shuffled), so album gain keeps its loudness steps; false = track gain. Track mode falls back to the album gain and
// Album mode to the track gain when one is missing; neither = the untagged value. Clipping prevention uses the peak
// that belongs to the chosen gain (else the other one); without any peak a positive gain is capped at 0 dB (D108).
GainDecision decideGain(const ReplayGainTags& tags, const ReplayGainSettings& settings, bool albumContext);

const char* gainSourceName(GainDecision::Source s);  // "", "track", "album", "untagged"

}  // namespace mp::core::audio
