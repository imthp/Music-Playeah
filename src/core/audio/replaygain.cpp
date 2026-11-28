#include "core/audio/replaygain.hpp"

#include <cctype>
#include <cmath>
#include <cstdlib>

namespace mp::core::audio {

namespace {

std::optional<double> parseNumber(std::string_view text) {
    std::string s;
    for (char c : text) {
        s += c == ',' ? '.' : c;  // "6,54" written by some taggers in comma locales
    }
    std::size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i == s.size()) {
        return std::nullopt;
    }
    const char* begin = s.c_str() + i;
    char* end = nullptr;
    const double v = std::strtod(begin, &end);
    if (end == begin || !std::isfinite(v)) {
        return std::nullopt;
    }
    // Only spaces and a unit may follow.
    std::string rest(end);
    std::string unit;
    for (char c : rest) {
        if (!std::isspace(static_cast<unsigned char>(c))) unit += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (!unit.empty() && unit != "db" && unit != "lufs" && unit != "lu") {
        return std::nullopt;
    }
    return v;
}

}  // namespace

std::optional<double> parseGainText(std::string_view text) {
    const auto v = parseNumber(text);
    if (!v || std::fabs(*v) > 64.0) {
        return std::nullopt;
    }
    return v;
}

std::optional<double> parsePeakText(std::string_view text) {
    const auto v = parseNumber(text);
    if (!v || *v < 0.0 || *v > 16.0) {
        return std::nullopt;
    }
    return v;
}

ReplayGainTags readReplayGain(const std::function<std::optional<std::string>(const char* key)>& lookup) {
    ReplayGainTags t;
    auto gain = [&](const char* key) -> std::optional<double> {
        const auto v = lookup(key);
        return v ? parseGainText(*v) : std::nullopt;
    };
    auto peak = [&](const char* key) -> std::optional<double> {
        const auto v = lookup(key);
        return v ? parsePeakText(*v) : std::nullopt;
    };
    t.trackGain = gain("REPLAYGAIN_TRACK_GAIN");
    t.trackPeak = peak("REPLAYGAIN_TRACK_PEAK");
    t.albumGain = gain("REPLAYGAIN_ALBUM_GAIN");
    t.albumPeak = peak("REPLAYGAIN_ALBUM_PEAK");

    auto r128 = [&](const char* key) -> std::optional<double> {
        const auto v = lookup(key);
        if (!v) return std::nullopt;
        char* end = nullptr;
        const long q = std::strtol(v->c_str(), &end, 10);
        if (end == v->c_str() || q < -32768 || q > 32767) return std::nullopt;
        return static_cast<double>(q) / 256.0 + 5.0;
    };
    if (!t.trackGain) t.trackGain = r128("R128_TRACK_GAIN");
    if (!t.albumGain) t.albumGain = r128("R128_ALBUM_GAIN");
    return t;
}

const char* replayGainModeKey(ReplayGainMode m) {
    switch (m) {
        case ReplayGainMode::Off: return "off";
        case ReplayGainMode::Track: return "track";
        case ReplayGainMode::Album: return "album";
        case ReplayGainMode::Auto: return "auto";
    }
    return "off";
}

ReplayGainMode replayGainModeFromKey(std::string_view key) {
    if (key == "track") return ReplayGainMode::Track;
    if (key == "album") return ReplayGainMode::Album;
    if (key == "auto") return ReplayGainMode::Auto;
    return ReplayGainMode::Off;
}

const char* gainSourceName(GainDecision::Source s) {
    switch (s) {
        case GainDecision::Source::None: return "";
        case GainDecision::Source::Track: return "track";
        case GainDecision::Source::Album: return "album";
        case GainDecision::Source::Untagged: return "untagged";
    }
    return "";
}

GainDecision decideGain(const ReplayGainTags& tags, const ReplayGainSettings& settings, bool albumContext) {
    GainDecision d;
    if (settings.mode == ReplayGainMode::Off) {
        return d;
    }
    const bool album = settings.mode == ReplayGainMode::Album || (settings.mode == ReplayGainMode::Auto && albumContext);
    std::optional<double> peak;
    if (album && tags.albumGain) {
        d.source = GainDecision::Source::Album;
        d.db = *tags.albumGain + settings.preampDb;
        peak = tags.albumPeak ? tags.albumPeak : tags.trackPeak;
    } else if (tags.trackGain) {
        d.source = GainDecision::Source::Track;
        d.db = *tags.trackGain + settings.preampDb;
        peak = tags.trackPeak ? tags.trackPeak : tags.albumPeak;
    } else if (tags.albumGain) {
        d.source = GainDecision::Source::Album;
        d.db = *tags.albumGain + settings.preampDb;
        peak = tags.albumPeak ? tags.albumPeak : tags.trackPeak;
    } else {
        d.source = GainDecision::Source::Untagged;
        d.db = settings.untaggedDb;
        peak = tags.trackPeak ? tags.trackPeak : tags.albumPeak;
    }

    if (settings.preventClipping) {
        if (peak && *peak > 0.0) {
            const double maxDb = -20.0 * std::log10(*peak);  // the gain that brings the peak to exactly full scale
            if (d.db > maxDb) {
                d.db = maxDb;
                d.limited = true;
            }
        } else if (d.db > 0.0) {
            d.db = 0.0;  // no peak known: don't boost into possible clipping
            d.limited = true;
        }
    }
    d.linear = d.db == 0.0 ? 1.0f : static_cast<float>(std::pow(10.0, d.db / 20.0));
    return d;
}

}  // namespace mp::core::audio
