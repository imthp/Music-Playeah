#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "core/library/database.hpp"
#include "core/library/release.hpp"

namespace mp::core::library {

// Corrections the user (or MusicBrainz, with the user's say) made to tags (SPEC §7, D18, D71). They live in
// `tag_overrides`, one row per track and field, and win over the file tag everywhere through the `v_tracks` / `v_tags`
// views. Files are never modified; a rescan never touches an override.
//
// After a change the derived tables (artists, albums, works, covers) have to be made again from the effective tags;
// every method here does that before it returns (`settle`). A correction that changes an album's title or artist for
// all its tracks keeps the album's heart, tags and chosen cover (see resolveEntities).
//
// Not thread-safe: use it from one thread (the UI thread), on the Library's connection. Must not be called while a
// scan is running (the scanner has its own writer connection and the same tables).

// The tag fields that can be corrected: the `tracks` columns v_tracks takes from file tags.
bool isOverridableField(std::string_view field);
// year, disc_no, track_no, movement_no, movement_total: stored as text in tag_overrides, read back as numbers.
bool isIntegerField(std::string_view field);
// The fields in the order a form shows them.
const std::vector<std::string>& overridableFields();

struct OverrideChange {
    std::int64_t trackId = 0;
    std::string field;
    std::string value;  // text fields are trimmed; integer fields must be digits ("" means 0)
};

struct OverrideOutcome {
    int written = 0;    // overrides stored or changed
    int removed = 0;    // the new value equals the file's own tag: the override was dropped instead
    int unchanged = 0;  // same value as the existing override, nothing written
    int rejected = 0;   // unknown track or field, or a value that is not valid for the field
};

// One field of one track as the edit form needs it.
struct FieldState {
    std::string field;
    std::string fileValue;   // what the file's tag says ("" / "0" when absent)
    std::string value;       // effective: the override if there is one, else the file value
    bool overridden = false;
    std::string source;      // manual / musicbrainz / discogs, when overridden
    std::string sourceId;    // release id of that source, "" if none
};

// How much of an album has been corrected.
struct AlbumCorrections {
    int tracks = 0;           // all tracks of the album, missing files included
    int correctedTracks = 0;  // tracks with at least one override
    int corrections = 0;      // overrides in all
    std::string source;       // source of the newest correction that has a release id ("" if none)
    std::string sourceId;
};

class Overrides {
public:
    explicit Overrides(Database& db) : db_(db) {}

    // Stores corrections in one transaction, then settles. `source` is "manual", "musicbrainz" or "discogs";
    // `sourceId` the release id the values came from (so a fix can be refreshed), or "".
    // A value equal to the file's own tag removes the override instead: there is nothing to remember.
    OverrideOutcome apply(const std::vector<OverrideChange>& changes, std::string_view source, std::string_view sourceId = {});

    // Performers and instruments from an online source (M7b, D78): each track's credits from that source are replaced
    // by `credits` (an empty list removes them). Stored in credit_overrides, turned into `credits` by the entity pass.
    // Returns how many tracks changed.
    int applyCredits(const std::vector<std::pair<std::int64_t, std::vector<ReleaseCredit>>>& credits, std::string_view source,
                     std::string_view sourceId = {});

    // Back to the file's tag. Returns how many overrides were removed (revertTrack / revertAlbum also drop the credits an
    // online source added).
    int revertField(std::int64_t trackId, std::string_view field);
    int revertTrack(std::int64_t trackId);
    int revertAlbum(std::int64_t albumId);

    // All overridable fields of a track, in overridableFields() order. Empty if there is no such track.
    std::vector<FieldState> fields(std::int64_t trackId);
    AlbumCorrections album(std::int64_t albumId);

    // Makes artists, albums, works and covers again for the tracks whose tags changed (resolveEntities, resolveWorks,
    // resolveArt). Called by the methods above; public for code that edits tag_overrides itself.
    void settle();

private:
    Database& db_;
};

}  // namespace mp::core::library
