#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mp::core::appearance {

// Colour helpers for the accent setting (M10, D99). Qt-free so the rules are tested; the app turns the result into a QColor.
struct Rgb {
    std::uint8_t r = 0, g = 0, b = 0;
    friend bool operator==(const Rgb&, const Rgb&) = default;
};

struct Hsl {
    double h = 0;  // 0..360
    double s = 0;  // 0..1
    double l = 0;  // 0..1
};

// "#RRGGBB" or "RRGGBB" (also "#RGB"); case does not matter. nullopt for anything else.
std::optional<Rgb> parseHex(std::string_view text);
// "#RRGGBB", upper case.
std::string toHex(Rgb c);

Hsl toHsl(Rgb c);
Rgb fromHsl(Hsl c);

// WCAG 2.x relative luminance (0..1) and contrast ratio (1..21).
double luminance(Rgb c);
double contrast(Rgb a, Rgb b);

// The window background (Theme.bg) and the text drawn on an accent fill (Theme.textOnAccent).
inline constexpr Rgb kBackground{0x0E, 0x0E, 0x10};
inline constexpr Rgb kTextOnAccent{0x12, 0x12, 0x12};
// The default accent (amber, D14).
inline constexpr Rgb kDefaultAccent{0xE9, 0xA2, 0x5F};
// The accent is used as text and icons on the background and as a fill under dark text, so both must read: at least this
// contrast against each (WCAG AA for normal text).
inline constexpr double kMinContrast = 4.5;

// The colour itself when it already reads on the dark UI; otherwise the same hue and saturation made lighter, just
// enough to reach kMinContrast against both the background and the dark text on it. Very light colours are kept
// (dark text on them reads even better); pure white stays white.
Rgb usableAccent(Rgb c);

// The swatches offered in Settings → Appearance, first = default. Each already passes usableAccent unchanged.
struct Preset {
    const char* name;
    Rgb color;
};
const std::vector<Preset>& presets();

// "Match album art": the most prominent vivid colour of a cover, made usable. `rgba` is `height` rows of `stride` bytes,
// 4 bytes per pixel (R, G, B, A; QImage::Format_RGBA8888). Pass a small image (64 x 64 is plenty).
// Pixels are grouped by hue (24 buckets); each pixel weighs by its saturation and how far it is from black or white, so a
// small bright red label wins over a large grey sky. nullopt when the cover is (almost) grey: then the chosen accent stays.
std::optional<Rgb> accentFromPixels(const std::uint8_t* rgba, int width, int height, int stride);

}  // namespace mp::core::appearance
