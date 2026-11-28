// M11: exact sample conversion, ReplayGain, DoP, the exclusive-mode format choice and the bit-perfect verdict, and the
// engine switching sample rates on an exclusive (fake) device.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/audio/decoder.hpp"
#include "core/audio/dop.hpp"
#include "core/audio/engine.hpp"
#include "core/audio/output.hpp"
#include "core/audio/replaygain.hpp"
#include "core/audio/sample_format.hpp"
#include "core/audio/signal_path.hpp"
#include "fake_output.hpp"
#include "wav_writer.hpp"

using namespace mp::core::audio;
using namespace std::chrono_literals;
using Catch::Approx;
namespace fs = std::filesystem;

namespace {

std::int32_t readLe(const std::uint8_t* p, int bytes) {
    std::uint32_t u = 0;
    for (int i = 0; i < bytes; ++i) u |= static_cast<std::uint32_t>(p[i]) << (8 * i);
    const int shift = 32 - 8 * bytes;
    return static_cast<std::int32_t>(u << shift) >> shift;  // sign-extend
}

// ---- a DSF file: 2 channels, DSD64, `blocks` blocks of 4096 bytes per channel; byte i of channel c = pattern(c, i)
std::uint8_t dsdByte(int c, std::size_t i) { return static_cast<std::uint8_t>(c == 0 ? (i * 7 + 3) : (i * 13 + 101)); }

template <typename T>
void put(std::ofstream& f, T v) {
    f.write(reinterpret_cast<const char*>(&v), sizeof(T));
}

fs::path writeDsf(const std::string& name, int blocks, std::uint64_t samplesPerChannel = 0) {
    const fs::path path = fs::temp_directory_path() / ("mp_test_" + name + ".dsf");
    std::ofstream f(path, std::ios::binary);
    const std::uint64_t perChannel = 4096ull * static_cast<std::uint64_t>(blocks);
    const std::uint64_t dataBytes = perChannel * 2;
    if (samplesPerChannel == 0) samplesPerChannel = perChannel * 8;
    f.write("DSD ", 4);
    put<std::uint64_t>(f, 28);
    put<std::uint64_t>(f, 28 + 52 + 12 + dataBytes);
    put<std::uint64_t>(f, 0);
    f.write("fmt ", 4);
    put<std::uint64_t>(f, 52);
    put<std::uint32_t>(f, 1);          // version
    put<std::uint32_t>(f, 0);          // DSD raw
    put<std::uint32_t>(f, 2);          // stereo
    put<std::uint32_t>(f, 2);          // channels
    put<std::uint32_t>(f, 2'822'400);  // DSD64
    put<std::uint32_t>(f, 1);          // LSB first
    put<std::uint64_t>(f, samplesPerChannel);
    put<std::uint32_t>(f, 4096);
    put<std::uint32_t>(f, 0);
    f.write("data", 4);
    put<std::uint64_t>(f, 12 + dataBytes);
    for (int b = 0; b < blocks; ++b) {
        for (int c = 0; c < 2; ++c) {
            for (std::size_t i = 0; i < 4096; ++i) {
                put<std::uint8_t>(f, dsdByte(c, static_cast<std::size_t>(b) * 4096 + i));
            }
        }
    }
    return path;
}

// ---- an MP3 of silent frames with ID3v2.3 TXXX ReplayGain tags
void putBe32(std::ofstream& f, std::uint32_t v) {
    const char b[4] = {static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v)};
    f.write(b, 4);
}

fs::path writeTaggedMp3(const std::string& name, const std::map<std::string, std::string>& txxx) {
    std::string frames;
    for (const auto& [k, v] : txxx) {
        std::string body;
        body += '\0';  // ISO-8859-1
        body += k;
        body += '\0';
        body += v;
        frames += "TXXX";
        const auto n = static_cast<std::uint32_t>(body.size());
        frames += static_cast<char>(n >> 24);
        frames += static_cast<char>(n >> 16);
        frames += static_cast<char>(n >> 8);
        frames += static_cast<char>(n);
        frames += std::string("\0\0", 2);
        frames += body;
    }
    const fs::path path = fs::temp_directory_path() / ("mp_test_" + name + ".mp3");
    std::ofstream f(path, std::ios::binary);
    f.write("ID3\x03\x00\x00", 6);
    const auto size = static_cast<std::uint32_t>(frames.size());
    const char ss[4] = {static_cast<char>((size >> 21) & 0x7F), static_cast<char>((size >> 14) & 0x7F),
                        static_cast<char>((size >> 7) & 0x7F), static_cast<char>(size & 0x7F)};
    f.write(ss, 4);
    f.write(frames.data(), static_cast<std::streamsize>(frames.size()));
    // MPEG-1 Layer III, 128 kbps, 44.1 kHz, stereo: 417-byte frames; all-zero side info decodes as silence.
    for (int i = 0; i < 40; ++i) {
        putBe32(f, 0xFFFB9000u);
        const std::string zeros(413, '\0');
        f.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
    }
    return path;
}

struct Events : EngineListener {
    std::mutex m;
    std::condition_variable cv;
    std::vector<std::string> list;
    void add(std::string e) {
        {
            std::lock_guard l(m);
            list.push_back(std::move(e));
        }
        cv.notify_all();
    }
    void onTrackStarted(std::uint64_t id) override { add("start " + std::to_string(id)); }
    void onEndOfQueue() override { add("end"); }
    void onError(std::uint64_t id, const std::string& msg) override { add("error " + std::to_string(id) + " " + msg); }
    bool waitFor(const std::string& e, std::chrono::milliseconds t) {
        std::unique_lock l(m);
        return cv.wait_for(l, t, [&] { return std::find(list.begin(), list.end(), e) != list.end(); });
    }
};

// Finds where `want` (a run of 16-bit stereo frames) starts inside a captured S16 byte stream; -1 if absent.
long findFrames(const std::vector<std::uint8_t>& bytes, std::size_t firstFrame, std::size_t count) {
    const std::size_t frames = bytes.size() / 4;
    for (std::size_t at = 0; at + count <= frames; ++at) {
        bool ok = true;
        for (std::size_t i = 0; i < count && ok; ++i) {
            const auto l = readLe(&bytes[(at + i) * 4], 2);
            const auto r = readLe(&bytes[(at + i) * 4 + 2], 2);
            ok = l == mp::test::sampleAt(firstFrame + i, 0) && r == mp::test::sampleAt(firstFrame + i, 1);
        }
        if (ok) return static_cast<long>(at);
    }
    return -1;
}

}  // namespace

// ------------------------------------------------------------------ sample conversion

TEST_CASE("Float to integer output is exact for 16- and 24-bit material", "[audiophile]") {
    std::vector<float> in;
    for (int v = -32768; v <= 32767; ++v) in.push_back(static_cast<float>(v) / 32768.0f);
    std::vector<std::uint8_t> out(in.size() * 4);

    convertFloat(in.data(), in.size(), SampleFormat::S16, out.data());
    bool exact = true;
    for (std::size_t i = 0; i < in.size(); ++i) exact = exact && readLe(&out[i * 2], 2) == static_cast<int>(i) - 32768;
    CHECK(exact);

    // 16-bit material in a 24- and a 32-bit container: the same value, shifted up, zero padding.
    convertFloat(in.data(), in.size(), SampleFormat::S24, out.data());
    exact = true;
    for (std::size_t i = 0; i < in.size(); ++i) exact = exact && readLe(&out[i * 3], 3) == (static_cast<int>(i) - 32768) * 256;
    CHECK(exact);
    convertFloat(in.data(), in.size(), SampleFormat::S32, out.data());
    exact = true;
    for (std::size_t i = 0; i < in.size(); ++i) exact = exact && readLe(&out[i * 4], 4) == (static_cast<int>(i) - 32768) * 65536;
    CHECK(exact);

    // Every 24-bit value (in steps that hit both ends and odd values).
    std::vector<float> in24;
    std::vector<int> want;
    for (int v = -8388608; v <= 8388607; v += 977) {
        in24.push_back(static_cast<float>(v) / 8388608.0f);
        want.push_back(v);
    }
    in24.push_back(8388607.0f / 8388608.0f);
    want.push_back(8388607);
    std::vector<std::uint8_t> o24(in24.size() * 4);
    convertFloat(in24.data(), in24.size(), SampleFormat::S24, o24.data());
    exact = true;
    for (std::size_t i = 0; i < in24.size(); ++i) exact = exact && readLe(&o24[i * 3], 3) == want[i];
    CHECK(exact);
    convertFloat(in24.data(), in24.size(), SampleFormat::S32, o24.data());
    exact = true;
    for (std::size_t i = 0; i < in24.size(); ++i) exact = exact && readLe(&o24[i * 4], 4) == want[i] * 256;
    CHECK(exact);

    // Over full scale is clamped, not wrapped.
    const float loud[] = {1.0f, 1.7f, -1.0f, -3.0f};
    std::uint8_t o[16];
    convertFloat(loud, 4, SampleFormat::S16, o);
    CHECK(readLe(o, 2) == 32767);
    CHECK(readLe(o + 2, 2) == 32767);
    CHECK(readLe(o + 4, 2) == -32768);
    CHECK(readLe(o + 6, 2) == -32768);
    convertFloat(loud, 4, SampleFormat::S32, o);
    CHECK(readLe(o, 4) == 2147483647);
    CHECK(readLe(o + 12, 4) == -2147483647 - 1);
}

// ------------------------------------------------------------------ ReplayGain

TEST_CASE("ReplayGain texts are parsed strictly", "[audiophile]") {
    CHECK(parseGainText("-6.54 dB") == Approx(-6.54));
    CHECK(parseGainText("+1.20 dB") == Approx(1.2));
    CHECK(parseGainText("-6,54 dB") == Approx(-6.54));
    CHECK(parseGainText("  3 ") == Approx(3.0));
    CHECK_FALSE(parseGainText("loud"));
    CHECK_FALSE(parseGainText("-6.5 volts"));
    CHECK_FALSE(parseGainText("99 dB"));
    CHECK_FALSE(parseGainText(""));
    CHECK(parsePeakText("0.988212") == Approx(0.988212));
    CHECK(parsePeakText("1.2") == Approx(1.2));
    CHECK_FALSE(parsePeakText("-0.5"));
    CHECK_FALSE(parsePeakText("nan"));

    std::map<std::string, std::string> tags{{"REPLAYGAIN_TRACK_GAIN", "-7.10 dB"}, {"REPLAYGAIN_TRACK_PEAK", "0.95"},
                                            {"REPLAYGAIN_ALBUM_GAIN", "-8.00 dB"}};
    auto lookup = [&](const char* k) -> std::optional<std::string> {
        const auto it = tags.find(k);
        return it == tags.end() ? std::nullopt : std::optional<std::string>(it->second);
    };
    auto t = readReplayGain(lookup);
    CHECK(t.trackGain == Approx(-7.1));
    CHECK(t.trackPeak == Approx(0.95));
    CHECK(t.albumGain == Approx(-8.0));
    CHECK_FALSE(t.albumPeak);

    // Opus R128 gains (Q7.8, -23 LUFS reference) when the ReplayGain ones are missing.
    tags = {{"R128_TRACK_GAIN", "-512"}};
    t = readReplayGain(lookup);
    CHECK(t.trackGain == Approx(-2.0 + 5.0));
}

TEST_CASE("decideGain picks track or album gain, adds preamp and keeps peaks under full scale", "[audiophile]") {
    ReplayGainTags tags;
    tags.trackGain = -6.0;
    tags.trackPeak = 0.5;
    tags.albumGain = -9.0;
    tags.albumPeak = 0.9;

    ReplayGainSettings s;
    CHECK(decideGain(tags, s, true).source == GainDecision::Source::None);
    CHECK(decideGain(tags, s, true).linear == 1.0f);

    s.mode = ReplayGainMode::Track;
    auto d = decideGain(tags, s, true);
    CHECK(d.source == GainDecision::Source::Track);
    CHECK(d.db == Approx(-6.0));
    CHECK(d.linear == Approx(std::pow(10.0, -6.0 / 20.0)));

    s.mode = ReplayGainMode::Album;
    CHECK(decideGain(tags, s, false).db == Approx(-9.0));

    s.mode = ReplayGainMode::Auto;
    CHECK(decideGain(tags, s, true).source == GainDecision::Source::Album);
    CHECK(decideGain(tags, s, false).source == GainDecision::Source::Track);

    // Fallbacks: album mode without album gain uses the track gain, and the reverse.
    ReplayGainTags onlyTrack;
    onlyTrack.trackGain = -3.0;
    s.mode = ReplayGainMode::Album;
    CHECK(decideGain(onlyTrack, s, true).source == GainDecision::Source::Track);
    ReplayGainTags onlyAlbum;
    onlyAlbum.albumGain = -4.0;
    s.mode = ReplayGainMode::Track;
    CHECK(decideGain(onlyAlbum, s, true).source == GainDecision::Source::Album);

    // Untagged files get their own value; preamp is for tagged ones.
    s.untaggedDb = -5.0;
    s.preampDb = 2.0;
    d = decideGain(ReplayGainTags{}, s, true);
    CHECK(d.source == GainDecision::Source::Untagged);
    CHECK(d.db == Approx(-5.0));
    CHECK(decideGain(tags, s, true).db == Approx(-4.0));

    // Clipping prevention: a +10 dB gain on a 0.5 peak may only reach +6.02 dB.
    ReplayGainTags quiet;
    quiet.trackGain = 10.0;
    quiet.trackPeak = 0.5;
    s.preampDb = 0.0;
    d = decideGain(quiet, s, true);
    CHECK(d.limited);
    CHECK(d.db == Approx(6.0206).margin(1e-3));
    CHECK(d.linear * 0.5f == Approx(1.0f).margin(1e-5));
    s.preventClipping = false;
    CHECK(decideGain(quiet, s, true).db == Approx(10.0));

    // No peak known: a boost is capped at 0 dB, a cut is not touched.
    s.preventClipping = true;
    ReplayGainTags noPeak;
    noPeak.trackGain = 4.0;
    d = decideGain(noPeak, s, true);
    CHECK(d.db == 0.0);
    CHECK(d.linear == 1.0f);
    noPeak.trackGain = -4.0;
    CHECK(decideGain(noPeak, s, true).db == Approx(-4.0));

    CHECK(replayGainModeFromKey(replayGainModeKey(ReplayGainMode::Auto)) == ReplayGainMode::Auto);
    CHECK(replayGainModeFromKey("bogus") == ReplayGainMode::Off);
}

TEST_CASE("The decoder reads ReplayGain from ID3 TXXX frames", "[audiophile][decoder]") {
    const auto path = writeTaggedMp3("rg", {{"REPLAYGAIN_TRACK_GAIN", "-7.25 dB"},
                                            {"REPLAYGAIN_TRACK_PEAK", "0.912"},
                                            {"REPLAYGAIN_ALBUM_GAIN", "-8.5 dB"}});
    std::string error;
    auto d = Decoder::open(path.string(), 44'100, 2, error);
    REQUIRE(d);
    CHECK(d->info().codec == "MP3");
    const auto& rg = d->info().replayGain;
    REQUIRE(rg.trackGain);
    CHECK(*rg.trackGain == Approx(-7.25));
    REQUIRE(rg.trackPeak);
    CHECK(*rg.trackPeak == Approx(0.912));
    REQUIRE(rg.albumGain);
    CHECK(*rg.albumGain == Approx(-8.5));

    const auto plain = mp::test::writeWav("rg_none", 0, 1000, 44'100);
    auto w = Decoder::open(plain.string(), 44'100, 2, error);
    REQUIRE(w);
    CHECK_FALSE(w->info().replayGain.any());
}

// ------------------------------------------------------------------ DoP

TEST_CASE("DoP packs 16 DSD bits per frame behind alternating markers", "[audiophile][dop]") {
    CHECK(reverseBits(0x01) == 0x80);
    CHECK(reverseBits(0xF0) == 0x0F);
    CHECK(reverseBits(0b10110010) == 0b01001101);
    CHECK(dopSample(false, 0x12, 0x34) == 0x051234);
    CHECK(dopSample(true, 0x12, 0x34) == static_cast<std::int32_t>(0xFA1234u) - 0x1000000);

    // DFF-style interleaved MSB-first bytes: L0 R0 L1 R1 ...
    DopPacker p(2, DsdLayout::MsbInterleaved);
    const std::uint8_t data[] = {0xA1, 0xB1, 0xA2, 0xB2, 0xA3, 0xB3, 0xA4, 0xB4, 0xA5, 0xB5};
    std::vector<float> out;
    p.push(data, 6, out);  // 3 bytes per channel: one frame now, one byte carried
    REQUIRE(out.size() == 2);
    std::vector<std::uint8_t> bytes(out.size() * 3);
    convertFloat(out.data(), out.size(), SampleFormat::S24, bytes.data());
    // Little-endian 24-bit: newer, older, marker.
    CHECK(bytes == std::vector<std::uint8_t>{0xA2, 0xA1, 0x05, 0xB2, 0xB1, 0x05});
    p.push(data + 6, 4, out);  // + 2 per channel: with the carried byte, one more frame and one byte left
    REQUIRE(out.size() == 4);
    bytes.resize(out.size() * 3);
    convertFloat(out.data(), out.size(), SampleFormat::S24, bytes.data());
    CHECK(std::vector<std::uint8_t>(bytes.begin() + 6, bytes.end()) ==
          std::vector<std::uint8_t>{0xA4, 0xA3, 0xFA, 0xB4, 0xB3, 0xFA});

    // DSF-style planar LSB-first: channel blocks, bits reversed.
    DopPacker q(2, DsdLayout::LsbPlanar);
    q.setPhase(true);
    const std::uint8_t planar[] = {0x01, 0x02, 0x80, 0x40};  // L: 01 02, R: 80 40
    out.clear();
    q.push(planar, 4, out);
    REQUIRE(out.size() == 2);
    bytes.resize(6);
    convertFloat(out.data(), 2, SampleFormat::S24, bytes.data());
    CHECK(bytes == std::vector<std::uint8_t>{0x40, 0x80, 0xFA, 0x02, 0x01, 0xFA});
    CHECK_FALSE(q.phase());
}

TEST_CASE("A DSF file decodes as DoP frames, or as PCM without DoP", "[audiophile][dop][decoder]") {
    // 3 blocks, but the header says only 2.5 blocks of samples: the padding after that must not be played.
    const auto path = writeDsf("dop", 3, 4096ull * 8 * 5 / 2);
    std::string error;
    auto d = Decoder::open(path.string(), DecoderOptions{176'400, 2, true}, error);
    REQUIRE(d);
    CHECK(d->info().dsd);
    CHECK(d->info().sampleRate == 2'822'400);
    REQUIRE(d->dop());
    std::vector<float> all;
    std::vector<float> buf(1000 * 2);
    for (;;) {
        const std::size_t n = d->read(buf.data(), 1000);
        all.insert(all.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n * 2));
        if (n < 1000) break;
    }
    CHECK(d->finished());
    CHECK(all.size() / 2 == 4096 * 5 / 2 / 2);  // 2.5 blocks of 4096 bytes, 2 bytes per frame
    std::vector<std::uint8_t> bytes(all.size() * 3);
    convertFloat(all.data(), all.size(), SampleFormat::S24, bytes.data());
    bool ok = true;
    for (std::size_t f = 0; f < all.size() / 2 && ok; ++f) {
        for (int c = 0; c < 2; ++c) {
            const std::uint8_t* s = &bytes[(f * 2 + static_cast<std::size_t>(c)) * 3];
            ok = ok && s[2] == (f % 2 == 0 ? 0x05 : 0xFA) && s[1] == reverseBits(dsdByte(c, 2 * f)) &&
                 s[0] == reverseBits(dsdByte(c, 2 * f + 1));
        }
    }
    CHECK(ok);

    // Wrong rate for DoP: falls back to PCM conversion.
    auto pcm = Decoder::open(path.string(), DecoderOptions{88'200, 2, true}, error);
    REQUIRE(pcm);
    CHECK_FALSE(pcm->dop());
    CHECK(pcm->read(buf.data(), 1000) == 1000);
}

// ------------------------------------------------------------------ format choice and verdict

TEST_CASE("Exclusive mode asks for the track's own format first", "[audiophile]") {
    TrackInfo flac;
    flac.codec = "FLAC";
    flac.lossless = true;
    flac.sampleRate = 96'000;
    flac.bitDepth = 24;
    flac.channels = 2;
    CHECK_FALSE(wantedFormat(flac, false, false).exclusive);
    auto w = wantedFormat(flac, true, false);
    CHECK(w.rate == 96'000);
    CHECK(w.bits == 24);
    auto c = exclusiveCandidates(w);
    REQUIRE(c.size() >= 4);
    CHECK(c[0] == ExclusiveCandidate{96'000, 2, 24, false});
    CHECK(c[1] == ExclusiveCandidate{192'000, 2, 24, false});
    CHECK(c[2] == ExclusiveCandidate{384'000, 2, 24, false});
    CHECK(std::find(c.begin(), c.end(), ExclusiveCandidate{48'000, 2, 24, false}) != c.end());

    TrackInfo cd = flac;
    cd.sampleRate = 44'100;
    cd.bitDepth = 16;
    cd.channels = 1;
    w = wantedFormat(cd, true, false);
    CHECK(w.bits == 16);
    c = exclusiveCandidates(w);
    CHECK(c[0] == ExclusiveCandidate{44'100, 2, 16, false});  // mono asks for stereo first
    CHECK(c[1] == ExclusiveCandidate{44'100, 1, 16, false});
    CHECK(w.sameDevice(wantedFormat(cd, true, false)));
    CHECK_FALSE(w.sameDevice(wantedFormat(flac, true, false)));

    TrackInfo dsd;
    dsd.codec = "DSD";
    dsd.dsd = true;
    dsd.lossless = true;
    dsd.sampleRate = 2'822'400;
    dsd.channels = 2;
    w = wantedFormat(dsd, true, true);
    CHECK(w.dop);
    CHECK(w.rate == 176'400);
    c = exclusiveCandidates(w);
    CHECK(c[0] == ExclusiveCandidate{176'400, 2, 24, true});
    CHECK(c[1] == ExclusiveCandidate{88'200, 2, 24, false});
    w = wantedFormat(dsd, true, false);
    CHECK_FALSE(w.dop);
    CHECK(w.rate == 88'200);
    dsd.sampleRate = 11'289'600;  // DSD256
    CHECK(wantedFormat(dsd, true, false).rate == 176'400);
    CHECK(wantedFormat(dsd, true, true).rate == 705'600);
}

TEST_CASE("Bit-perfect only when nothing changes the samples", "[audiophile]") {
    PathFacts f;
    f.source.codec = "FLAC";
    f.source.lossless = true;
    f.source.sampleRate = 44'100;
    f.source.bitDepth = 16;
    f.source.channels = 2;
    f.output.exclusive = true;
    f.output.sampleRate = 44'100;
    f.output.channels = 2;
    f.output.format = SampleFormat::S24;
    f.output.validBits = 24;
    CHECK(assessPath(f).bitPerfect);

    auto with = [&](auto change) {
        PathFacts g = f;
        change(g);
        return assessPath(g);
    };
    CHECK(with([](PathFacts& g) { g.output.exclusive = false; g.output.format = SampleFormat::F32; }).reasons.front().find("Shared") == 0);
    CHECK(with([](PathFacts& g) { g.output.sampleRate = 48'000; }).reasons == std::vector<std::string>{"Resampled 44.1 → 48 kHz"});
    CHECK(with([](PathFacts& g) { g.unityVolume = false; }).reasons == std::vector<std::string>{"Volume below 100 %"});
    CHECK(with([](PathFacts& g) { g.gainDb = -6.2; }).reasons == std::vector<std::string>{"ReplayGain -6.2 dB"});
    CHECK(with([](PathFacts& g) { g.source.bitDepth = 24; g.output.validBits = 16; g.output.format = SampleFormat::S16; })
              .reasons == std::vector<std::string>{"Output has fewer bits (24 → 16)"});
    CHECK(with([](PathFacts& g) { g.source.lossless = false; g.source.bitDepth = 0; }).reasons == std::vector<std::string>{"Lossy source"});
    CHECK(with([](PathFacts& g) { g.source.channels = 1; }).reasons == std::vector<std::string>{"Mono sent as stereo"});
    CHECK(with([](PathFacts& g) { g.eq = true; }).reasons == std::vector<std::string>{"Equalizer on"});

    // DSD: only DoP is bit-perfect (and the volume cannot touch it).
    PathFacts d = f;
    d.source = {};
    d.source.codec = "DSD";
    d.source.dsd = true;
    d.source.lossless = true;
    d.source.sampleRate = 2'822'400;
    d.source.channels = 2;
    d.output.sampleRate = 176'400;
    d.dop = true;
    d.unityVolume = false;
    CHECK(assessPath(d).bitPerfect);
    d.dop = false;
    d.output.sampleRate = 88'200;
    d.unityVolume = true;
    CHECK(assessPath(d).reasons == std::vector<std::string>{"DSD converted to PCM"});
}

TEST_CASE("The renderer passes DoP through untouched", "[audiophile][renderer]") {
    FrameRing ring(4096, 2);
    Renderer r(ring, 176'400, 10.0, 0.0, /*passthrough=*/true);
    r.setVolume(0.3f);
    std::vector<float> in(200);
    for (std::size_t i = 0; i < in.size(); ++i) in[i] = static_cast<float>(dopSample(i % 4 >= 2, 0x69, 0x96)) / 8388608.0f;
    ring.write(in.data(), 100);
    r.setExpectingData(true);
    std::vector<float> out(200);
    r.render(out.data(), 100);
    CHECK(out == in);
    CHECK(r.unityGain());
    ring.write(in.data(), 100);
    r.setPaused(true);
    r.render(out.data(), 50);
    CHECK(std::all_of(out.begin(), out.begin() + 100, [](float v) { return v == 0.0f; }));
    CHECK(ring.availableFrames() == 100);  // paused: nothing consumed
}

// ------------------------------------------------------------------ engine on an exclusive device

namespace {

struct Rig {
    mp::test::FakeLog log;
    std::set<int> rates{44'100, 48'000, 88'200, 96'000, 176'400};
    std::string refuse;
    Events events;
    Engine engine{&events};

    explicit Rig(bool exclusive = true, bool dop = false) {
        engine.setBackendFactory([this](bool ex) -> std::unique_ptr<OutputBackend> {
            if (ex) return std::make_unique<mp::test::FakeExclusiveOutput>(log, rates, refuse);
            return std::make_unique<AudioOutput>(true);
        });
        engine.setOutput(OutputSettings{"", exclusive, dop});
    }
};

}  // namespace

TEST_CASE("Exclusive mode follows each track's rate and delivers the samples bit for bit", "[audiophile][engine]") {
    const auto a = mp::test::writeWav("excl_a", 0, 44'100 / 2, 44'100);
    const auto b = mp::test::writeWav("excl_b", 30'000, 48'000 / 2, 48'000);
    const auto c = mp::test::writeWav("excl_c", 60'000, 48'000 / 4, 48'000);
    Rig rig;
    std::string error;
    REQUIRE(rig.engine.start(error, true));
    CHECK_FALSE(rig.engine.status().outputOpen);  // exclusive: nothing held until something plays

    rig.engine.play({1, a.string()});
    rig.engine.setNext(TrackRequest{2, b.string()});
    REQUIRE(rig.events.waitFor("start 1", 3s));
    std::this_thread::sleep_for(50ms);
    auto s = rig.engine.status();
    CHECK(s.outputOpen);
    CHECK(s.output.exclusive);
    CHECK(s.output.sampleRate == 44'100);
    CHECK(s.output.format == SampleFormat::S16);
    CHECK(s.path.bitPerfect);
    rig.engine.setVolume(0.5f);
    std::this_thread::sleep_for(30ms);
    CHECK_FALSE(rig.engine.status().path.bitPerfect);
    rig.engine.setVolume(1.0f);

    REQUIRE(rig.events.waitFor("start 2", 3s));
    rig.engine.setNext(TrackRequest{3, c.string()});  // same rate as 2: joined without reopening
    std::this_thread::sleep_for(50ms);
    s = rig.engine.status();
    CHECK(s.output.sampleRate == 48'000);
    CHECK(s.path.bitPerfect);
    REQUIRE(rig.events.waitFor("end", 4s));
    std::this_thread::sleep_for(50ms);
    CHECK_FALSE(rig.engine.status().outputOpen);  // let go at the end of the queue

    const auto opens = rig.log.openList();
    REQUIRE(opens.size() == 2);
    CHECK(opens[0].rate == 44'100);
    CHECK(opens[1].rate == 48'000);

    // Every track arrives unchanged after the first 10 ms (a device that was just opened fades in; the volume was
    // changed for a moment later in track 1).
    const auto first = rig.log.bytesOf(0);
    const auto second = rig.log.bytesOf(1);
    CHECK(findFrames(first, 500, 1'500) >= 0);
    const long at = findFrames(second, 30'000 + 2'000, 22'000);
    REQUIRE(at >= 0);
    // b and c are one gapless stream: c's first frame follows b's last one directly.
    const long cAt = findFrames(second, 60'000, 12'000);
    CHECK(cAt == at - 2'000 + 24'000);
}

TEST_CASE("Exclusive mode falls back to shared with a note when the device refuses", "[audiophile][engine]") {
    const auto a = mp::test::writeWav("excl_busy", 0, 44'100 / 4, 44'100);
    Rig rig;
    rig.refuse = "The device is in use by another program";
    std::string error;
    REQUIRE(rig.engine.start(error, true));
    rig.engine.play({1, a.string()});
    REQUIRE(rig.events.waitFor("start 1", 3s));
    const auto s = rig.engine.status();
    CHECK(s.outputOpen);
    CHECK_FALSE(s.output.exclusive);
    CHECK(s.exclusiveWanted);
    CHECK(s.outputNote.find("in use by another program") != std::string::npos);
    CHECK_FALSE(s.path.bitPerfect);
    REQUIRE(rig.events.waitFor("end", 3s));
}

TEST_CASE("Switching to exclusive mode mid-track carries on from the same place", "[audiophile][engine]") {
    const auto a = mp::test::writeWav("excl_switch", 0, 44'100 * 2, 44'100);
    Rig rig(/*exclusive=*/false);
    std::string error;
    REQUIRE(rig.engine.start(error, true));
    rig.engine.play({1, a.string()});
    REQUIRE(rig.events.waitFor("start 1", 3s));
    std::this_thread::sleep_for(500ms);
    const auto before = rig.engine.status().positionMs;
    rig.engine.setOutput(OutputSettings{"", true, false});
    std::this_thread::sleep_for(200ms);
    const auto s = rig.engine.status();
    CHECK(s.output.exclusive);
    CHECK(s.trackId == 1);
    CHECK(s.positionMs >= before);
    CHECK(s.positionMs < before + 600);
    const auto opens = rig.log.openList();
    REQUIRE(opens.size() == 1);
    // The new device starts near where the shared one was, not at the beginning.
    const auto bytes = rig.log.bytesOf(0);
    const std::size_t frame = static_cast<std::size_t>(before) * 44'100 / 1000;
    CHECK(findFrames(bytes, frame + 2'000, 2'000) >= 0);
    CHECK(findFrames(bytes, 1'000, 1'000) < 0);
}

TEST_CASE("ReplayGain scales the samples on the way to the ring", "[audiophile][engine]") {
    const auto a = mp::test::writeWav("rg_engine", 0, 44'100 / 2, 44'100);
    Rig rig;
    ReplayGainSettings g;
    g.mode = ReplayGainMode::Track;
    g.untaggedDb = -6.0;
    rig.engine.setReplayGain(g);
    std::string error;
    REQUIRE(rig.engine.start(error, true));
    rig.engine.play({1, a.string()});
    REQUIRE(rig.events.waitFor("start 1", 3s));
    std::this_thread::sleep_for(50ms);
    const auto s = rig.engine.status();
    CHECK(s.gain.source == GainDecision::Source::Untagged);
    CHECK(s.gain.db == Approx(-6.0));
    CHECK_FALSE(s.path.bitPerfect);
    REQUIRE(rig.events.waitFor("end", 3s));
    // Frame 5000 left channel, scaled by 10^(-6/20) and rounded to 16 bits.
    const auto bytes = rig.log.bytesOf(0);
    const float gain = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
    bool found = false;
    for (std::size_t at = 0; at + 4 <= bytes.size() / 4 && !found; ++at) {
        bool ok = true;
        for (std::size_t i = 0; i < 4 && ok; ++i) {
            const float want = mp::test::asFloat(mp::test::sampleAt(5'000 + i, 0)) * gain;
            ok = std::abs(readLe(&bytes[(at + i) * 4], 2) - std::lrint(want * 32768.0f)) <= 1;
        }
        found = ok;
    }
    CHECK(found);
}

TEST_CASE("DSD goes out as DoP on an exclusive device, with markers alternating across the join", "[audiophile][engine][dop]") {
    const auto a = writeDsf("dop_engine_a", 9);  // 9 blocks: 18,432 frames, about 0.1 s
    const auto b = writeDsf("dop_engine_b", 9);
    Rig rig(true, /*dop=*/true);
    std::string error;
    REQUIRE(rig.engine.start(error, true));
    rig.engine.play({1, a.string()});
    rig.engine.setNext(TrackRequest{2, b.string()});
    REQUIRE(rig.events.waitFor("start 1", 3s));
    const auto s = rig.engine.status();
    CHECK(s.dop);
    CHECK(s.output.sampleRate == 176'400);
    CHECK(s.path.bitPerfect);
    REQUIRE(rig.events.waitFor("end", 4s));
    const auto opens = rig.log.openList();
    REQUIRE(opens.size() == 1);
    CHECK(opens[0].format == SampleFormat::S24);
    const auto bytes = rig.log.bytesOf(0);
    // Every non-silent frame carries a marker, and markers alternate without a repeat over the whole stream.
    std::size_t frames = 0;
    int last = -1;
    bool alternate = true;
    for (std::size_t f = 0; f < bytes.size() / 6; ++f) {
        const std::uint8_t m = bytes[f * 6 + 2];
        if (m == 0 && bytes[f * 6] == 0 && bytes[f * 6 + 1] == 0) {
            last = -1;  // silence before / after
            continue;
        }
        if (m != 0x05 && m != 0xFA) {
            alternate = false;
            break;
        }
        if (last >= 0 && m == last) {
            alternate = false;
            break;
        }
        last = m;
        ++frames;
    }
    CHECK(alternate);
    CHECK(frames == 2 * 9 * 4096 / 2);
}
