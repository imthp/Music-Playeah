#include "core/audio/sample_format.hpp"

#include <cmath>
#include <cstring>

namespace mp::core::audio {

int bytesPerSample(SampleFormat f) noexcept {
    switch (f) {
        case SampleFormat::S16: return 2;
        case SampleFormat::S24: return 3;
        case SampleFormat::S32:
        case SampleFormat::F32: return 4;
    }
    return 4;
}

const char* sampleFormatName(SampleFormat f) noexcept {
    switch (f) {
        case SampleFormat::S16: return "16-bit";
        case SampleFormat::S24: return "24-bit";
        case SampleFormat::S32: return "32-bit";
        case SampleFormat::F32: return "32-bit float";
    }
    return "?";
}

namespace {

// Scales by 2^(bits-1) in double (exact for every float), rounds to nearest, clamps.
inline std::int64_t toInt(float x, double scale, std::int64_t lo, std::int64_t hi) noexcept {
    if (!(x == x)) {  // NaN
        return 0;
    }
    const double v = std::nearbyint(static_cast<double>(x) * scale);
    if (v <= static_cast<double>(lo)) return lo;
    if (v >= static_cast<double>(hi)) return hi;
    return static_cast<std::int64_t>(v);
}

}  // namespace

void convertFloat(const float* in, std::size_t samples, SampleFormat f, void* out) noexcept {
    auto* bytes = static_cast<std::uint8_t*>(out);
    switch (f) {
        case SampleFormat::F32:
            std::memcpy(out, in, samples * sizeof(float));
            return;
        case SampleFormat::S16:
            for (std::size_t i = 0; i < samples; ++i) {
                const auto v = static_cast<std::uint16_t>(static_cast<std::int16_t>(toInt(in[i], 32768.0, -32768, 32767)));
                bytes[2 * i] = static_cast<std::uint8_t>(v & 0xFF);
                bytes[2 * i + 1] = static_cast<std::uint8_t>(v >> 8);
            }
            return;
        case SampleFormat::S24:
            for (std::size_t i = 0; i < samples; ++i) {
                const auto v = static_cast<std::uint32_t>(static_cast<std::int32_t>(toInt(in[i], 8388608.0, -8388608, 8388607)));
                bytes[3 * i] = static_cast<std::uint8_t>(v & 0xFF);
                bytes[3 * i + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
                bytes[3 * i + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
            }
            return;
        case SampleFormat::S32:
            for (std::size_t i = 0; i < samples; ++i) {
                const auto v = static_cast<std::uint32_t>(
                    static_cast<std::int32_t>(toInt(in[i], 2147483648.0, -2147483648LL, 2147483647LL)));
                bytes[4 * i] = static_cast<std::uint8_t>(v & 0xFF);
                bytes[4 * i + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
                bytes[4 * i + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
                bytes[4 * i + 3] = static_cast<std::uint8_t>(v >> 24);
            }
            return;
    }
}

}  // namespace mp::core::audio
