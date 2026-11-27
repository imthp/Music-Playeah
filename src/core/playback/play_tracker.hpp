#pragma once

#include <cstdint>
#include <optional>

namespace mp::core::playback {

// ---- What counts as a play (SPEC §6 `plays`, D63) --------------------------------------------------------------
//
// One audible track at a time. The owner (the app's Player) tells the tracker when a track becomes audible, feeds it
// the engine's position about ten times a second, and says when the track stops being the audible one. The tracker
// adds up the time actually *heard*: the position moving forward while playing, in small steps. A seek is never heard
// time (the owner calls seeked(), and any single step over kMaxStepMs is ignored as well), pausing adds nothing, and
// seeking back and listening again does add (it was heard twice).
//
// finish() gives the play to log, or nothing when nothing was tracked or too little was heard: a play counts when at
// least half the track or 30 s was heard, whichever is less (a 20 s interlude counts after 10 s, a song after 30 s).
// `completed` is the owner's word that the track reached its end by itself (the engine moved on gaplessly, or the
// queue ended); a skip, Stop or a new "play now" is not completed. Qt-free, no clock: times come in as arguments.
struct FinishedPlay {
    std::int64_t trackId = 0;
    std::int64_t startedAt = 0;  // Unix seconds, when it became audible
    std::int64_t playedMs = 0;   // heard time
    bool completed = false;
};

class PlayTracker {
public:
    static constexpr std::int64_t kMinPlayMs = 30'000;
    // Longest step between two position reports still taken as listening (the UI polls every 100 ms; this leaves room
    // for a busy UI thread). Anything longer is a jump.
    static constexpr std::int64_t kMaxStepMs = 3'000;

    // A track became audible. `ticket` tells reports for this track apart from reports for the one before it (they can
    // cross: events and polls travel separately). trackId 0 (a file outside the library): nothing is tracked. Ends a
    // play still open without logging it; call finish() first to keep it.
    void start(std::uint64_t ticket, std::int64_t trackId, std::int64_t durationMs, std::int64_t nowSeconds,
               std::int64_t positionMs);
    // Position report. Ignored for another ticket than the tracked one.
    void tick(std::uint64_t ticket, std::int64_t positionMs, bool playing);
    // The owner moved the position: the next report is a new starting point, not heard time.
    void seeked() { rebase_ = true; }
    // The track stopped being audible. Returns the play to log, if it counts (see above). Always ends tracking.
    std::optional<FinishedPlay> finish(bool completed);

    bool active() const { return trackId_ != 0; }
    std::uint64_t ticket() const { return ticket_; }
    std::int64_t heardMs() const { return heardMs_; }

    // The rule above, on its own (tests, and M8's scrobble check builds on the same numbers).
    static bool counts(std::int64_t heardMs, std::int64_t durationMs);

private:
    std::uint64_t ticket_ = 0;
    std::int64_t trackId_ = 0;
    std::int64_t durationMs_ = 0;
    std::int64_t startedAt_ = 0;
    std::int64_t lastPositionMs_ = 0;
    std::int64_t heardMs_ = 0;
    bool rebase_ = false;
};

}  // namespace mp::core::playback
