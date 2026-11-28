#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/library/database.hpp"
#include "core/playback/play_tracker.hpp"

namespace mp::core::library {

// ---- Play history and listening stats (SPEC §2, §6 `plays`, D63, D64) -------------------------------------------
//
// Every play the app logs (core::playback::PlayTracker decides what counts) is one row in `plays`. This class writes
// them and answers the History & Stats page: a paged history, newest first, and aggregates over a period.
// Tags are read through v_tracks, so corrections (M7) show here too. Tracks are never deleted (D28): the history of a
// file that went missing stays, marked `missing`.
//
// Periods are [from, to) in Unix seconds; the caller picks them (the app starts them at local midnight). Hours of the
// day and calendar days are worked out by SQLite with `dayModifier` ("localtime" in the app; tests pass a no-op
// modifier such as "+0 seconds" so the result does not depend on the machine's time zone).
//
// Listening outside this app (M8b, D69): scrobbles read back from Last.fm that match no library track are kept in
// `external_plays`. With setIncludeExternal(true) they count in the totals, the days and hours, Top artists / albums /
// tracks and the history list, marked `external` ("Not in your library"). Genres and works stay library-only: Last.fm
// knows neither. Scrobbles that did match a track are ordinary rows in `plays` (source 'lastfm') and always count.
//
// Counting (D64): artists, albums and tracks are ranked by plays, ties by listening time. A *work* is ranked by
// listens: plays of its movements from one recording (work + album) that follow each other in the history, with no
// more than 10 minutes between one ending and the next starting, are one listen. Otherwise a symphony would count
// four times and a song once.

struct HistoryRow {
    std::int64_t playId = 0;
    std::int64_t trackId = 0;
    std::int64_t startedAt = 0;
    std::int64_t playedMs = 0;
    bool completed = false;
    std::string title;
    std::string artist;
    std::string album;
    std::int64_t albumId = 0;
    std::string artHash;  // user override first
    std::int64_t durationMs = 0;
    std::int64_t workId = 0;
    bool missing = false;  // the file is gone (D28): shown, not playable
    // Listening outside the app (M8b): trackId and albumId are 0, playId is above kExternalPlayIdBase, the cover is a URL.
    bool external = false;
    std::string imageUrl;
};

// External plays share the history list with real ones: their play id is their row id plus this, so one (time, id) cursor
// pages through both and removePlay can tell them apart.
inline constexpr std::int64_t kExternalPlayIdBase = 1'000'000'000'000;

struct Period {
    std::int64_t from = 0;  // inclusive
    std::int64_t to = 0;    // exclusive
    // Optional: only plays that started between these local hours, both inclusive (8, 8 = 8:00-8:59; 18, 23 = evening).
    // A range may wrap past midnight: 22, 1 = 10 PM to 2 AM.
    // Applies to every query below that takes a Period; newArtists stays 0 with an hour range (no meaning there).
    int hourFrom = -1;
    int hourTo = -1;
    bool hasHours() const { return hourFrom >= 0 && hourFrom < 24 && hourTo >= 0 && hourTo < 24; }
};

struct DayListening {
    std::string day;  // "YYYY-MM-DD", local
    std::int64_t listeningMs = 0;
};

struct HistoryTotals {
    std::int64_t listeningMs = 0;
    std::int64_t plays = 0;
    std::int64_t completed = 0;   // plays that reached the end of the track
    std::int64_t artists = 0;     // distinct track artists heard
    std::int64_t newArtists = 0;  // of those, heard for the first time ever in this period
    std::int64_t days = 0;        // calendar days with at least one play
    // Of `plays` / `listeningMs`, what came from outside the app (0 unless setIncludeExternal(true)). Genres are worked out
    // from the rest.
    std::int64_t externalPlays = 0;
    std::int64_t externalMs = 0;
};

struct Streak {
    std::int64_t days = 0;  // 0 = no plays
    std::string first;      // "YYYY-MM-DD" (local day)
    std::string last;
};

struct RankedArtist {
    std::int64_t id = 0;  // 0 = not in the library (external)
    std::string name;
    std::int64_t plays = 0;
    std::int64_t listeningMs = 0;
    bool external = false;
};

struct RankedAlbum {
    std::int64_t id = 0;
    std::string title;
    std::string artist;  // album artist
    std::string artHash;
    std::int64_t plays = 0;
    std::int64_t listeningMs = 0;
    bool external = false;  // not in the library: id is 0, the cover is imageUrl
    std::string imageUrl;
};

struct RankedTrack {
    std::int64_t id = 0;  // 0 = not in the library (external): the fields below say what it is
    std::int64_t plays = 0;
    std::int64_t listeningMs = 0;
    bool external = false;
    std::string title;
    std::string artist;
    std::string album;
    std::string imageUrl;
    std::int64_t lastAt = 0;  // when it was last played in the period (breaks ties: newest first)
};

struct RankedWork {
    std::int64_t id = 0;
    std::string title;
    std::string catalog;
    std::string composer;
    std::int64_t listens = 0;
    std::int64_t plays = 0;  // movements played
    std::int64_t listeningMs = 0;
    // The recording heard most in the period (most plays, then the longer listening): its album and cover ("" = none).
    std::int64_t albumId = 0;
    std::string artHash;
};

struct RankedGenre {
    std::string name;  // "" = tracks without a genre tag
    std::int64_t plays = 0;
    std::int64_t listeningMs = 0;
};

// The genres named by one genre tag value: split at ";" (how the tag reader joins several values) and at " / " (with
// spaces: "R&B/Soul" stays one genre), trimmed, empty parts and repeats dropped. "" gives an empty list.
std::vector<std::string> splitGenres(const std::string& tag);

class History {
public:
    explicit History(Database& db, std::string dayModifier = "localtime") : db_(db), dayModifier_(std::move(dayModifier)) {}

    // Counts listening outside the app too (see above). Off by default.
    void setIncludeExternal(bool on) { includeExternal_ = on; }
    bool includeExternal() const { return includeExternal_; }

    // Writes one play; returns its id. Throws (DatabaseError) for an unknown track id (foreign key).
    std::int64_t log(const playback::FinishedPlay& play);
    // Takes one play out of the history (a play logged by mistake; an external play by its id above kExternalPlayIdBase).
    // False if there is no such play.
    bool remove(std::int64_t playId);

    // Newest first. `before`: continue after this row (its startedAt and playId); nothing = from the newest.
    std::vector<HistoryRow> recent(int limit, std::optional<std::pair<std::int64_t, std::int64_t>> before = std::nullopt);
    std::int64_t playCount();
    // Unix seconds of the oldest play; 0 when there is none.
    std::int64_t firstPlayAt();

    HistoryTotals totals(const Period& p);
    // The longest run of calendar days in a row with a play, inside the period (the latest run wins a tie).
    Streak longestStreak(const Period& p);
    // Listening time per calendar day with plays, oldest first (days without plays are left out).
    std::vector<DayListening> listeningByDay(const Period& p);
    // Listening time by hour of the day the play started (0 = midnight to 1 AM).
    std::array<std::int64_t, 24> listeningByHour(const Period& p);
    // Listening time by day of the week the play started: 0 = Monday ... 6 = Sunday.
    std::array<std::int64_t, 7> listeningByWeekday(const Period& p);

    std::vector<RankedArtist> topArtists(const Period& p, int limit);
    std::vector<RankedAlbum> topAlbums(const Period& p, int limit);
    std::vector<RankedTrack> topTracks(const Period& p, int limit);
    std::vector<RankedWork> topWorks(const Period& p, int limit);
    // Genres by listening time (D66). A track with several genres counts as a play for each, and its listening time is
    // shared equally between them, so the times add up to the period's total. Spellings that differ only in case or
    // spacing are one genre, shown as the spelling heard most. Tracks without a genre come as name "".
    std::vector<RankedGenre> topGenres(const Period& p, int limit);

private:
    // Prepares `sql` with its "{P}" replaced by the period's condition (alias p = plays) and binds it.
    Statement prepareFor(const Period& p, std::string sql);

    // Plays in the period for the time-only queries: plays alone, or plays and external plays (started_at, played_ms, completed).
    std::string events() const;

    Database& db_;
    std::string dayModifier_;
    bool includeExternal_ = false;
};

}  // namespace mp::core::library
