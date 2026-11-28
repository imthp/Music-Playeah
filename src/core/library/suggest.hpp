#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/lastfm/discovery.hpp"
#include "core/library/database.hpp"

namespace mp::core::library::suggest {

// ---- For You and "Continue with similar music" (milestone 9, SPEC §9, D20, D92) -------------------------------------------
//
// Qt-free. The app fetches Last.fm's similar artists / tracks (cached 7 days) for the seeds this file chooses and hands the
// answers back; everything that decides what is suggested is here, tested without a network:
//   1. seeds: top artists and tracks from the last 90 days of plays (plays read back from Last.fm and external plays count),
//      likes as strong seeds (a liked track, artist or album adds weight to its artist);
//   2. score: sum over seeds of seed weight x similarity match; seeds and duplicates removed;
//   3. split: "In your library" (owned, not played for 30+ days) and "Discover" (not owned, links to Last.fm);
//   4. offline: without Last.fm (no key, no network) the same page is built from genre / composer / artist of the seeds.
// Autoplay picks only from the library, whole works never single movements, nothing played in the last 24 hours, and never the
// same artist twice in a row.

inline constexpr int kSeedArtists = 10;
inline constexpr int kSeedTracks = 20;
inline constexpr int kSeedDays = 90;
inline constexpr std::int64_t kNotPlayedForS = 30LL * 24 * 3600;  // "In your library": not played for 30+ days
inline constexpr std::int64_t kAutoplayCooldownS = 24LL * 3600;   // autoplay skips what was played in the last 24 h
inline constexpr double kLikedArtistBoost = 1.5;
inline constexpr double kLikedTrackBoost = 0.5;   // per liked track of the artist, at most kLikedTrackBoostCap in all
inline constexpr double kLikedTrackBoostCap = 2.0;
inline constexpr double kLikedAlbumBoost = 0.5;
inline constexpr double kLikedSeedTrackBoost = 1.5;

struct SeedArtist {
    std::string name;     // as it is spelled in the library, else as Last.fm / the import spells it
    std::string key;      // lastfm::artistKey(name)
    double weight = 0;    // plays / the busiest seed's plays (0..1) plus the likes' boosts
    int plays = 0;
    int likes = 0;        // liked tracks of this artist (+1 for a liked artist, + liked albums)
};
struct SeedTrack {
    std::string artist;
    std::string title;
    double weight = 0;
};
struct Seeds {
    std::vector<SeedArtist> artists;  // heaviest first, at most kSeedArtists
    std::vector<SeedTrack> tracks;    // heaviest first, at most kSeedTracks
    bool empty() const { return artists.empty() && tracks.empty(); }
};
Seeds loadSeeds(Database& db, std::int64_t now);

// What Last.fm said is similar to one seed.
struct ArtistSimilarity {
    std::string seed;     // the seed artist's name
    double seedWeight = 0;
    std::vector<lastfm::SimilarArtist> similar;
};
struct TrackSimilarity {
    std::string seedArtist;
    std::string seedTitle;
    double seedWeight = 0;
    std::vector<lastfm::SimilarTrack> similar;
};

struct ArtistCandidate {
    std::string name;
    std::string key;
    double score = 0;
    std::string because;  // the seed that contributed most
};
struct TrackCandidate {
    std::string artist;
    std::string title;
    double score = 0;
    std::string because;
};
// Seeds (by artistKey) and duplicates (the same key from several seeds adds up) are removed. Best first.
std::vector<ArtistCandidate> scoreArtists(const std::vector<ArtistSimilarity>& sets, const Seeds& seeds);
std::vector<TrackCandidate> scoreTracks(const std::vector<TrackSimilarity>& sets, const Seeds& seeds);

struct AlbumPick {
    std::int64_t albumId = 0;
    std::string title;
    std::string artist;
    int year = 0;
    std::string artHash;
    double score = 0;
    std::string because;  // "Similar to Halden", "More from Halden", "Same genre as Halden (Ambient)"
};
struct TrackPick {
    std::int64_t trackId = 0;  // a track of the work (the first movement) or the track itself
    std::int64_t workId = 0;   // 0 = a single track; otherwise play the whole work (SPEC §7b)
    std::string title;
    std::string artist;
    std::int64_t albumId = 0;
    double score = 0;
    std::string because;
};
struct DiscoverPick {
    std::string name;
    double score = 0;
    std::string because;
    std::string url;  // https://www.last.fm/music/<name>
};
struct ForYou {
    std::vector<AlbumPick> albums;     // In your library
    std::vector<TrackPick> tracks;     // In your library
    std::vector<DiscoverPick> discover;
    bool offline = false;              // built without Last.fm (genre / artist of the seeds)
    bool noSeeds = false;              // nothing played or liked yet
};
struct ForYouLimits {
    int albums = 24;
    int tracks = 30;
    int discover = 24;
    int albumsPerArtist = 2;
};
// The online page: candidates from Last.fm split into the two lists.
ForYou buildForYou(Database& db, const Seeds& seeds, const std::vector<ArtistCandidate>& artists, const std::vector<TrackCandidate>& tracks,
                   std::int64_t now, const ForYouLimits& limits = {});
// The offline page: library albums and tracks that share a genre or an artist with the seeds, not played for 30+ days.
ForYou buildOfflineForYou(Database& db, const Seeds& seeds, std::int64_t now, const ForYouLimits& limits = {});

// ---- Continue with similar music ---------------------------------------------------------------------------------------------

struct AutoplayContext {
    std::vector<std::int64_t> recentTrackIds;  // the last ~5 tracks played, newest first
    std::int64_t now = 0;
    int wanted = 3;                            // how many tracks / works to add
    std::uint64_t seed = 0;                    // 0 = random; tests pass a fixed one
};
struct AutoplayPick {
    std::int64_t trackId = 0;
    std::int64_t workId = 0;   // != 0: add the whole work, in movement order
    std::string label;         // "Autoplay · similar to Halden"
};
// `similar`: Last.fm's answers for the recent tracks' artists (may be empty: no key, no network, nothing found); anything
// they do not cover is filled from the library (same artist, composer or genre, close in year).
std::vector<AutoplayPick> pickAutoplay(Database& db, const AutoplayContext& ctx, const std::vector<ArtistSimilarity>& similar);
// The artists of the recent tracks, with the weights autoplay gives them (newest 1.0, then x0.75 each): what the app asks Last.fm about.
std::vector<std::pair<std::string, double>> autoplaySeedArtists(Database& db, const std::vector<std::int64_t>& recentTrackIds);

}  // namespace mp::core::library::suggest
