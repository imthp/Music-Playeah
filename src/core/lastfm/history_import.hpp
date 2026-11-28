#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/lastfm/lastfm.hpp"
#include "core/library/database.hpp"

namespace mp::core::lastfm {

// ---- Last.fm history import (milestone 8b, SPEC §8, D69) -------------------------------------------------------------
//
// Reads the user's scrobbles back (user.getRecentTracks, newest first) so listening done elsewhere (Tidal, a phone)
// shows up in the stats. Qt-free like the rest of core/lastfm: this builds the requests, reads the answers, matches
// scrobbles to library tracks and stores them; the app (LastfmController) sends the requests.
//
//   * a scrobble that matches a library track  -> `plays` (source 'lastfm', played_ms = the track's length, completed)
//   * one that matches nothing                 -> `external_plays` (kept, so streamed-only artists still count)
//   * one within 3 minutes of a play this app logged itself -> skipped: it is that play, scrobbled by M8a
//
// Reading the same scrobbles again changes nothing (unique indexes), so a cancelled or repeated import is harmless.
// Nothing is ever written to Last.fm.
//
// NOT TESTED AGAINST THE REAL SERVICE: the parser follows the API documentation and answers written by hand.

inline constexpr int kRecentPageSize = 200;                 // user.getRecentTracks allows up to 200
inline constexpr std::int64_t kSameListenWindowS = 180;      // D69: a scrobble this close to an app play is that play
inline constexpr std::int64_t kPullOverlapS = 2 * 24 * 3600; // a pull starts this far before the newest scrobble it has (late arrivals)
inline constexpr std::int64_t kUnknownDurationS = 210;       // external plays without a duration count as 3.5 minutes

// ---- Matching keys -------------------------------------------------------------------------------------------------------

// Folds a name or title for comparing a tag with what Last.fm says: normalizeText, then every ASCII punctuation mark
// becomes a space ("&" becomes "and"), runs of spaces collapse. Accents stay ("Beyoncé" != "Beyonce", as in normalizeText).
std::string matchKey(std::string_view text);
// matchKey of an artist, without a leading "The " ("The Beatles" == "Beatles").
std::string artistKey(std::string_view artist);
// matchKey with bracketed parts and a trailing " - … remaster / live / mono / edit / version …" dropped:
// "Blue in Green (Remastered 2009)" == "Blue in Green". Used only as the second try.
std::string looseTitleKey(std::string_view title);

// ---- The request and the answer ----------------------------------------------------------------------------------------

// user.getRecentTracks. `from` / `to` (Unix seconds, 0 = unset) bound the range. A public method: no signature needed.
Params recentTracksParams(std::string_view apiKey, std::string_view user, int page, std::int64_t from = 0, std::int64_t to = 0,
                          int limit = kRecentPageSize);
// "https://ws.audioscrobbler.com/2.0/?…&format=json" for a GET of an unsigned request.
std::string getUrl(const Params& params);

struct ScrobbleEntry {
    std::string artist;
    std::string title;
    std::string album;  // "" = none
    std::string artistMbid;
    std::string albumMbid;
    std::string trackMbid;
    std::string imageUrl;  // the largest cover Last.fm gives; "" = none (or Last.fm's grey placeholder)
    std::int64_t playedAt = 0;  // Unix seconds, when it was scrobbled (= when the track started)
};

struct RecentPage {
    int page = 1;
    int totalPages = 1;
    int total = 0;                      // scrobbles in the whole range
    std::vector<ScrobbleEntry> entries; // newest first; a "now playing" entry (no date) is left out
};
// nullopt when the text is not a recenttracks answer (an {"error": …} answer has no such member: see parseError).
std::optional<RecentPage> parseRecentTracks(std::string_view json);

// ---- Matching to the library -----------------------------------------------------------------------------------------------

// Finds the library track a scrobble belongs to: the same artist (the track's artist or its album's artist, "The" ignored)
// and the same title; when the exact title finds none, the title without bracketed parts and remaster notes. Among several
// tracks (the same song on two albums) the one on the scrobble's album wins, then one whose file is present, then the oldest.
// Built from `v_tracks`, so corrections (M7) count. Rebuild it after the library changed.
class TrackMatcher {
public:
    explicit TrackMatcher(library::Database& db);

    struct Match {
        std::int64_t trackId = 0;
        std::int64_t durationMs = 0;
        std::vector<std::int64_t> sameSong;  // every library track with this artist and title (for the "app already has it" check)
    };
    std::optional<Match> find(std::string_view artist, std::string_view title, std::string_view album) const;
    std::size_t size() const { return tracks_; }

private:
    struct Candidate {
        std::int64_t id = 0;
        std::int64_t durationMs = 0;
        std::string albumKey;
        bool missing = false;
    };
    using Index = std::unordered_map<std::string, std::vector<Candidate>>;
    std::optional<Match> pick(const Index& index, const std::string& key, const std::string& albumKey) const;

    Index strict_;  // artistKey 0x1F titleKey
    Index loose_;   // artistKey 0x1F looseTitleKey
    std::size_t tracks_ = 0;
};

// ---- Storing -----------------------------------------------------------------------------------------------------------------

struct ImportCounts {
    int matched = 0;   // stored as plays
    int external = 0;  // stored as external_plays
    int skipped = 0;   // the app's own play, or already stored
    int total() const { return matched + external + skipped; }
};

struct ImportState {
    std::string username;
    std::int64_t newestTs = 0;
    std::int64_t cursorTo = 0;
    bool complete = false;
    std::int64_t imported = 0;
    std::int64_t matched = 0;
    std::int64_t external = 0;
    std::int64_t lastRun = 0;
};

// The part of the range a request should ask for.
struct Window {
    std::int64_t from = 0;  // 0 = from the very beginning
    std::int64_t to = 0;    // 0 = up to now
};

// One Last.fm user's import. Not thread-safe: the Library's connection, UI thread.
class HistoryImport {
public:
    HistoryImport(library::Database& db, std::string username);

    ImportState state();
    // What to ask Last.fm for. Before the whole history was read: everything up to `now` (or up to where the last,
    // unfinished run stopped); after: only what is newer than the newest scrobble, with an overlap for late arrivals.
    Window window(std::int64_t now);
    // Stores one page (one transaction) and moves the cursor to its oldest scrobble. Throws library::DatabaseError.
    ImportCounts apply(const std::vector<ScrobbleEntry>& page, const TrackMatcher& matcher);
    // The whole range has been read: from now on only new scrobbles are asked for.
    void finishFull(std::int64_t now);
    // A pull of new scrobbles has been read to its end.
    void finishPull(std::int64_t now);
    // Forget where the import was: the next one reads everything again (nothing already stored is lost or doubled).
    void restart();

private:
    void ensureRow();

    library::Database& db_;
    std::string user_;
};

// Moves external plays that match a library track now (the album was added or fixed since) over to `plays`.
// Returns how many moved. Applies the same "the app already has it" rule.
int rematchExternal(library::Database& db, const TrackMatcher& matcher);
// How many external plays there are.
std::int64_t externalPlayCount(library::Database& db);
// Removes every external play and every play read from Last.fm, and resets all imports (the user asked to forget it).
void forgetImported(library::Database& db);

}  // namespace mp::core::lastfm
