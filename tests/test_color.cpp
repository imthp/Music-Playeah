#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "core/appearance/color.hpp"

using namespace mp::core::appearance;

namespace {

// A w x h RGBA image filled with `fill`, with a block of `spot` covering `spotShare` of the rows.
std::vector<std::uint8_t> image(int w, int h, Rgb fill, Rgb spot, double spotShare) {
    std::vector<std::uint8_t> px(static_cast<std::size_t>(w * h * 4));
    const int spotRows = static_cast<int>(h * spotShare);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const Rgb c = y < spotRows ? spot : fill;
            auto* p = &px[static_cast<std::size_t>((y * w + x) * 4)];
            p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = 255;
        }
    }
    return px;
}

bool reads(Rgb c) { return contrast(c, kBackground) >= kMinContrast && contrast(c, kTextOnAccent) >= kMinContrast; }

}  // namespace

TEST_CASE("Hex colours parse and print", "[color]") {
    CHECK(parseHex("#E9A25F") == Rgb{0xE9, 0xA2, 0x5F});
    CHECK(parseHex("e9a25f") == Rgb{0xE9, 0xA2, 0x5F});
    CHECK(parseHex("#fff") == Rgb{255, 255, 255});
    CHECK_FALSE(parseHex("#E9A25").has_value());
    CHECK_FALSE(parseHex("#GGGGGG").has_value());
    CHECK_FALSE(parseHex("").has_value());
    CHECK(toHex({0xE9, 0xA2, 0x5F}) == "#E9A25F");
    CHECK(toHex({0, 0, 0}) == "#000000");
}

TEST_CASE("HSL round-trips", "[color]") {
    for (const Rgb c : {Rgb{0xE9, 0xA2, 0x5F}, Rgb{10, 200, 30}, Rgb{0, 0, 255}, Rgb{128, 128, 128}, Rgb{255, 0, 128}}) {
        const Rgb back = fromHsl(toHsl(c));
        CHECK(std::abs(back.r - c.r) <= 1);
        CHECK(std::abs(back.g - c.g) <= 1);
        CHECK(std::abs(back.b - c.b) <= 1);
    }
    const Hsl red = toHsl({255, 0, 0});
    CHECK(red.h == Catch::Approx(0));
    CHECK(red.s == Catch::Approx(1));
    CHECK(red.l == Catch::Approx(0.5));
}

TEST_CASE("Contrast follows WCAG", "[color]") {
    CHECK(contrast({0, 0, 0}, {255, 255, 255}) == Catch::Approx(21.0));
    CHECK(contrast({255, 255, 255}, {255, 255, 255}) == Catch::Approx(1.0));
    CHECK(contrast(kDefaultAccent, kBackground) > 8.0);
}

TEST_CASE("Presets already read on the dark UI and stay as they are", "[color]") {
    REQUIRE(presets().size() >= 6);
    CHECK(presets().front().color == kDefaultAccent);
    for (const auto& p : presets()) {
        INFO(p.name);
        CHECK(reads(p.color));
        CHECK(usableAccent(p.color) == p.color);
    }
}

TEST_CASE("A dark accent is made lighter, keeping its hue, just enough to read", "[color]") {
    for (const Rgb c : {Rgb{0, 0, 255}, Rgb{0x80, 0, 0}, Rgb{20, 60, 20}, Rgb{0, 0, 0}, Rgb{0x55, 0x22, 0x88}}) {
        const Rgb out = usableAccent(c);
        INFO(toHex(c) << " -> " << toHex(out));
        CHECK(reads(out));
        if (toHsl(c).s > 0.2) {
            CHECK(std::abs(toHsl(out).h - toHsl(c).h) < 6.0);
        }
        // Not much lighter than needed: one step darker would no longer read.
        Hsl darker = toHsl(out);
        darker.l -= 0.03;
        CHECK_FALSE(reads(fromHsl(darker)));
    }
    CHECK(usableAccent({255, 255, 255}) == Rgb{255, 255, 255});
}

TEST_CASE("Match album art: the vivid colour wins over a large grey area", "[color]") {
    // 80 % mid grey, 20 % strong red.
    auto px = image(64, 64, {120, 120, 120}, {200, 30, 30}, 0.2);
    auto c = accentFromPixels(px.data(), 64, 64, 64 * 4);
    REQUIRE(c.has_value());
    const Hsl h = toHsl(*c);
    CHECK((h.h < 15 || h.h > 345));
    CHECK(reads(*c));
}

TEST_CASE("Match album art: the larger of two colours wins", "[color]") {
    auto px = image(32, 32, {30, 90, 200}, {220, 180, 20}, 0.3);  // 70 % blue, 30 % yellow
    auto c = accentFromPixels(px.data(), 32, 32, 32 * 4);
    REQUIRE(c.has_value());
    const double hue = toHsl(*c).h;
    CHECK(hue > 200);
    CHECK(hue < 230);
    CHECK(reads(*c));
}

TEST_CASE("Match album art: a grey or black-and-white cover gives nothing", "[color]") {
    auto grey = image(16, 16, {40, 40, 40}, {240, 240, 240}, 0.5);
    CHECK_FALSE(accentFromPixels(grey.data(), 16, 16, 16 * 4).has_value());
    // A few coloured pixels (under 3 %) are not enough.
    auto almost = image(100, 100, {90, 90, 90}, {255, 0, 0}, 0.02);
    CHECK_FALSE(accentFromPixels(almost.data(), 100, 100, 100 * 4).has_value());
    // Transparent pixels are ignored.
    std::vector<std::uint8_t> clear(16 * 16 * 4, 0);
    CHECK_FALSE(accentFromPixels(clear.data(), 16, 16, 16 * 4).has_value());
    CHECK_FALSE(accentFromPixels(nullptr, 16, 16, 64).has_value());
    CHECK_FALSE(accentFromPixels(clear.data(), 16, 16, 10).has_value());
}

TEST_CASE("Match album art: a muted colour gets some saturation", "[color]") {
    auto px = image(32, 32, {150, 120, 100}, {150, 120, 100}, 1.0);  // all one dull brown
    auto c = accentFromPixels(px.data(), 32, 32, 32 * 4);
    REQUIRE(c.has_value());
    CHECK(toHsl(*c).s >= 0.44);
    CHECK(reads(*c));
}

TEST_CASE("Match album art honours the row stride", "[color]") {
    // 8 x 8 green image with 16 bytes of junk (bright magenta) after every row.
    const int w = 8, h = 8, stride = w * 4 + 16;
    std::vector<std::uint8_t> px(static_cast<std::size_t>(stride * h), 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w + 4; ++x) {
            auto* p = &px[static_cast<std::size_t>(y * stride + x * 4)];
            const bool junk = x >= w;
            p[0] = junk ? 255 : 30; p[1] = junk ? 0 : 180; p[2] = junk ? 255 : 60; p[3] = 255;
        }
    }
    auto c = accentFromPixels(px.data(), w, h, stride);
    REQUIRE(c.has_value());
    const double hue = toHsl(*c).h;
    CHECK(hue > 120);
    CHECK(hue < 150);
}
