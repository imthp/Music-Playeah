#include "core/audio/engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "core/audio/decoder.hpp"
#include "core/audio/frame_ring.hpp"
#include "core/audio/output.hpp"
#include "core/audio/renderer.hpp"

namespace mp::core::audio {

namespace {

constexpr double kRingSeconds = 1.5;           // decoded audio kept ahead of the sound card
constexpr double kPrerollMs = 250.0;           // buffered before starting after a play or seek
constexpr std::size_t kChunkFrames = 4096;      // decode in pieces of this size
constexpr std::size_t kMinFreeFrames = 1024;    // don't wake up to write tiny bits
constexpr std::int64_t kPreopenMs = 10'000;     // open the next track this long before the end
constexpr auto kPollPlaying = std::chrono::milliseconds(5);   // keeps the ring topped up
constexpr auto kPollPaused = std::chrono::milliseconds(20);   // status still settles after the fade-out
constexpr auto kPollStopped = std::chrono::milliseconds(100);

struct Command {
    enum class Kind { Play, SetNext, Pause, Resume, Stop, Seek, Volume, Output, Gain, Quit };
    Kind kind;
    std::optional<TrackRequest> track;
    std::int64_t ms = 0;
    OutputSettings output;
    ReplayGainSettings gain;
};

}  // namespace

struct Engine::Impl {
    EngineListener* listener = nullptr;
    BackendFactory factory;
    bool nullDevice = false;

    // ---- shared, guarded ----
    std::mutex commandMutex;
    std::condition_variable commandCv;
    std::deque<Command> commands;

    mutable std::mutex statusMutex;
    EngineStatus status;

    std::thread thread;
    std::atomic<float> volume{1.0f};

    // ---- engine thread only (and start(), before the thread runs) ----
    OutputSettings settings;
    ReplayGainSettings rgSettings;
    std::unique_ptr<OutputBackend> backend;   // null while no device is open
    OutputFormat outFormat;
    WantedFormat openWanted;                  // what the open device was set up for (key for gapless, D106)
    bool outputDop = false;                   // the open device carries DoP
    std::string outputNote;
    std::unique_ptr<FrameRing> ring;          // always exists (a placeholder while no device is open)
    std::unique_ptr<Renderer> renderer;
    int rate = 44'100;
    int channels = 2;

    struct Current {
        TrackRequest request;
        std::unique_ptr<Decoder> decoder;
        std::uint64_t serial = 0;
        GainDecision gain;
        float appliedGain = 1.0f;  // the gain the last chunk ended on (changes ramp over one chunk)
    };
    // Where in the ring a track (or a seek inside it) begins. The audible track is the last
    // boundary at or before the ring's read position.
    struct Boundary {
        std::uint64_t ringPos = 0;
        TrackRequest request;
        TrackInfo info;
        std::int64_t startFrame = 0;  // track time at ringPos, in output frames
        std::uint64_t serial = 0;     // one per track start; a seek keeps it
        GainDecision gain;
        bool dop = false;
    };
    // The next track needs the device reopened (another rate in exclusive mode): it waits until the ring has played out.
    struct PendingSwitch {
        TrackRequest request;
        WantedFormat wanted;
    };

    std::optional<Current> current;            // being decoded
    std::optional<TrackRequest> nextRequest;
    std::unique_ptr<Decoder> nextDecoder;      // pre-opened
    std::optional<PendingSwitch> pendingSwitch;
    std::deque<Boundary> boundaries;
    PlaybackState state = PlaybackState::Stopped;
    bool decodingDone = true;
    std::uint64_t serialCounter = 0;
    std::uint64_t announcedSerial = 0;
    std::vector<float> scratch;

    void post(Command c) {
        {
            std::lock_guard lock(commandMutex);
            commands.push_back(std::move(c));
        }
        commandCv.notify_one();
    }

    void run() {
        for (;;) {
            std::deque<Command> batch;
            {
                std::unique_lock lock(commandMutex);
                const auto wait = state == PlaybackState::Playing  ? kPollPlaying
                                  : state == PlaybackState::Paused ? kPollPaused
                                                                   : kPollStopped;
                commandCv.wait_for(lock, wait, [this] { return !commands.empty(); });
                batch.swap(commands);
            }
            for (Command& c : batch) {
                if (c.kind == Command::Kind::Quit) {
                    return;
                }
                handle(c);
            }
            if (backend && backend->lost()) {
                outputNote = "The output device stopped (unplugged or taken by another program)";
                restartOutput();
            }
            if (pendingSwitch && ring->readPosition() >= ring->writePosition()) {
                completeSwitch();
            }
            if (state != PlaybackState::Stopped) {
                fill();
            }
            updateStatus();
        }
    }

    // ---------------------------------------------------------------- output (M11)

    void makeRing(bool passthrough) {
        ring = std::make_unique<FrameRing>(static_cast<std::size_t>(rate * kRingSeconds), static_cast<std::size_t>(channels));
        renderer = std::make_unique<Renderer>(*ring, rate, 10.0, kPrerollMs, passthrough);
        renderer->setVolume(volume.load());
        scratch.resize(kChunkFrames * static_cast<std::size_t>(channels));
    }

    std::unique_ptr<OutputBackend> makeBackend(bool exclusive) {
        if (factory) {
            return factory(exclusive);
        }
        return exclusive ? nullptr : std::make_unique<AudioOutput>(nullDevice);
    }

    void closeOutput() {
        if (backend) {
            backend->close();
            backend.reset();
        }
    }

    // Opens the device for `w`: exclusive candidates in order, else shared (with a note saying why). New ring and
    // renderer at the device's rate; boundaries in the old ring mean nothing afterwards (callers clear them).
    bool openOutput(const WantedFormat& w, std::string& error) {
        closeOutput();
        outputNote.clear();
        OutputFormat fmt;
        bool dop = false;
        if (w.exclusive) {
            auto ex = makeBackend(true);
            if (!ex) {
                outputNote = "Exclusive mode is not available on this system";
            } else {
                std::string lastError;
                for (const ExclusiveCandidate& c : exclusiveCandidates(w)) {
                    OutputRequest req{settings.deviceId, true, c.rate, c.channels, c.bits};
                    std::string e;
                    if (ex->open(req, fmt, e)) {
                        backend = std::move(ex);
                        dop = c.dop;
                        break;
                    }
                    if (lastError.empty()) lastError = e;  // the first refusal says the most (device busy, not allowed)
                }
                if (!backend) {
                    outputNote = "Exclusive mode not available (" + lastError + "): playing in shared mode";
                }
            }
        }
        if (!backend) {
            auto shared = makeBackend(false);
            std::string e;
            if (!shared || !shared->open(OutputRequest{settings.deviceId, false, 0, 2, 0}, fmt, e)) {
                error = e.empty() ? "No audio device" : e;
                rate = 44'100;
                channels = 2;
                makeRing(false);
                openWanted = {};
                outFormat = {};
                if (listener) listener->onOutputChanged();
                return false;
            }
            if (!e.empty() && outputNote.empty()) outputNote = e;  // "chosen device not found"
            backend = std::move(shared);
        }
        outFormat = fmt;
        outputDop = dop;
        openWanted = w;
        rate = std::max(1, fmt.sampleRate);
        channels = std::max(1, fmt.channels);
        makeRing(dop);
        std::string e;
        if (!backend->start(*renderer, e)) {
            closeOutput();
            error = e;
            if (listener) listener->onOutputChanged();
            return false;
        }
        if (listener) listener->onOutputChanged();
        return true;
    }

    bool needsSwitch(const WantedFormat& w) const {
        if (!backend) return true;
        if (!w.sameDevice(openWanted)) return true;
        return w.exclusive && w.bits > openWanted.bits;
    }

    std::unique_ptr<Decoder> openDecoder(const TrackRequest& r, std::string& error) {
        auto d = Decoder::open(r.path, DecoderOptions{rate, channels, outputDop}, error);
        if (d && d->dop()) {
            d->setDopPhase((ring->writePosition() & 1u) != 0);
        }
        return d;
    }

    GainDecision gainFor(const TrackRequest& r, const Decoder& d) const {
        if (d.dop()) return {};
        return decideGain(d.info().replayGain, rgSettings, r.albumContext);
    }

    // Plays `track` from the start (or from `fromMs`). Opens or reopens the device when the track needs another one.
    bool startTrack(TrackRequest track, std::uint64_t serial, std::int64_t fromMs) {
        std::string error;
        auto decoder = openDecoder(track, error);
        if (decoder) {
            const WantedFormat w = wantedFormat(decoder->info(), settings.exclusive, settings.dop);
            if (needsSwitch(w)) {
                if (!openOutput(w, error)) {
                    decoder.reset();
                } else if (decoder->outRate() != rate || decoder->outChannels() != channels || decoder->dop() != outputDop) {
                    decoder = openDecoder(track, error);
                }
            }
        }
        if (!decoder) {
            if (listener) listener->onError(track.id, error);
            renderer->setExpectingData(false);
            setState(PlaybackState::Stopped);
            return false;
        }
        if (fromMs > 0) {
            const std::int64_t duration = decoder->info().durationMs;
            fromMs = duration > 0 ? std::min(fromMs, duration) : fromMs;
            if (!decoder->seek(fromMs)) fromMs = 0;
            if (decoder->dop()) decoder->setDopPhase((ring->writePosition() & 1u) != 0);
        }
        // "More audio is coming" must be set before the flush, or the callback could skip the
        // pre-roll and start on the first small chunk.
        renderer->setExpectingData(true);
        const std::uint64_t pos = ring->writePosition();
        renderer->requestFlush(pos);  // everything already in the ring is dropped
        const GainDecision g = gainFor(track, *decoder);
        boundaries.push_back({pos, track, decoder->info(), fromMs * rate / 1000, serial, g, decoder->dop()});
        current = Current{std::move(track), std::move(decoder), serial, g, g.linear};
        decodingDone = false;
        renderer->setPaused(false);
        setState(PlaybackState::Playing);
        return true;
    }

    // Settings changed or the device went away: reopen and carry on where the audible track was.
    void restartOutput() {
        pruneBoundaries();
        if (state == PlaybackState::Stopped || boundaries.empty()) {
            closeOutput();
            clearTracks();
            if (!settings.exclusive) {
                std::string e;
                openOutput(WantedFormat{}, e);
            } else {
                openWanted = {};
                if (listener) listener->onOutputChanged();
            }
            return;
        }
        const Boundary audible = boundaries.front();
        const std::int64_t posMs = positionOf(audible);
        std::optional<TrackRequest> after = nextRequest;
        if (current && current->serial != audible.serial) after = current->request;
        if (pendingSwitch) after = pendingSwitch->request;
        const bool wasPaused = state == PlaybackState::Paused;

        clearTracks();
        closeOutput();
        openWanted = {};
        if (!startTrack(audible.request, audible.serial, posMs)) {
            return;
        }
        nextRequest = after;
        if (wasPaused) {
            renderer->setPaused(true);
            setState(PlaybackState::Paused);
        }
    }

    // The ring has played out: reopen the device for the waiting track and start it.
    void completeSwitch() {
        PendingSwitch p = std::move(*pendingSwitch);
        pendingSwitch.reset();
        nextDecoder.reset();  // opened for the old device
        std::string error;
        if (!openOutput(p.wanted, error)) {
            if (listener) listener->onError(p.request.id, error);
            boundaries.clear();
            setState(PlaybackState::Stopped);
            return;
        }
        auto decoder = openDecoder(p.request, error);
        boundaries.clear();
        if (!decoder) {
            if (listener) listener->onError(p.request.id, error);
            renderer->setExpectingData(nextRequest.has_value());
            decodingDone = !nextRequest;
            return;
        }
        const std::uint64_t serial = ++serialCounter;
        const GainDecision g = gainFor(p.request, *decoder);
        boundaries.push_back({ring->writePosition(), p.request, decoder->info(), 0, serial, g, decoder->dop()});
        current = Current{std::move(p.request), std::move(decoder), serial, g, g.linear};
        decodingDone = false;
        renderer->setExpectingData(true);
        if (state == PlaybackState::Paused) renderer->setPaused(true);
    }

    // ---------------------------------------------------------------- commands

    void handle(Command& c) {
        switch (c.kind) {
            case Command::Kind::Play: doPlay(std::move(*c.track)); break;
            case Command::Kind::SetNext: doSetNext(std::move(c.track)); break;
            case Command::Kind::Pause:
                if (state == PlaybackState::Playing) {
                    renderer->setPaused(true);
                    setState(PlaybackState::Paused);
                }
                break;
            case Command::Kind::Resume:
                if (state == PlaybackState::Paused) {
                    renderer->setPaused(false);
                    setState(PlaybackState::Playing);
                }
                break;
            case Command::Kind::Stop: doStop(); break;
            case Command::Kind::Seek: doSeek(c.ms); break;
            case Command::Kind::Volume: renderer->setVolume(volume.load()); break;
            case Command::Kind::Output:
                if (!(c.output == settings)) {
                    settings = c.output;
                    restartOutput();
                }
                break;
            case Command::Kind::Gain: doSetGain(c.gain); break;
            case Command::Kind::Quit: break;
        }
    }

    void doPlay(TrackRequest track) {
        clearTracks();
        renderer->setExpectingData(true);
        renderer->requestFlush(ring->writePosition());  // silence at once, even if the new file is slow to open
        startTrack(std::move(track), ++serialCounter, 0);
    }

    void doSetNext(std::optional<TrackRequest> track) {
        const auto same = [](const std::optional<TrackRequest>& a, const std::optional<TrackRequest>& b) {
            return a.has_value() == b.has_value() &&
                   (!a || (a->id == b->id && a->path == b->path && a->albumContext == b->albumContext));
        };
        if (same(nextRequest, track)) {
            return;  // keep a pre-opened decoder
        }
        nextDecoder.reset();
        nextRequest = std::move(track);
        if (nextRequest && !current && !pendingSwitch && state != PlaybackState::Stopped) {
            // The current track already finished decoding but is still draining from the ring:
            // there's still time to join the new next track on without a gap.
            decodingDone = false;
            renderer->setExpectingData(true);
        }
    }

    void doStop() {
        clearTracks();
        renderer->requestFlush(ring->writePosition());
        renderer->setExpectingData(false);
        renderer->setPaused(false);
        announcedSerial = 0;
        setState(PlaybackState::Stopped);
        releaseExclusive();
    }

    // Exclusive mode keeps every other program silent: the device is let go whenever nothing plays (D106).
    void releaseExclusive() {
        if (backend && outFormat.exclusive) {
            closeOutput();
            openWanted = {};
            if (listener) listener->onOutputChanged();
        }
    }

    void doSeek(std::int64_t ms) {
        if (state == PlaybackState::Stopped || boundaries.empty()) {
            return;
        }
        pruneBoundaries();
        const Boundary audible = boundaries.front();
        if (pendingSwitch) {
            nextRequest = pendingSwitch->request;  // it goes back to being "next"
            pendingSwitch.reset();
        }

        // The decoder may already be working on the next track while the end of this one is
        // still in the ring. Then reopen the audible track and put the other one back as "next".
        if (!current || current->serial != audible.serial) {
            if (current) {
                nextRequest = current->request;
            }
            nextDecoder.reset();
            std::string error;
            auto decoder = openDecoder(audible.request, error);
            if (!decoder) {
                if (listener) listener->onError(audible.request.id, error);
                return;
            }
            current = Current{audible.request, std::move(decoder), audible.serial, audible.gain, audible.gain.linear};
        }

        const std::int64_t duration = current->decoder->info().durationMs;
        ms = std::max<std::int64_t>(0, duration > 0 ? std::min(ms, duration) : ms);
        if (!current->decoder->seek(ms)) {
            return;
        }
        if (current->decoder->dop()) {
            current->decoder->setDopPhase((ring->writePosition() & 1u) != 0);
        }
        renderer->setExpectingData(true);  // before the flush, see startTrack
        const std::uint64_t pos = ring->writePosition();
        renderer->requestFlush(pos);
        boundaries.clear();
        boundaries.push_back({pos, audible.request, audible.info, ms * rate / 1000, audible.serial, current->gain,
                              current->decoder->dop()});
        current->appliedGain = current->gain.linear;
        decodingDone = false;
    }

    void doSetGain(const ReplayGainSettings& g) {
        rgSettings = g;
        // Takes effect with the next chunk written (up to the ring's length later), ramped over that chunk.
        if (current) {
            current->gain = gainFor(current->request, *current->decoder);
            for (Boundary& b : boundaries) {
                if (b.serial == current->serial) b.gain = current->gain;
            }
        }
    }

    void clearTracks() {
        current.reset();
        nextRequest.reset();
        nextDecoder.reset();
        pendingSwitch.reset();
        boundaries.clear();
        decodingDone = true;
    }

    void setState(PlaybackState s) {
        if (s != state) {
            state = s;
            if (listener) listener->onStateChanged(s);
        }
    }

    // ---------------------------------------------------------------- decoding

    // ReplayGain (D108) on the decoder thread, before the ring (SPEC §5: ReplayGain -> EQ -> volume).
    void applyGain(Current& c, float* data, std::size_t frames) {
        const float target = c.gain.linear;
        if (c.decoder->dop() || (target == 1.0f && c.appliedGain == 1.0f)) {
            c.appliedGain = target;
            return;
        }
        const auto ch = static_cast<std::size_t>(channels);
        const float from = c.appliedGain;
        const float step = frames > 0 ? (target - from) / static_cast<float>(frames) : 0.0f;
        for (std::size_t f = 0; f < frames; ++f) {
            const float g = from == target ? target : from + step * static_cast<float>(f + 1);
            for (std::size_t k = 0; k < ch; ++k) data[f * ch + k] *= g;
        }
        c.appliedGain = target;
    }

    void fill() {
        for (;;) {
            const std::size_t free = ring->freeFrames();
            if (free < kMinFreeFrames) {
                return;
            }
            if (!current) {
                if (pendingSwitch) {
                    return;  // waiting for the ring to play out (run() reopens the device)
                }
                if (!advance()) {
                    if (pendingSwitch) {
                        renderer->setExpectingData(false);  // the ring running dry now is expected
                        return;
                    }
                    if (!decodingDone) {
                        decodingDone = true;
                        renderer->setExpectingData(false);  // the ring may now run dry legitimately
                    }
                    return;
                }
            }

            const std::size_t want = std::min(free, kChunkFrames);
            const std::size_t got = current->decoder->read(scratch.data(), want);
            if (got > 0) {
                applyGain(*current, scratch.data(), got);
                ring->write(scratch.data(), got);  // always fits: got <= free
            }
            if (current->decoder->finished()) {
                current.reset();  // next loop moves on to the next track, gaplessly
                continue;
            }

            if (nextRequest && !nextDecoder) {
                const std::int64_t left = current->decoder->remainingMs();
                if (left >= 0 && left < kPreopenMs) {
                    preopenNext();
                }
            }
        }
    }

    void preopenNext() {
        std::string error;
        nextDecoder = openDecoder(*nextRequest, error);
        if (!nextDecoder) {
            const std::uint64_t id = nextRequest->id;
            nextRequest.reset();
            if (listener) listener->onError(id, error);
        }
    }

    // Makes the next track current. Its first frame goes right after the last one written. When it needs the
    // device reopened (exclusive mode, another rate), it becomes pendingSwitch instead and false is returned.
    bool advance() {
        while (nextRequest) {
            TrackRequest request = std::move(*nextRequest);
            nextRequest.reset();
            std::unique_ptr<Decoder> decoder = std::move(nextDecoder);
            if (!decoder) {
                std::string error;
                decoder = openDecoder(request, error);
                if (!decoder) {
                    if (listener) listener->onError(request.id, error);
                    continue;
                }
            }
            const WantedFormat w = wantedFormat(decoder->info(), settings.exclusive, settings.dop);
            if (needsSwitch(w)) {
                pendingSwitch = PendingSwitch{std::move(request), w};
                return false;
            }
            if (decoder->dop()) {
                decoder->setDopPhase((ring->writePosition() & 1u) != 0);
            }
            const std::uint64_t serial = ++serialCounter;
            const GainDecision g = gainFor(request, *decoder);
            boundaries.push_back({ring->writePosition(), request, decoder->info(), 0, serial, g, decoder->dop()});
            current = Current{std::move(request), std::move(decoder), serial, g, g.linear};
            return true;
        }
        return false;
    }

    // ---------------------------------------------------------------- status

    void pruneBoundaries() {
        const std::uint64_t readPos = ring->readPosition();
        while (boundaries.size() >= 2 && boundaries[1].ringPos <= readPos) {
            boundaries.pop_front();
        }
    }

    std::int64_t positionOf(const Boundary& b) const {
        const std::uint64_t readPos = ring->readPosition();
        const std::int64_t frames =
            b.startFrame + static_cast<std::int64_t>(readPos > b.ringPos ? readPos - b.ringPos : 0);
        std::int64_t ms = frames * 1000 / rate;
        if (b.info.durationMs > 0) ms = std::min(ms, b.info.durationMs);
        return ms;
    }

    void updateStatus() {
        pruneBoundaries();
        const std::uint64_t readPos = ring->readPosition();

        bool endOfQueue = false;
        if (state == PlaybackState::Playing && decodingDone && !current && !pendingSwitch &&
            readPos >= ring->writePosition()) {
            endOfQueue = true;
            boundaries.clear();
            announcedSerial = 0;
            setState(PlaybackState::Stopped);
            releaseExclusive();
        }

        EngineStatus s;
        s.state = state;
        s.volume = volume.load(std::memory_order_relaxed);
        s.underruns = renderer->underruns();
        s.outputOpen = backend != nullptr;
        s.outputRate = backend ? rate : 0;
        s.output = backend ? outFormat : OutputFormat{};
        s.exclusiveWanted = settings.exclusive;
        s.outputNote = outputNote;

        std::optional<std::uint64_t> started;
        if (!boundaries.empty()) {
            const Boundary& b = boundaries.front();
            s.hasTrack = true;
            s.trackId = b.request.id;
            s.info = b.info;
            s.durationMs = b.info.durationMs;
            s.positionMs = positionOf(b);
            s.gain = b.gain;
            s.dop = b.dop;
            PathFacts facts;
            facts.source = b.info;
            facts.output = s.output;
            facts.dop = b.dop;
            facts.unityVolume = renderer->unityGain();
            facts.gainDb = b.gain.linear == 1.0f ? 0.0 : b.gain.db;
            s.path = assessPath(facts);
            // Announce only once the track's audio has actually reached the read position.
            if (b.serial != announcedSerial && readPos >= b.ringPos) {
                announcedSerial = b.serial;
                started = b.request.id;
            }
        }

        {
            std::lock_guard lock(statusMutex);
            status = s;
        }
        if (started && listener) listener->onTrackStarted(*started);
        if (endOfQueue && listener) listener->onEndOfQueue();
    }
};

// -------------------------------------------------------------------- public API

Engine::Engine(EngineListener* listener) : d_(std::make_unique<Impl>()) { d_->listener = listener; }

Engine::~Engine() {
    if (d_->thread.joinable()) {
        Command q{};
        q.kind = Command::Kind::Quit;
        d_->post(std::move(q));
        d_->thread.join();
    }
    d_->closeOutput();  // callback stops before the ring and renderer go away
}

void Engine::setBackendFactory(BackendFactory factory) {
    if (!d_->thread.joinable()) {
        d_->factory = std::move(factory);
    }
}

void Engine::setOutput(OutputSettings settings) {
    if (!d_->thread.joinable()) {
        d_->settings = std::move(settings);
        return;
    }
    Command c{};
    c.kind = Command::Kind::Output;
    c.output = std::move(settings);
    d_->post(std::move(c));
}

void Engine::setReplayGain(ReplayGainSettings settings) {
    if (!d_->thread.joinable()) {
        d_->rgSettings = settings;
        return;
    }
    Command c{};
    c.kind = Command::Kind::Gain;
    c.gain = settings;
    d_->post(std::move(c));
}

bool Engine::start(std::string& error, bool nullDevice) {
    if (d_->thread.joinable()) {
        return true;
    }
    d_->nullDevice = nullDevice;
    if (!d_->settings.exclusive) {
        if (!d_->openOutput(WantedFormat{}, error)) {
            return false;
        }
    } else {
        d_->makeRing(false);  // placeholder until the first play opens the device
    }
    d_->updateStatus();
    d_->thread = std::thread([this] { d_->run(); });
    return true;
}

namespace {
Command make(Command::Kind k, std::optional<TrackRequest> t = std::nullopt, std::int64_t ms = 0) {
    Command c{};
    c.kind = k;
    c.track = std::move(t);
    c.ms = ms;
    return c;
}
}  // namespace

void Engine::play(TrackRequest track) { d_->post(make(Command::Kind::Play, std::move(track))); }
void Engine::setNext(std::optional<TrackRequest> track) { d_->post(make(Command::Kind::SetNext, std::move(track))); }
void Engine::pause() { d_->post(make(Command::Kind::Pause)); }
void Engine::resume() { d_->post(make(Command::Kind::Resume)); }
void Engine::stop() { d_->post(make(Command::Kind::Stop)); }
void Engine::seek(std::int64_t ms) { d_->post(make(Command::Kind::Seek, std::nullopt, ms)); }

void Engine::setVolume(float volume) {
    volume = std::clamp(volume, 0.0f, 1.0f);
    d_->volume.store(volume);
    if (d_->thread.joinable()) {
        d_->post(make(Command::Kind::Volume));  // the engine thread owns the renderer (it is replaced on reopen)
    }
}

EngineStatus Engine::status() const {
    std::lock_guard lock(d_->statusMutex);
    return d_->status;
}

std::string Engine::deviceName() const { return status().output.deviceName; }
int Engine::outputRate() const { return status().outputRate; }

}  // namespace mp::core::audio
