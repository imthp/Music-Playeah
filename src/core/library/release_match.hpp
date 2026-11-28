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
    bool fromPerformers = false;  // an artist built from the performers the source credits (it named the composer)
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

// field "credits" (M7b): one album row, `current` / `proposed` are summaries ("Hilary Hahn (violin), ..."); applying it
// writes creditChanges() instead of a correction.
//
// The corrections for the chosen rows (`selectedRows` are indexes into diff.rows). Album rows become one correction per
// track of the album.
std::vector<OverrideChange> toChanges(const LibraryAlbum& album, const Diff& diff, const std::vector<int>& selectedRows);

// ---- performers (M7b) ----
// "Hilary Hahn; Los Angeles Chamber Orchestra; Jeffrey Kahane": soloists, other performers, ensembles, conductor, each
// once, "; " between them (a separator artist splitting always splits on). "" when there are no credits.
std::string performerText(const std::vector<ReleaseCredit>& credits);
// "Hilary Hahn (violin), Jeffrey Kahane (conductor), +2 more": for the diff view.
std::string creditsSummary(const std::vector<ReleaseCredit>& credits, std::size_t maxNames = 6);

struct TrackCredits {
    std::int64_t trackId = 0;
    std::vector<ReleaseCredit> credits;
};
// The credits of each matched library track: its release track's own, else the release's.
std::vector<TrackCredits> creditChanges(const LibraryAlbum& album, const Release& release, const Alignment& alignment);

// Artist texts the source credits as several people ("Lorn & Dolor" -> {"Lorn", "Dolor"}): rules for artist
// splitting (artists.hpp), so the album shows on each one's page.
struct ArtistSplit {
    std::string text;
    std::vector<std::string> parts;
};
std::vector<ArtistSplit> artistSplits(const Release& release);

}  // namespace mp::core::library
