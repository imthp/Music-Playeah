#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "core/audio/output_backend.hpp"
#include "core/audio/replaygain.hpp"
#include "core/audio/signal_path.hpp"
#include "core/audio/track_info.hpp"

namespace mp::core::audio {

enum class PlaybackState { Stopped, Playing, Paused };

// A consistent picture of playback, safe to read from any thread (Engine::status()).
struct EngineStatus {
    PlaybackState state = PlaybackState::Stopped;
    bool hasTrack = false;
    std::uint64_t trackId = 0;   // the track you can hear right now
    std::int64_t positionMs = 0;
    std::int64_t durationMs = 0;
    TrackInfo info;
    float volume = 1.0f;
    std::uint64_t underruns = 0;  // times the audio callback found the ring empty mid-track
    int outputRate = 0;

    // ---- M11: the output and what happens to the audible track's samples
    bool outputOpen = false;
    OutputFormat output;          // what the device was opened with
    bool exclusiveWanted = false; // the setting (output.exclusive says whether it worked)
    std::string outputNote;       // why exclusive / the chosen device is not in use, "" when all is as asked
    GainDecision gain;            // ReplayGain applied to the audible track
    bool dop = false;             // the audible track goes out as DoP
    PathVerdict path;             // bit-perfect or why not
};

// Where the sound goes (Settings → Playback, D106, D107, D109).
struct OutputSettings {
    std::string deviceId;    // "" = system default (OutputDevice::id)
    bool exclusive = false;  // the device follows each track's rate and format; other apps are silent meanwhile
    bool dop = false;        // DSD as DoP (needs exclusive and a DoP DAC)
    bool operator==(const OutputSettings&) const = default;
};

// Makes sound cards. exclusive = false must always give something (the miniaudio output); exclusive = true may return
// nullptr (no exclusive backend on this platform). The app passes the WASAPI one on Windows (platform/win).
using BackendFactory = std::function<std::unique_ptr<OutputBackend>(bool exclusive)>;

// Events from the engine. Called on the engine's own thread, never the audio callback.
// Keep handlers short; the Qt layer just re-posts them to the UI thread.
class EngineListener {
public:
    virtual ~EngineListener() = default;
    // A track became audible: after play(), or when playback crossed into the "next" track.
    virtual void onTrackStarted(std::uint64_t /*trackId*/) {}
    virtual void onStateChanged(PlaybackState /*state*/) {}
    // The last queued track finished playing. The engine is now Stopped.
    virtual void onEndOfQueue() {}
    // A track couldn't be opened. Playback continues with whatever is next, if anything.
    virtual void onError(std::uint64_t /*trackId*/, const std::string& /*message*/) {}
    // M11: the device was (re)opened or closed: new rate, format, exclusive or not. Read status() for the details.
    virtual void onOutputChanged() {}
};

// Playback engine (SPEC §4, §5). Three threads take part:
//   caller (UI)   -> commands go into a queue; nothing here blocks on audio.
//   engine thread -> runs the commands, decodes with FFmpeg into the ring buffer,
//                    pre-opens the next track ~10 s early, keeps the status up to date.
//   audio thread  -> miniaudio's callback; only reads the ring (see Renderer).
//
// Gapless: the engine plays one track at a time but knows the next one (setNext). When the
// current track ends, the next one's audio is written straight after it in the same ring, so
// the sound card never sees a gap. The caller keeps the playlist; the engine only needs one
// track of look-ahead.
class Engine {
public:
    explicit Engine(EngineListener* listener = nullptr);
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Before start(): how sound cards are made. Default: the miniaudio output (null device when start() says so) and
    // no exclusive backend.
    void setBackendFactory(BackendFactory factory);
    // Before or after start(). Before: the first device is opened that way.
    void setOutput(OutputSettings settings);
    void setReplayGain(ReplayGainSettings settings);

    // Opens the audio device (shared mode; in exclusive mode the device is opened by the first play) and starts the
    // engine thread. nullDevice: run against a silent virtual device (tests, machines without sound).
    bool start(std::string& error, bool nullDevice = false);

    // All of these return immediately; the engine thread carries them out in order.
    void play(TrackRequest track);                    // drop everything, play this now
    void setNext(std::optional<TrackRequest> track);  // what follows the current track (gapless)
    void pause();
    void resume();
    void stop();
    void seek(std::int64_t ms);                       // within the audible track
    void setVolume(float volume);                     // 0..1 slider position (squared curve, D62)

    EngineStatus status() const;
    std::string deviceName() const;  // from status()
    int outputRate() const;          // the device's rate; 0 while no device is open

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace mp::core::audio
