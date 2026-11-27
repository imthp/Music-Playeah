#include "core/playback/play_tracker.hpp"

#include <algorithm>

namespace mp::core::playback {

void PlayTracker::start(std::uint64_t ticket, std::int64_t trackId, std::int64_t durationMs, std::int64_t nowSeconds,
                        std::int64_t positionMs) {
    ticket_ = trackId != 0 ? ticket : 0;
    trackId_ = trackId;
    durationMs_ = std::max<std::int64_t>(0, durationMs);
    startedAt_ = nowSeconds;
    lastPositionMs_ = std::max<std::int64_t>(0, positionMs);
    heardMs_ = 0;
    rebase_ = false;
}

void PlayTracker::tick(std::uint64_t ticket, std::int64_t positionMs, bool playing) {
    if (!active() || ticket != ticket_) {
        return;
    }
    const std::int64_t step = positionMs - lastPositionMs_;
    if (playing && !rebase_ && step > 0 && step <= kMaxStepMs) {
        heardMs_ += step;
    }
    lastPositionMs_ = positionMs;
    rebase_ = false;
}

std::optional<FinishedPlay> PlayTracker::finish(bool completed) {
    if (!active()) {
        return std::nullopt;
    }
    std::int64_t heard = heardMs_;
    if (completed && durationMs_ > lastPositionMs_) {
        // The last report came up to ~100 ms before the end; the rest was heard too.
        heard += std::min(durationMs_ - lastPositionMs_, kMaxStepMs);
    }
    FinishedPlay play{trackId_, startedAt_, heard, completed};
    const std::int64_t duration = durationMs_;
    *this = PlayTracker{};
    if (!counts(play.playedMs, duration)) {
        return std::nullopt;
    }
    return play;
}

bool PlayTracker::counts(std::int64_t heardMs, std::int64_t durationMs) {
    const std::int64_t needed = durationMs > 0 ? std::min(kMinPlayMs, durationMs / 2) : kMinPlayMs;
    return heardMs > 0 && heardMs >= needed;
}

}  // namespace mp::core::playback
