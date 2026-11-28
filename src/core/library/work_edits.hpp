#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "core/library/database.hpp"
#include "core/library/release.hpp"

namespace mp::core::library {

// Works merged, split and grouped by hand or by MusicBrainz (M7b, SPEC §7b "the user can merge/split works by hand",
// D80, D81). Work detection (works.cpp) stays as it is; these edits are applied on top of it after every detection, so a
// rescan never undoes them:
//  1. work_aliases: the work with key A is part of the work with key B (a merge).
//  2. work_mb, source "release": two works MusicBrainz says are one piece are merged.
//  3. work_assignments: these tracks belong to the work with key K (a split recording, or a recording moved), or to no
//     work (key "").
//  4. work_mb collections: the work's family (D38) becomes the MusicBrainz collection ("The Four Seasons").
// Keys, not ids: a work's id can change when it is detected again, its key (composer + identity) does not.

// Applies all of the above to `works` / tracks.work_id. Inside the caller's transaction (resolveWorks calls it last).
void applyWorkEdits(Database& db);

// ---- edits (each its own transaction; they leave the derived tables settled) ----

// `fromWorkId` becomes part of `intoWorkId` (every recording, now and after later scans). False if either is missing or
// they are the same.
bool mergeWorks(Database& db, std::int64_t fromWorkId, std::int64_t intoWorkId);
// Takes a merge back: the work with key `fromKey` is detected on its own again.
bool unmergeWork(Database& db, std::string_view fromKey);

// One recording (the tracks of `workId` on `albumId`): its own work (title "" = the work's title), no work, or part of
// another work. Return the id of the work the tracks are in afterwards (0 for none, -1 on failure).
std::int64_t splitRecording(Database& db, std::int64_t workId, std::int64_t albumId, std::string_view title);
std::int64_t detachRecording(Database& db, std::int64_t workId, std::int64_t albumId);
std::int64_t moveRecording(Database& db, std::int64_t workId, std::int64_t albumId, std::int64_t intoWorkId);
// Every recording of this work that was split off or moved here by hand goes back to what detection says.
bool resetWorkAssignments(Database& db, std::int64_t workId);

struct WorkEditState {
    struct Merged {
        std::string key;    // pass to unmergeWork
        std::string title;
    };
    std::vector<Merged> merged;  // works merged into this one by hand
    int assignedTracks = 0;      // tracks put into this work by hand (split off or moved here)
    bool madeByHand = false;     // the work exists only because a recording was split off
    // MusicBrainz
    std::string mbid;
    std::string collectionMbid;
    std::string collectionTitle;
    bool collectionChecked = false;
};
WorkEditState workEditState(Database& db, std::int64_t workId);

// ---- MusicBrainz works and collections ----

struct WorkLink {
    std::string workKey;          // works.work_key
    std::string mbid;             // the MusicBrainz work ("" = searched, nothing found)
    std::string title;
    std::string collectionMbid;   // "" = none (or not asked yet: checked == false)
    std::string collectionTitle;
    std::string source;           // "release" / "search"
    bool checked = false;         // the collection has been asked for
};

// The MusicBrainz piece of each library work on a matched album (`album` loaded after the fix, so its work ids are
// current). A work of several tracks is the piece their recordings' works are all part of; a work of one track is that
// recording's work. Works whose piece cannot be told are left out.
std::vector<WorkLink> linksFromRelease(Database& db, const LibraryAlbum& album, const Release& release,
                                       const std::vector<int>& releaseIndex);

// Stores a link (a "search" link never replaces a "release" one) and, when it names a collection, makes it the work's
// family at once. Own transaction.
void storeWorkLink(Database& db, const WorkLink& link);
// Links whose collection is still to be asked for.
std::vector<WorkLink> pendingWorkLinks(Database& db);
// Library works with tracks that have a composer and no link yet: [{work id, title, composer, key}] for "Find
// collections" of one composer (`composerWorkIds` limits it; empty = all).
struct UnlinkedWork {
    std::int64_t id = 0;
    std::string key;
    std::string title;
    std::string composer;
};
std::vector<UnlinkedWork> unlinkedWorks(Database& db, const std::vector<std::int64_t>& workIds);

}  // namespace mp::core::library
