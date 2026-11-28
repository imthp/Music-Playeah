#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/library/database.hpp"
#include "core/library/overrides.hpp"
#include "core/library/release.hpp"

namespace mp::core::library {

// Matching an album of the library to a release from an online source, and turning the difference into corrections
// (SPEC §7). Pure functions on plain data (loadAlbum aside); no network, no database writes.

// The album as matching needs it: effective tags of its existing tracks, in disc / track order. nullopt-like: an
// album with no existing track comes back with an empty `tracks`.
LibraryAlbum loadAlbum(Database& db, std::int64_t albumId);

// How well a release fits the album, 0..1: title and artist similarity, track count, year. Used to order search
// results; the source's own score only breaks ties.
double rankRelease(const LibraryAlbum& album, const Release& release);

// Words of a title, folded (case, accents kept like normalizeText) with punctuation dropped: "Prélude (Live)" ->
// {"prélude", "live"}. Similarity of two titles = shared words / all words, 0..1.
double titleSimilarity(const std::string& a, const std::string& b);

// Which release track belongs to which library track.
struct Alignment {
    std::vector<int> releaseIndex;  // per library track (same order as album.tracks): index into release.tracks, -1 = none
    double confidence = 0;          // 0..1: the matched pairs' scores summed, over the larger of the two track counts
    int matched = 0;
};
Alignment alignTracks(const LibraryAlbum& album, const Release& release);

// One line of the side-by-side view.
struct DiffRow {
    enum class Scope { Album, Track };
    Scope scope = Scope::Track;
    std::int64_t trackId = 0;  // 0 for album rows (they apply to every track of the album)
    std::string field;         // an overridable field name: album, album_artist, year, title, artist, composer, track_no, disc_no
    std::string current;       // what the app shows now
    std::string proposed;      // what the release says
    bool selected = false;     // preselected: fills an empty value, or differs only in case / spacing
};

struct Diff {
    std::vector<DiffRow> rows;                     // only fields whose value would change
    std::vector<std::int64_t> unmatchedTracks;     // library tracks no release track was found for
    int unmatchedReleaseTracks = 0;                // release tracks no library track was matched to
    double confidence = 0;
};

// The difference between the album and the release: album title, album artist, year as album rows; title, artist,
// composer, disc and track number per matched track. A field the release does not know (empty composer, 0 year) is
// not proposed. Rows are in a stable order: album rows first, then tracks in album order.
Diff buildDiff(const LibraryAlbum& album, const Release& release, const Alignment& alignment);

// The corrections for the chosen rows (`selectedRows` are indexes into diff.rows). Album rows become one correction per
// track of the album.
std::vector<OverrideChange> toChanges(const LibraryAlbum& album, const Diff& diff, const std::vector<int>& selectedRows);

}  // namespace mp::core::library
