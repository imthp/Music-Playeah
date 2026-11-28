#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/lastfm/history_import.hpp"
#include "core/lastfm/lastfm.hpp"
#include "core/library/database.hpp"

namespace mp::core::lastfm {

// ---- Last.fm for discovery (milestone 9, SPEC §9, D92, D95) ---------------------------------------------------------
//
// Requests and answers for: similar artists / tracks (For You, "Continue with similar music"), the artist bio fallback
// (SPEC §8c), and loved tracks (liked tracks <-> Last.fm "loved", optional, off by default). Qt-free like the rest of
// core/lastfm; the app sends the requests.
//
// NOT TESTED AGAINST THE REAL SERVICE: the parsers follow the API documentation and answers written by hand.

inline constexpr int kLovedPageSize = 200;
inline constexpr int kSimilarLimit = 30;

// ---- Requests (unsigned GETs unless noted; getUrl() from history_import.hpp makes the URL) ----------------------------

Params similarArtistsParams(std::string_view apiKey, std::string_view artist, int limit = kSimilarLimit);                 // artist.getSimilar
Params similarTracksParams(std::string_view apiKey, std::string_view artist, std::string_view track, int limit = kSimilarLimit);  // track.getSimilar
Params artistInfoParams(std::string_view apiKey, std::string_view artist);                                                // artist.getInfo
Params lovedTracksParams(std::string_view apiKey, std::string_view user, int page, int limit = kLovedPageSize);           // user.getLovedTracks
// track.love / track.unlove: a signed POST (the caller signs it, like scrobbles).
Params loveParams(std::string_view apiKey, std::string_view sessionKey, std::string_view artist, std::string_view track, bool love);

// ---- Answers --------------------------------------------------------------------------------------------------------------

struct SimilarArtist {
    std::string name;
    double match = 0;  // 0..1
    std::string mbid;
};
// nullopt when the text is not an artist.getSimilar answer (an {"error": …} answer: see parseError). An empty list is a valid answer.
std::optional<std::vector<SimilarArtist>> parseSimilarArtists(std::string_view json);

struct SimilarTrack {
    std::string artist;
    std::string title;
    double match = 0;  // 0..1
};
std::optional<std::vector<SimilarTrack>> parseSimilarTracks(std::string_view json);

struct ArtistBio {
    std::string name;
    std::string summary;  // plain text: markup, entities and the "Read more on Last.fm" tail removed; "" = Last.fm has no bio
    std::string url;      // the artist's page on Last.fm
    std::vector<std::string> tags;
};
std::optional<ArtistBio> parseArtistInfo(std::string_view json);

// Last.fm's bio text is HTML-ish ("… <a href=…>Read more on Last.fm</a>"): drop tags and the tail, decode the common entities, trim.
std::string plainBio(std::string_view text);

struct LovedEntry {
    std::string artist;
    std::string title;
    std::int64_t lovedAt = 0;  // Unix seconds, 0 = unknown
};
struct LovedPage {
    int page = 1;
    int totalPages = 1;
    int total = 0;
    std::vector<LovedEntry> entries;
};
std::optional<LovedPage> parseLovedTracks(std::string_view json);

// ---- Loved tracks <-> likes ----------------------------------------------------------------------------------------------

struct LovedCounts {
    int matched = 0;   // library tracks now liked because Last.fm has them loved
    int already = 0;   // of those, liked before
    int unmatched = 0; // loved on Last.fm, not in the library
};
// Likes every library track that matches a loved track (D90 matching). Never removes a like. Reading the same page again changes nothing.
// One transaction. Throws library::DatabaseError.
LovedCounts applyLoved(library::Database& db, const TrackMatcher& matcher, const std::vector<LovedEntry>& entries, std::int64_t now);

// The outbox of likes / unlikes waiting to go to Last.fm (table `love_outbox`). A like followed by an unlike of the same track
// (or the reverse) before it was sent cancels out: only the newest state is kept per artist + title.
struct PendingLove {
    std::int64_t id = 0;
    std::string artist;
    std::string track;
    bool love = true;
    int attempts = 0;
};
void enqueueLove(library::Database& db, std::string_view artist, std::string_view track, bool love, std::int64_t now);
// Oldest first.
std::vector<PendingLove> pendingLoves(library::Database& db, int limit = 50);
void removePendingLove(library::Database& db, std::int64_t id);
void notePendingLoveFailed(library::Database& db, std::int64_t id);
std::int64_t pendingLoveCount(library::Database& db);
// Puts every liked library track into the outbox as "love" (the "Send my likes to Last.fm" button). Returns how many.
int enqueueAllLikedTracks(library::Database& db, std::int64_t now);
// The artist and title of a library track as Last.fm should hear them (corrections count: v_tracks). nullopt if the id is unknown.
std::optional<std::pair<std::string, std::string>> trackNames(library::Database& db, std::int64_t trackId);

}  // namespace mp::core::lastfm
