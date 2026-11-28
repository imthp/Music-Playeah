#include "core/appearance/color.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace mp::core::appearance {

namespace {

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

double channel(std::uint8_t v) {
    const double c = v / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

std::uint8_t to8(double v) { return static_cast<std::uint8_t>(std::clamp(std::lround(v * 255.0), 0L, 255L)); }

bool reads(Rgb c) { return contrast(c, kBackground) >= kMinContrast && contrast(c, kTextOnAccent) >= kMinContrast; }

}  // namespace

std::optional<Rgb> parseHex(std::string_view text) {
    if (!text.empty() && text.front() == '#') {
        text.remove_prefix(1);
    }
    if (text.size() != 6 && text.size() != 3) {
        return std::nullopt;
    }
    std::array<int, 6> d{};
    for (std::size_t i = 0; i < text.size(); ++i) {
        d[i] = hexDigit(text[i]);
        if (d[i] < 0) return std::nullopt;
    }
    if (text.size() == 3) {
        return Rgb{static_cast<std::uint8_t>(d[0] * 17), static_cast<std::uint8_t>(d[1] * 17),
                   static_cast<std::uint8_t>(d[2] * 17)};
    }
    return Rgb{static_cast<std::uint8_t>(d[0] * 16 + d[1]), static_cast<std::uint8_t>(d[2] * 16 + d[3]),
               static_cast<std::uint8_t>(d[4] * 16 + d[5])};
}

std::string toHex(Rgb c) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "#%02X%02X%02X", c.r, c.g, c.b);
    return buf;
}

Hsl toHsl(Rgb c) {
    const double r = c.r / 255.0, g = c.g / 255.0, b = c.b / 255.0;
    const double mx = std::max({r, g, b}), mn = std::min({r, g, b});
    Hsl out;
    out.l = (mx + mn) / 2;
    const double d = mx - mn;
    if (d <= 1e-12) {
        return out;  // grey: hue and saturation 0
    }
    out.s = d / (1 - std::abs(2 * out.l - 1));
    double h = 0;
    if (mx == r) {
        h = std::fmod((g - b) / d, 6.0);
    } else if (mx == g) {
        h = (b - r) / d + 2;
    } else {
        h = (r - g) / d + 4;
    }
    h *= 60;
    if (h < 0) h += 360;
    out.h = h;
    return out;
}

Rgb fromHsl(Hsl c) {
    const double s = std::clamp(c.s, 0.0, 1.0), l = std::clamp(c.l, 0.0, 1.0);
    const double h = std::fmod(std::fmod(c.h, 360.0) + 360.0, 360.0);
    const double chroma = (1 - std::abs(2 * l - 1)) * s;
    const double x = chroma * (1 - std::abs(std::fmod(h / 60, 2.0) - 1));
    const double m = l - chroma / 2;
    double r = 0, g = 0, b = 0;
    if (h < 60) { r = chroma; g = x; }
    else if (h < 120) { r = x; g = chroma; }
    else if (h < 180) { g = chroma; b = x; }
    else if (h < 240) { g = x; b = chroma; }
    else if (h < 300) { r = x; b = chroma; }
    else { r = chroma; b = x; }
    return Rgb{to8(r + m), to8(g + m), to8(b + m)};
}

double luminance(Rgb c) { return 0.2126 * channel(c.r) + 0.7152 * channel(c.g) + 0.0722 * channel(c.b); }

double contrast(Rgb a, Rgb b) {
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

Rgb usableAccent(Rgb c) {
    if (reads(c)) {
        return c;
    }
    const Hsl hsl = toHsl(c);
    // Lightness only goes up, so contrast against both dark colours only goes up: the smallest lightness that reads.
    double lo = hsl.l, hi = 1.0;
    for (int i = 0; i < 30; ++i) {
        const double mid = (lo + hi) / 2;
        if (reads(fromHsl({hsl.h, hsl.s, mid}))) hi = mid; else lo = mid;
    }
    Rgb out = fromHsl({hsl.h, hsl.s, hi});
    // Rounding to 8 bits can land a hair under the line.
    for (double l = hi; !reads(out) && l < 1.0; l = std::min(1.0, l + 0.005)) {
        out = fromHsl({hsl.h, hsl.s, l});
    }
    return out;
}

const std::vector<Preset>& presets() {
    static const std::vector<Preset> list{
        {"Amber", kDefaultAccent},           {"Coral", {0xF2, 0x84, 0x6B}},  {"Rose", {0xF0, 0x86, 0xB0}},
        {"Violet", {0xB4, 0x9A, 0xF7}},      {"Blue", {0x72, 0xA9, 0xF5}},   {"Teal", {0x4F, 0xC9, 0xC0}},
        {"Green", {0x84, 0xCC, 0x7A}},       {"Lemon", {0xE6, 0xCF, 0x5A}},
    };
    return list;
}

std::optional<Rgb> accentFromPixels(const std::uint8_t* rgba, int width, int height, int stride) {
    if (rgba == nullptr || width <= 0 || height <= 0 || stride < width * 4) {
        return std::nullopt;
    }
    constexpr int kBuckets = 24;
    constexpr double kMinChroma = 0.15;
    struct Bucket {
        double weight = 0, r = 0, g = 0, b = 0;
    };
    std::array<Bucket, kBuckets> buckets{};
    long counted = 0;
    double vividWeight = 0;
    long vividPixels = 0;
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = rgba + static_cast<std::ptrdiff_t>(y) * stride;
        for (int x = 0; x < width; ++x) {
            const std::uint8_t* p = row + x * 4;
            if (p[3] < 128) continue;  // transparent
            ++counted;
            const double r = p[0] / 255.0, g = p[1] / 255.0, b = p[2] / 255.0;
            const double chroma = std::max({r, g, b}) - std::min({r, g, b});
            if (chroma < kMinChroma) continue;
            const Hsl hsl = toHsl(Rgb{p[0], p[1], p[2]});
            const double w = chroma * chroma;
            Bucket& bk = buckets[static_cast<std::size_t>(std::min(kBuckets - 1, static_cast<int>(hsl.h / (360.0 / kBuckets))))];
            bk.weight += w;
            bk.r += w * p[0];
            bk.g += w * p[1];
            bk.b += w * p[2];
            vividWeight += w;
            ++vividPixels;
        }
    }
    // Almost grey: fewer than 3 % of the pixels carry colour.
    if (counted == 0 || vividPixels * 100 < counted * 3 || vividWeight <= 0) {
        return std::nullopt;
    }
    // Neighbouring hues count half, so one colour split across a bucket border is not beaten by a smaller one.
    int best = 0;
    double bestScore = -1;
    for (int i = 0; i < kBuckets; ++i) {
        const double score = buckets[static_cast<std::size_t>(i)].weight +
                             0.5 * (buckets[static_cast<std::size_t>((i + kBuckets - 1) % kBuckets)].weight +
                                    buckets[static_cast<std::size_t>((i + 1) % kBuckets)].weight);
        if (score > bestScore) {
            bestScore = score;
            best = i;
        }
    }
    const Bucket& bk = buckets[static_cast<std::size_t>(best)];
    Rgb mean{to8(bk.r / bk.weight / 255.0), to8(bk.g / bk.weight / 255.0), to8(bk.b / bk.weight / 255.0)};
    // A muted cover colour makes a dull accent: give it at least some saturation.
    Hsl hsl = toHsl(mean);
    if (hsl.s < 0.45) {
        hsl.s = 0.45;
        mean = fromHsl(hsl);
    }
    return usableAccent(mean);
}

}  // namespace mp::core::appearance
