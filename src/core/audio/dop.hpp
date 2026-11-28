#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mp::core::audio {

// DSD over PCM (DoP 1.1, M11, D109). Each PCM frame at DSD rate / 16 carries 16 DSD bits per channel in a 24-bit
// sample: the top byte is a marker that alternates 0x05 / 0xFA from frame to frame (the same in every channel of a
// frame), then the older DSD byte, then the newer one, each most significant bit first. A DAC that understands DoP sees
// the markers and plays DSD; one that does not plays it as (quiet, hissy) PCM.
//
// The packed 24-bit values travel through the float pipeline as v / 2^23, which float holds exactly, and leave the
// output as the same integers (convertFloat). Any gain change would break the markers, so the renderer passes DoP
// through untouched.
enum class DsdLayout {
    LsbPlanar,       // DSF: blocks per channel, least significant bit first
    MsbPlanar,
    LsbInterleaved,
    MsbInterleaved,  // DFF (DSDIFF): one byte per channel in turn, most significant bit first
};

std::uint8_t reverseBits(std::uint8_t b) noexcept;

// The 24-bit DoP sample (as a signed value) for one channel of one frame.
std::int32_t dopSample(bool secondMarker, std::uint8_t older, std::uint8_t newer) noexcept;

class DopPacker {
public:
    DopPacker(int channels, DsdLayout layout);

    // Which marker the next frame gets: false = 0x05, true = 0xFA. The engine sets it from the ring position at every
    // track start, so markers keep alternating across gapless joins (frame n always gets the marker of n's parity).
    void setPhase(bool second) noexcept { second_ = second; }
    bool phase() const noexcept { return second_; }
    // Drops a half frame left over from the last packet (after a seek).
    void reset() noexcept;

    // Packs one demuxed packet (`bytes` bytes of DSD in this layout) and appends the frames to `out` (interleaved
    // floats). A packet whose per-channel byte count is odd leaves one byte per channel for the next call.
    void push(const std::uint8_t* data, std::size_t bytes, std::vector<float>& out);

private:
    int channels_;
    DsdLayout layout_;
    bool second_ = false;
    std::vector<std::uint8_t> carry_;  // one waiting byte per channel (already MSB-first)
    bool haveCarry_ = false;
    std::vector<std::uint8_t> perChannel_;  // scratch: the packet regrouped per channel, MSB-first
};

}  // namespace mp::core::audio
