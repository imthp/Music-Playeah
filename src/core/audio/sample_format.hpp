#pragma once

#include <cstddef>
#include <cstdint>

namespace mp::core::audio {

// The sample format a sound card is fed (M11). Inside the app everything is float32 (SPEC §5); only the very last step,
// in the output's own thread, turns it into what the device was opened with.
//   F32    32-bit float (shared mode, D5)
//   S16    16-bit integer
//   S24    24-bit integer packed in 3 bytes
//   S32    32-bit integer; also "24 valid bits in a 32-bit container" (the low byte is then zero for 24-bit material)
enum class SampleFormat { F32, S16, S24, S32 };

int bytesPerSample(SampleFormat f) noexcept;
const char* sampleFormatName(SampleFormat f) noexcept;  // "32-bit float", "16-bit", "24-bit", "32-bit"

// Converts `samples` interleaved float samples to `f`, little-endian, into `out` (bytesPerSample(f) * samples bytes).
// Exact for integer sources (D105): a 16-bit value v arrives here as v / 32768 and leaves as v again, a 24-bit value as
// v / 2^23 the same way; larger containers get the value shifted up (16-bit material in S24/S32 stays bit-identical with
// zero padding). Values at or beyond +-1.0 are clamped to the format's range. No dither: dither would be noise added to
// a signal that needs none (the samples are already integers when nothing changed them).
void convertFloat(const float* in, std::size_t samples, SampleFormat f, void* out) noexcept;

}  // namespace mp::core::audio
