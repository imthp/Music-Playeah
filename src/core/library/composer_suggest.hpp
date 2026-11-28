#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/library/database.hpp"

namespace mp::core::library {

// Albums whose works have no composer tag (Browse → Works → "No composer tag"), and who the composer probably is
// (M7b, D82). Offline evidence only; the app adds MusicBrainz's answer.

struct AlbumWithoutComposer {
    std::int64_t albumId = 0;
    std::string title;
    std::string albumArtist;
    int tracks = 0;   // existing tracks in a work but without a composer
    int works = 0;
};
// Every such album, A-Z.
std::vector<AlbumWithoutComposer> albumsWithoutComposer(Database& db);

struct ComposerSuggestion {
    std::string name;
    std::string reason;   // "catalog" / "title" / "album_artist"
    std::string detail;   // "BWV numbers are Johann Sebastian Bach's in your library", ...
    int score = 0;        // higher first
};
// Best first, each name once (folded):
//  - catalog: the catalog prefix of the album's works (BWV, RV, HWV, Hob., D., K., S.) belongs to one composer in the
//    library; or, for the prefixes that name one composer anywhere (BWV, HWV, RV, Hob., D.), that composer (spelled as
//    the library spells them when it knows them);
//  - title: the album or its tracks start with a composer the library knows ("Bach: Cello Suites", "J.S. Bach - ...");
//  - album_artist: the album artist (not "Various Artists"), which many classical tags put there.
std::vector<ComposerSuggestion> suggestComposers(Database& db, std::int64_t albumId);

}  // namespace mp::core::library
