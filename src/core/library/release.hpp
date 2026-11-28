#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mp::core::library {

// What an online source (MusicBrainz now, Discogs in 7b) knows about one release, in one shape, so matching and
// diffing do not care where it came from. Plain data, no behaviour.
struct ReleaseTrack {
    std::string id;         // the source's id of this recording ("" if none)
    std::string title;
    std::string artist;     // artist credit of the track as one string ("A & B")
    std::string composer;   // from work relationships; "" if the source has none
    std::string work;       // title of the work this recording performs; "" if unknown
    int disc = 1;           // 1-based medium
    int number = 0;         // 1-based position on the medium
    int lengthMs = 0;       // 0 = unknown
};

struct Release {
    std::string source;     // "musicbrainz" / "discogs"
    std::string id;         // release id (MusicBrainz: the MBID)
    std::string groupId;    // release group, for cover art fallbacks ("" if none)
    std::string title;
    std::string artist;     // album artist credit as one string
    std::string date;       // as the source writes it: "2012", "2012-05", "2012-05-01"
    int year = 0;           // from `date`; 0 = unknown
    std::string country;
    std::string label;
    std::string format;     // "CD", "Digital Media", ...
    int trackCount = 0;     // over all media (known from a search result, too)
    int discCount = 0;
    int score = 0;          // the source's own search score, 0..100
    std::vector<ReleaseTrack> tracks;  // empty for a search hit until the release is fetched
};

// An album of the library as matching needs it: the *effective* tags (corrections applied).
struct LibraryTrack {
    std::int64_t id = 0;
    std::string title;
    std::string artist;
    std::string composer;
    int disc = 0;
    int number = 0;
    int year = 0;
    int durationMs = 0;
};

struct LibraryAlbum {
    std::int64_t id = 0;
    std::string title;
    std::string albumArtist;
    int year = 0;
    std::vector<LibraryTrack> tracks;  // existing files only, in disc / track order
};

}  // namespace mp::core::library
