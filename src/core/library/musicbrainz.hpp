#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/library/release.hpp"

namespace mp::core::library::musicbrainz {

// MusicBrainz web service 2 (https://musicbrainz.org/doc/MusicBrainz_API). Qt-free: this builds the requests and
// reads the answers; the app sends them (throttled to one a second, with a User-Agent that names the app).

inline constexpr const char* kService = "musicbrainz";

// The Lucene query of a release search for an album: release:"title" AND artist:"name". The artist is left out for
// "Various Artists" and when empty. Quotes and backslashes in the values are escaped.
std::string searchQuery(std::string_view album, std::string_view albumArtist);

// The path and query (after https://musicbrainz.org) of a release search / lookup, JSON format.
std::string searchPath(std::string_view luceneQuery, int limit = 10);
std::string releasePath(std::string_view mbid);
// A release id is 36 characters of hex digits and dashes; anything else must not be put into a URL.
bool isMbid(std::string_view text);

// Cover Art Archive: the list of images of a release, and the front image itself (redirects to a file on archive.org).
std::string coverListUrl(std::string_view releaseMbid);
std::string coverFrontUrl(std::string_view releaseMbid, int size = 500);  // size: 250, 500 or 1200

// Search answer -> releases without tracks (id, title, artist, date, country, label, trackCount, score).
// Returns an empty list for anything that is not a search answer.
std::vector<Release> parseSearch(std::string_view json);

// Release lookup answer (with recordings) -> the release with its tracks in disc order, composer and work filled in
// where the recording is linked to a work, performers from the recording's (and the release's) relationships: instrument
// and vocal -> performer with the instrument, conductor, performing orchestra -> ensemble. nullopt for anything that is
// not a release.
std::optional<Release> parseRelease(std::string_view json);

// Cover Art Archive answer -> the images of a release, front covers first.
struct CoverImage {
    std::string url;        // full size
    std::string thumbnail;  // 500 px, "" if none
    bool front = false;
};
std::vector<CoverImage> parseCoverList(std::string_view json);

// ---- works (M7b) ----
// A work as MusicBrainz knows it: lookup (/ws/2/work/<id>?inc=work-rels+aliases+artist-rels) or search hit.
struct MbWork {
    std::string id;
    std::string title;          // as MusicBrainz writes it, often the original language ("Le quattro stagioni")
    std::string englishTitle;   // primary English alias, else `title` ("The Four Seasons")
    std::string type;           // "Concerto", "Suite", ... ("" if unknown)
    std::string composer;       // from composer relationships, "; " between several ("" in a bare lookup)
    std::vector<WorkRef> parents;  // works this one is part of
    int score = 0;              // search score 0..100 (search hits only)
};
std::string workPath(std::string_view mbid);
// work:(words of the title) AND artist:(words of the composer).
std::string workSearchPath(std::string_view title, std::string_view composer, int limit = 5);
std::optional<MbWork> parseWork(std::string_view json);
std::vector<MbWork> parseWorkSearch(std::string_view json);
// Of the works a piece is part of, the one to show as its collection: a named set before an opus / catalog set.
std::optional<WorkRef> chooseCollection(const std::vector<WorkRef>& parents);

// "2012-05-01" / "2012-05" / "2012" -> 2012; 0 if it does not start with four digits.
int yearOfDate(std::string_view date);

}  // namespace mp::core::library::musicbrainz
