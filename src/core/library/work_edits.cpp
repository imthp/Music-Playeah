#include "core/library/work_edits.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <set>

#include "core/library/likes.hpp"
#include "core/library/works.hpp"
#include "core/text.hpp"

namespace mp::core::library {

namespace {

constexpr const char* kSplitMarker = "split:";

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::int64_t idOfKey(Database& db, const std::string& key) {
    Statement s = db.prepare("SELECT id FROM works WHERE work_key = ?1");
    s.bind(1, key);
    return s.step() ? s.getInt(0) : 0;
}

std::string keyOfId(Database& db, std::int64_t id) {
    Statement s = db.prepare("SELECT work_key FROM works WHERE id = ?1");
    s.bind(1, id);
    return s.step() ? s.getText(0) : std::string();
}

std::string titleOfId(Database& db, std::int64_t id) {
    Statement s = db.prepare("SELECT title FROM works WHERE id = ?1");
    s.bind(1, id);
    return s.step() ? s.getText(0) : std::string();
}

// "<composer key>\x1F": the part of a work key that says whose work it is.
std::string composerPart(const std::string& key) {
    const std::size_t sep = key.find('\x1F');
    return sep == std::string::npos ? std::string() : key.substr(0, sep + 1);
}

bool hasTracks(Database& db, std::int64_t workId) {
    return db.scalarInt("SELECT EXISTS(SELECT 1 FROM tracks WHERE work_id = " + std::to_string(workId) + ")") != 0;
}

void moveAll(Database& db, std::int64_t from, std::int64_t to) {
    Statement move = db.prepare("UPDATE tracks SET work_id = ?2 WHERE work_id = ?1");
    move.bind(1, from).bind(2, to);
    move.run();
    moveWorkLikes(db, from, to);  // a liked work stays liked (D48)
}

std::vector<std::int64_t> recordingTracks(Database& db, std::int64_t workId, std::int64_t albumId) {
    std::vector<std::int64_t> out;
    Statement s = db.prepare("SELECT id FROM tracks WHERE work_id = ?1 AND album_id = ?2");
    s.bind(1, workId).bind(2, albumId);
    while (s.step()) out.push_back(s.getInt(0));
    return out;
}

void assign(Database& db, const std::vector<std::int64_t>& tracks, const std::string& key, const std::string& title) {
    Statement put = db.prepare(
        "INSERT INTO work_assignments(track_id, work_key, title, created_at) VALUES (?1, ?2, ?3, ?4) "
        "ON CONFLICT(track_id) DO UPDATE SET work_key = excluded.work_key, title = excluded.title, created_at = excluded.created_at");
    const std::int64_t now = nowSeconds();
    for (const std::int64_t t : tracks) {
        put.bind(1, t).bind(2, key).bind(3, title).bind(4, now);
        put.run();
    }
}

std::int64_t workOfTrack(Database& db, std::int64_t trackId) {
    Statement s = db.prepare("SELECT COALESCE(work_id, 0) FROM tracks WHERE id = ?1");
    s.bind(1, trackId);
    return s.step() ? s.getInt(0) : -1;
}

}  // namespace

void applyWorkEdits(Database& db) {
    // 1. Merges by hand. Repeated so a chain (A into B, B into C) ends in C.
    {
        std::vector<std::pair<std::string, std::string>> aliases;
        Statement s = db.prepare("SELECT from_key, to_key FROM work_aliases");
        while (s.step()) aliases.emplace_back(s.getText(0), s.getText(1));
        for (int round = 0; round < 5 && !aliases.empty(); ++round) {
            bool moved = false;
            for (const auto& [from, to] : aliases) {
                const std::int64_t f = idOfKey(db, from);
                const std::int64_t t = idOfKey(db, to);
                if (f != 0 && t != 0 && f != t && hasTracks(db, f)) {
                    moveAll(db, f, t);
                    moved = true;
                }
            }
            if (!moved) break;
        }
    }

    // 2. Works MusicBrainz says are one piece (only links from a matched album, not from a search by title).
    {
        Statement s = db.prepare(
            "SELECT mbid, group_concat(work_key, char(10)) FROM work_mb WHERE source = 'release' AND mbid <> '' "
            "GROUP BY mbid HAVING COUNT(*) > 1");
        std::vector<std::string> groups;
        while (s.step()) groups.push_back(s.getText(1));
        for (const std::string& g : groups) {
            std::vector<std::int64_t> ids;
            for (std::size_t start = 0; start <= g.size();) {
                const std::size_t nl = std::min(g.find('\n', start), g.size());
                const std::int64_t id = idOfKey(db, g.substr(start, nl - start));
                if (id != 0 && hasTracks(db, id)) ids.push_back(id);
                start = nl + 1;
            }
            if (ids.size() < 2) continue;
            const std::int64_t target = *std::min_element(ids.begin(), ids.end());
            for (const std::int64_t id : ids) {
                if (id != target) moveAll(db, id, target);
            }
        }
    }

    // 3. Recordings split off, moved or taken out of works by hand.
    {
        struct Row {
            std::int64_t track;
            std::string key;
            std::string title;
            std::int64_t currentWork;
            std::int64_t composerId;
        };
        std::vector<Row> rows;
        Statement s = db.prepare(
            "SELECT a.track_id, a.work_key, a.title, COALESCE(t.work_id, 0), COALESCE(t.composer_id, 0) "
            "FROM work_assignments a JOIN tracks t ON t.id = a.track_id");
        while (s.step()) rows.push_back({s.getInt(0), s.getText(1), s.getText(2), s.getInt(3), s.getInt(4)});
        Statement setWork = db.prepare("UPDATE tracks SET work_id = ?2 WHERE id = ?1");
        Statement clearWork = db.prepare("UPDATE tracks SET work_id = NULL WHERE id = ?1");
        Statement create = db.prepare(
            "INSERT INTO works(composer_id, title, catalog_no, sort_key, work_key, number_key, titles, family_key, family_label) "
            "SELECT ?1, ?2, (SELECT catalog_no FROM works WHERE id = ?4), ?3, ?5, '', ?2, "
            "COALESCE((SELECT family_key FROM works WHERE id = ?4), ''), COALESCE((SELECT family_label FROM works WHERE id = ?4), '')");
        for (const Row& r : rows) {
            if (r.key.empty()) {
                clearWork.bind(1, r.track);
                clearWork.run();
                continue;
            }
            std::int64_t id = idOfKey(db, r.key);
            if (id == 0) {
                if (r.key.find(kSplitMarker) == std::string::npos) {
                    continue;  // moved into a work that no longer exists: detection decides
                }
                r.composerId != 0 ? create.bind(1, r.composerId) : create.bind(1, nullptr);
                create.bind(2, r.title).bind(3, normalizeText(r.title)).bind(4, r.currentWork).bind(5, r.key);
                create.run();
                id = db.lastInsertRowId();
            }
            if (id != r.currentWork) {
                setWork.bind(1, r.track).bind(2, id);
                setWork.run();
            }
        }
    }

    // 4. Collections from MusicBrainz name the family (D38 stays the fallback).
    db.exec(
        "UPDATE works SET family_key = 'mb:' || (SELECT m.collection_mbid FROM work_mb m WHERE m.work_key = works.work_key), "
        "family_label = (SELECT m.collection_title FROM work_mb m WHERE m.work_key = works.work_key) "
        "WHERE work_key IN (SELECT work_key FROM work_mb WHERE collection_mbid <> '' AND collection_title <> '')");

    db.exec("DELETE FROM works WHERE NOT EXISTS (SELECT 1 FROM tracks WHERE work_id = works.id)");
    pruneLikes(db);
}

bool mergeWorks(Database& db, std::int64_t fromWorkId, std::int64_t intoWorkId) {
    if (fromWorkId == intoWorkId) return false;
    Transaction tx(db);
    const std::string from = keyOfId(db, fromWorkId);
    const std::string into = keyOfId(db, intoWorkId);
    if (from.empty() || into.empty()) return false;
    const std::int64_t now = nowSeconds();
    // No cycles: a merge the other way is taken back; merges into the old work follow it.
    {
        Statement drop = db.prepare("DELETE FROM work_aliases WHERE from_key = ?1 AND to_key = ?2");
        drop.bind(1, into).bind(2, from);
        drop.run();
        Statement follow = db.prepare("UPDATE work_aliases SET to_key = ?2, to_title = ?3 WHERE to_key = ?1");
        follow.bind(1, from).bind(2, into).bind(3, titleOfId(db, intoWorkId));
        follow.run();
        Statement moved = db.prepare("UPDATE work_assignments SET work_key = ?2 WHERE work_key = ?1");
        moved.bind(1, from).bind(2, into);
        moved.run();
    }
    Statement put = db.prepare(
        "INSERT INTO work_aliases(from_key, to_key, from_title, to_title, created_at) VALUES (?1, ?2, ?3, ?4, ?5) "
        "ON CONFLICT(from_key) DO UPDATE SET to_key = excluded.to_key, to_title = excluded.to_title, created_at = excluded.created_at");
    put.bind(1, from).bind(2, into).bind(3, titleOfId(db, fromWorkId)).bind(4, titleOfId(db, intoWorkId)).bind(5, now);
    put.run();
    // Tracks split off into the old work by hand belong to the merged one now.
    if (from.find(kSplitMarker) != std::string::npos) {
        Statement s = db.prepare("UPDATE work_assignments SET work_key = ?2 WHERE work_key = ?1");
        s.bind(1, from).bind(2, into);
        s.run();
    }
    applyWorkEdits(db);
    tx.commit();
    return true;
}

bool unmergeWork(Database& db, std::string_view fromKey) {
    {
        Transaction tx(db);
        std::string to;
        {
            Statement s = db.prepare("SELECT to_key FROM work_aliases WHERE from_key = ?1");
            s.bind(1, fromKey);
            if (!s.step()) return false;
            to = s.getText(0);
        }
        Statement drop = db.prepare("DELETE FROM work_aliases WHERE from_key = ?1");
        drop.bind(1, fromKey);
        drop.run();
        // Detected again, the merged work's tracks find their own key.
        Statement again = db.prepare("UPDATE tracks SET works_done = 0 WHERE work_id = (SELECT id FROM works WHERE work_key = ?1)");
        again.bind(1, to);
        again.run();
        tx.commit();
    }
    resolveWorks(db);
    return true;
}

std::int64_t splitRecording(Database& db, std::int64_t workId, std::int64_t albumId, std::string_view title) {
    Transaction tx(db);
    const std::string key = keyOfId(db, workId);
    const auto tracks = recordingTracks(db, workId, albumId);
    if (key.empty() || tracks.empty()) return -1;
    std::string shown = trimText(title);
    if (shown.empty()) shown = titleOfId(db, workId);
    const std::size_t sep = key.find('\x1F');
    const std::string identity = sep == std::string::npos ? key : key.substr(sep + 1);
    const std::string newKey = composerPart(key) + kSplitMarker + std::to_string(albumId) + ":" + identity;
    assign(db, tracks, newKey, shown);
    applyWorkEdits(db);
    const std::int64_t now = workOfTrack(db, tracks.front());
    tx.commit();
    return now;
}

std::int64_t detachRecording(Database& db, std::int64_t workId, std::int64_t albumId) {
    Transaction tx(db);
    const auto tracks = recordingTracks(db, workId, albumId);
    if (tracks.empty()) return -1;
    assign(db, tracks, "", "");
    applyWorkEdits(db);
    tx.commit();
    return 0;
}

std::int64_t moveRecording(Database& db, std::int64_t workId, std::int64_t albumId, std::int64_t intoWorkId) {
    Transaction tx(db);
    const std::string into = keyOfId(db, intoWorkId);
    const auto tracks = recordingTracks(db, workId, albumId);
    if (into.empty() || tracks.empty() || workId == intoWorkId) return -1;
    assign(db, tracks, into, titleOfId(db, intoWorkId));
    applyWorkEdits(db);
    const std::int64_t now = workOfTrack(db, tracks.front());
    tx.commit();
    return now;
}

bool resetWorkAssignments(Database& db, std::int64_t workId) {
    {
        Transaction tx(db);
        const std::string key = keyOfId(db, workId);
        if (key.empty()) return false;
        Statement again = db.prepare(
            "UPDATE tracks SET works_done = 0 WHERE id IN (SELECT track_id FROM work_assignments WHERE work_key = ?1)");
        again.bind(1, key);
        again.run();
        Statement drop = db.prepare("DELETE FROM work_assignments WHERE work_key = ?1");
        drop.bind(1, key);
        drop.run();
        tx.commit();
    }
    resolveWorks(db);
    return true;
}

WorkEditState workEditState(Database& db, std::int64_t workId) {
    WorkEditState out;
    const std::string key = keyOfId(db, workId);
    if (key.empty()) return out;
    {
        Statement s = db.prepare("SELECT from_key, from_title FROM work_aliases WHERE to_key = ?1 ORDER BY created_at");
        s.bind(1, key);
        while (s.step()) out.merged.push_back({s.getText(0), s.getText(1)});
    }
    {
        Statement s = db.prepare("SELECT COUNT(*) FROM work_assignments WHERE work_key = ?1");
        s.bind(1, key);
        out.assignedTracks = s.step() ? static_cast<int>(s.getInt(0)) : 0;
    }
    out.madeByHand = key.find(kSplitMarker) != std::string::npos;
    Statement m = db.prepare("SELECT mbid, collection_mbid, collection_title, checked_at FROM work_mb WHERE work_key = ?1");
    m.bind(1, key);
    if (m.step()) {
        out.mbid = m.getText(0);
        out.collectionMbid = m.getText(1);
        out.collectionTitle = m.getText(2);
        out.collectionChecked = m.getInt(3) != 0;
    }
    return out;
}

std::vector<WorkLink> linksFromRelease(Database& db, const LibraryAlbum& album, const Release& release,
                                       const std::vector<int>& releaseIndex) {
    std::map<std::int64_t, std::vector<const ReleaseTrack*>> byWork;
    for (std::size_t i = 0; i < album.tracks.size() && i < releaseIndex.size(); ++i) {
        const int j = releaseIndex[i];
        if (album.tracks[i].workId == 0 || j < 0 || j >= static_cast<int>(release.tracks.size())) continue;
        byWork[album.tracks[i].workId].push_back(&release.tracks[static_cast<std::size_t>(j)]);
    }
    std::vector<WorkLink> out;
    for (const auto& [workId, tracks] : byWork) {
        const std::string key = keyOfId(db, workId);
        if (key.empty()) continue;
        WorkLink link;
        link.workKey = key;
        link.source = "release";
        std::vector<const ReleaseTrack*> known;
        for (const ReleaseTrack* t : tracks) {
            if (!t->workId.empty()) known.push_back(t);
        }
        if (known.empty()) continue;
        const bool sameWork = std::all_of(known.begin(), known.end(), [&](const ReleaseTrack* t) { return t->workId == known.front()->workId; });
        if (tracks.size() == 1 || (sameWork && known.size() == tracks.size() && known.front()->workParents.empty())) {
            // One track, or every movement linked to the piece itself.
            link.mbid = known.front()->workId;
            link.title = known.front()->work;
        } else {
            // Movements: the piece is the parent all of them share.
            std::vector<WorkRef> common = known.front()->workParents;
            for (const ReleaseTrack* t : known) {
                std::erase_if(common, [&](const WorkRef& p) {
                    return std::find(t->workParents.begin(), t->workParents.end(), p) == t->workParents.end();
                });
            }
            if (common.empty()) continue;
            link.mbid = common.front().id;
            link.title = common.front().title;
        }
        out.push_back(std::move(link));
    }
    return out;
}

void storeWorkLink(Database& db, const WorkLink& link) {
    if (link.workKey.empty()) return;
    bool detectAgain = false;
    {
    Transaction tx(db);
    if (link.source != "release") {
        Statement s = db.prepare("SELECT source FROM work_mb WHERE work_key = ?1");
        s.bind(1, link.workKey);
        if (s.step() && s.getText(0) == "release") return;  // what a matched album said wins over a search by title
    }
    {
        // A new piece for the same work starts the collection over; the same piece keeps what is known.
        Statement old = db.prepare("SELECT mbid, collection_mbid, collection_title, checked_at FROM work_mb WHERE work_key = ?1");
        old.bind(1, link.workKey);
        WorkLink stored = link;
        std::int64_t checkedAt = link.checked ? nowSeconds() : 0;
        if (old.step() && old.getText(0) == link.mbid && !link.checked) {
            stored.collectionMbid = old.getText(1);
            stored.collectionTitle = old.getText(2);
            checkedAt = old.getInt(3);
        }
        old.reset();
        Statement put = db.prepare(
            "INSERT INTO work_mb(work_key, mbid, title, collection_mbid, collection_title, source, checked_at) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7) ON CONFLICT(work_key) DO UPDATE SET mbid = excluded.mbid, title = excluded.title, "
            "collection_mbid = excluded.collection_mbid, collection_title = excluded.collection_title, "
            "source = CASE WHEN work_mb.source = 'release' AND excluded.mbid = work_mb.mbid THEN 'release' ELSE excluded.source END, "
            "checked_at = excluded.checked_at");
        put.bind(1, stored.workKey).bind(2, stored.mbid).bind(3, stored.title).bind(4, stored.collectionMbid)
            .bind(5, stored.collectionTitle).bind(6, stored.source).bind(7, checkedAt);
        put.run();
    }
    // A collection that went away gives the family back to the titles (D38): detect the work's tracks again.
    if (link.checked && link.collectionMbid.empty()) {
        Statement again = db.prepare(
            "UPDATE tracks SET works_done = 0 WHERE work_id = (SELECT id FROM works WHERE work_key = ?1) "
            "AND (SELECT family_key FROM works WHERE work_key = ?1) LIKE 'mb:%'");
        again.bind(1, link.workKey);
        again.run();
        detectAgain = db.changes() > 0;
    }
    applyWorkEdits(db);
    tx.commit();
    }
    if (detectAgain) {
        resolveWorks(db);
    }
}

std::vector<WorkLink> pendingWorkLinks(Database& db) {
    std::vector<WorkLink> out;
    Statement s = db.prepare(
        "SELECT work_key, mbid, title, source FROM work_mb WHERE checked_at = 0 AND mbid <> '' "
        "AND work_key IN (SELECT work_key FROM works) ORDER BY work_key");
    while (s.step()) {
        WorkLink l;
        l.workKey = s.getText(0);
        l.mbid = s.getText(1);
        l.title = s.getText(2);
        l.source = s.getText(3);
        out.push_back(std::move(l));
    }
    return out;
}

std::vector<UnlinkedWork> unlinkedWorks(Database& db, const std::vector<std::int64_t>& workIds) {
    std::vector<UnlinkedWork> out;
    std::string filter;
    if (!workIds.empty()) {
        filter = " AND w.id IN (";
        for (std::size_t i = 0; i < workIds.size(); ++i) filter += (i ? "," : "") + std::to_string(workIds[i]);
        filter += ")";
    }
    Statement s = db.prepare(
        "SELECT w.id, w.work_key, w.title, c.name FROM works w JOIN artists c ON c.id = w.composer_id "
        "WHERE NOT EXISTS (SELECT 1 FROM work_mb m WHERE m.work_key = w.work_key) "
        "AND EXISTS (SELECT 1 FROM tracks t WHERE t.work_id = w.id AND t.missing_since IS NULL)" + filter +
        " ORDER BY w.sort_key");
    while (s.step()) out.push_back({s.getInt(0), s.getText(1), s.getText(2), s.getText(3)});
    return out;
}

}  // namespace mp::core::library
