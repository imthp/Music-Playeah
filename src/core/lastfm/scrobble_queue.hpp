#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "core/lastfm/lastfm.hpp"
#include "core/library/database.hpp"

namespace mp::core::lastfm {

// ---- Scrobbles waiting to be sent (SPEC §6 `scrobble_queue`, §8) ------------------------------------------------------
//
// Every play that passes shouldScrobble() is written here first and only taken out once Last.fm has answered for it,
// so a crash, a lost connection or a Last.fm outage never loses one. Sent in batches of up to 50, oldest first.
// Not thread-safe: the Library's connection, UI thread.

struct QueuedScrobble {
    std::int64_t id = 0;
    Scrobble scrobble;
    int attempts = 0;
};

class ScrobbleQueue {
public:
    explicit ScrobbleQueue(library::Database& db) : db_(db) {}

    // Adds a scrobble. The same artist + track + start time is kept once (a play is never queued twice). Returns the
    // row id, or 0 when it was already queued. Throws DatabaseError.
    std::int64_t add(const Scrobble& s);

    // Builds the scrobble for a library track from its effective tags (v_tracks: corrections included, SPEC §8), or
    // nullopt for an unknown track or one without artist or title.
    std::optional<Scrobble> forTrack(std::int64_t trackId, std::int64_t startedAt);

    // The oldest `limit` entries (oldest start first).
    std::vector<QueuedScrobble> peek(int limit = kMaxBatch);
    // Takes entries out: Last.fm accepted or ignored them.
    void remove(const std::vector<std::int64_t>& ids);
    // A send failed: counts the attempt on each (shown to the user, and lets a hopeless entry be dropped).
    void countAttempt(const std::vector<std::int64_t>& ids);
    std::int64_t size();
    // Throws away entries that started before `cutoff` (Last.fm ignores scrobbles older than 14 days anyway).
    // Returns how many.
    int dropOlderThan(std::int64_t cutoff);
    void clear();

private:
    library::Database& db_;
};

}  // namespace mp::core::lastfm
