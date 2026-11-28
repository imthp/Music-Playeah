#include "core/audio/dop.hpp"

namespace mp::core::audio {

std::uint8_t reverseBits(std::uint8_t b) noexcept {
    b = static_cast<std::uint8_t>(((b & 0xF0) >> 4) | ((b & 0x0F) << 4));
    b = static_cast<std::uint8_t>(((b & 0xCC) >> 2) | ((b & 0x33) << 2));
    b = static_cast<std::uint8_t>(((b & 0xAA) >> 1) | ((b & 0x55) << 1));
    return b;
}

std::int32_t dopSample(bool secondMarker, std::uint8_t older, std::uint8_t newer) noexcept {
    const std::uint32_t marker = secondMarker ? 0xFAu : 0x05u;
    const std::uint32_t u = (marker << 16) | (static_cast<std::uint32_t>(older) << 8) | newer;
    return (u & 0x800000u) != 0 ? static_cast<std::int32_t>(u) - 0x1000000 : static_cast<std::int32_t>(u);
}

DopPacker::DopPacker(int channels, DsdLayout layout)
    : channels_(channels < 1 ? 1 : channels), layout_(layout), carry_(static_cast<std::size_t>(channels_)) {}

void DopPacker::reset() noexcept { haveCarry_ = false; }

void DopPacker::push(const std::uint8_t* data, std::size_t bytes, std::vector<float>& out) {
    const auto ch = static_cast<std::size_t>(channels_);
    const std::size_t per = bytes / ch;  // bytes per channel in this packet
    if (per == 0) {
        return;
    }
    const bool lsb = layout_ == DsdLayout::LsbPlanar || layout_ == DsdLayout::LsbInterleaved;
    const bool planar = layout_ == DsdLayout::LsbPlanar || layout_ == DsdLayout::MsbPlanar;

    // Regroup as [channel][carry? + per bytes], MSB-first.
    const std::size_t lead = haveCarry_ ? 1 : 0;
    const std::size_t len = lead + per;
    perChannel_.resize(len * ch);
    for (std::size_t c = 0; c < ch; ++c) {
        std::uint8_t* dst = perChannel_.data() + c * len;
        if (haveCarry_) {
            dst[0] = carry_[c];
        }
        for (std::size_t i = 0; i < per; ++i) {
            const std::uint8_t b = planar ? data[c * per + i] : data[i * ch + c];
            dst[lead + i] = lsb ? reverseBits(b) : b;
        }
    }

    const std::size_t frames = len / 2;
    const std::size_t old = out.size();
    out.resize(old + frames * ch);
    float* o = out.data() + old;
    constexpr float kScale = 1.0f / 8388608.0f;
    for (std::size_t f = 0; f < frames; ++f) {
        for (std::size_t c = 0; c < ch; ++c) {
            const std::uint8_t* src = perChannel_.data() + c * len + 2 * f;
            o[f * ch + c] = static_cast<float>(dopSample(second_, src[0], src[1])) * kScale;
        }
        second_ = !second_;
    }
    haveCarry_ = (len % 2) != 0;
    if (haveCarry_) {
        for (std::size_t c = 0; c < ch; ++c) {
            carry_[c] = perChannel_[c * len + len - 1];
        }
    }
}

}  // namespace mp::core::audio
