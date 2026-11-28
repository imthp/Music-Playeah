#include "core/library/overrides.hpp"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>

#include "core/library/art.hpp"
#include "core/library/entities.hpp"
#include "core/library/works.hpp"
#include "core/text.hpp"

namespace mp::core::library {

namespace {

// Same order as the edit form. Must match the lists in schema.cpp (the view is generated from them).
const std::vector<std::string> kFields = {"title",    "artist",   "album_artist", "album",          "composer",
                                          "genre",    "year",     "disc_no",      "track_no",       "work_tag",
                                          "movement_no", "movement_name", "movement_total"};

constexpr const char* kIntegerFields[] = {"year", "disc_no", "track_no", "movement_no", "movement_total"};

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// "" -> "0"; digits only (at most 9, years and track numbers are small); anything else -> nullopt.
std::optional<std::string> cleanInteger(std::string_view text) {
    const std::string t = trimText(text);
    if (t.empty()) {
        return std::string("0");
    }
    if (t.size() > 9 || !std::all_of(t.begin(), t.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return std::nullopt;
    }
    return std::to_string(std::stoll(t));  // drops leading zeros: "07" == "7"
}

// The file's own value of a field as text (integers as numbers), from the raw `tracks` row; nullopt if no such track.
std::optional<std::string> fileValue(Database& db, std::int64_t trackId, const std::string& field) {
    // `field` is checked against kFields by every caller, so building the column name into the SQL is safe.
    Statement s = db.prepare("SELECT " + field + " FROM tracks WHERE id = ?1");
    s.bind(1, trackId);
    if (!s.step()) {
        return std::nullopt;
    }
    return s.getText(0);  // SQLite converts an INTEGER column to its decimal text
}

void markDirty(Database& db, std::int64_t trackId) {
    Statement s = db.prepare("UPDATE tracks SET resolved = 0, works_done = 0 WHERE id = ?1");
    s.bind(1, trackId);
    s.run();
}

}  // namespace

bool isOverridableField(std::string_view field) {
    return std::find(kFields.begin(), kFields.end(), field) != kFields.end();
}

bool isIntegerField(std::string_view field) {
    return std::any_of(std::begin(kIntegerFields), std::end(kIntegerFields), [&](const char* f) { return field == f; });
}

const std::vector<std::string>& overridableFields() { return kFields; }

OverrideOutcome Overrides::apply(const std::vector<OverrideChange>& changes, std::string_view source,
                                 std::string_view sourceId) {
    OverrideOutcome out;
    {
        Transaction tx(db_);
        Statement find = db_.prepare("SELECT value, source, COALESCE(source_id, '') FROM tag_overrides WHERE track_id = ?1 AND field = ?2");
        Statement upsert = db_.prepare(
            "INSERT INTO tag_overrides(track_id, field, value, source, source_id, updated_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6) "
            "ON CONFLICT(track_id, field) DO UPDATE SET value = excluded.value, source = excluded.source, "
            "source_id = excluded.source_id, updated_at = excluded.updated_at");
        Statement drop = db_.prepare("DELETE FROM tag_overrides WHERE track_id = ?1 AND field = ?2");
        const std::int64_t now = nowSeconds();
        const std::string src(source);
        const std::string srcId(sourceId);

        for (const OverrideChange& c : changes) {
            if (!isOverridableField(c.field)) {
                ++out.rejected;
                continue;
            }
            const bool integer = isIntegerField(c.field);
            std::string value;
            if (integer) {
                const auto n = cleanInteger(c.value);
                if (!n) {
                    ++out.rejected;
                    continue;
                }
                value = *n;
            } else {
                value = trimText(c.value);
            }
            const auto raw = fileValue(db_, c.trackId, c.field);
            if (!raw) {
                ++out.rejected;  // no such track
                continue;
            }
            const bool sameAsFile = integer ? (cleanInteger(*raw).value_or("0") == value) : (trimText(*raw) == value);

            find.bind(1, c.trackId).bind(2, c.field);
            const bool had = find.step();
            const std::string oldValue = had ? find.getText(0) : std::string();
            const std::string oldSource = had ? find.getText(1) : std::string();
            const std::string oldSourceId = had ? find.getText(2) : std::string();
            find.reset();

            if (sameAsFile) {
                if (had) {
                    drop.bind(1, c.trackId).bind(2, c.field);
                    drop.run();
                    markDirty(db_, c.trackId);
                    ++out.removed;
                } else {
                    ++out.unchanged;
                }
                continue;
            }
            if (had && oldValue == value && oldSource == src && oldSourceId == srcId) {
                ++out.unchanged;
                continue;
            }
            upsert.bind(1, c.trackId).bind(2, c.field).bind(3, value).bind(4, src);
            srcId.empty() ? upsert.bind(5, nullptr) : upsert.bind(5, srcId);
            upsert.bind(6, now);
            upsert.run();
            markDirty(db_, c.trackId);
            ++out.written;
        }
        tx.commit();
    }
    if (out.written + out.removed > 0) {
        settle();
    }
    return out;
}

int Overrides::applyCredits(const std::vector<std::pair<std::int64_t, std::vector<ReleaseCredit>>>& credits,
                            std::string_view source, std::string_view sourceId) {
    int changed = 0;
    {
        Transaction tx(db_);
        Statement exists = db_.prepare("SELECT 1 FROM tracks WHERE id = ?1");
        Statement drop = db_.prepare("DELETE FROM credit_overrides WHERE track_id = ?1");
        Statement put = db_.prepare(
            "INSERT INTO credit_overrides(track_id, position, role, name, instrument, source, source_id, updated_at) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)");
        const std::int64_t now = nowSeconds();
        for (const auto& [trackId, list] : credits) {
            exists.bind(1, trackId);
            const bool found = exists.step();
            exists.reset();
            if (!found) continue;
            drop.bind(1, trackId);
            drop.run();
            int position = 0;
            for (const ReleaseCredit& c : list) {
                const std::string name = trimText(c.name);
                if (name.empty()) continue;
                const std::string role = c.role == "conductor" || c.role == "ensemble" ? c.role : std::string("performer");
                put.bind(1, trackId).bind(2, position++).bind(3, role).bind(4, name).bind(5, trimText(c.instrument)).bind(6, source);
                sourceId.empty() ? put.bind(7, nullptr) : put.bind(7, sourceId);
                put.bind(8, now);
                put.run();
            }
            markDirty(db_, trackId);
            ++changed;
        }
        tx.commit();
    }
    if (changed > 0) {
        settle();
    }
    return changed;
}

int Overrides::revertField(std::int64_t trackId, std::string_view field) {
    int removed = 0;
    {
        Transaction tx(db_);
        Statement drop = db_.prepare("DELETE FROM tag_overrides WHERE track_id = ?1 AND field = ?2");
        drop.bind(1, trackId).bind(2, field);
        drop.run();
        removed = db_.changes();
        if (removed > 0) {
            markDirty(db_, trackId);
        }
        tx.commit();
    }
    if (removed > 0) {
        settle();
    }
    return removed;
}

int Overrides::revertTrack(std::int64_t trackId) {
    int removed = 0;
    {
        Transaction tx(db_);
        Statement drop = db_.prepare("DELETE FROM tag_overrides WHERE track_id = ?1");
        drop.bind(1, trackId);
        drop.run();
        removed = db_.changes();
        Statement dropCredits = db_.prepare("DELETE FROM credit_overrides WHERE track_id = ?1");
        dropCredits.bind(1, trackId);
        dropCredits.run();
        removed += db_.changes();
        if (removed > 0) {
            markDirty(db_, trackId);
        }
        tx.commit();
    }
    if (removed > 0) {
        settle();
    }
    return removed;
}

int Overrides::revertAlbum(std::int64_t albumId) {
    int removed = 0;
    {
        Transaction tx(db_);
        // Dirty first: once the overrides are gone, the tracks that had one can no longer be told apart.
        Statement dirty = db_.prepare(
            "UPDATE tracks SET resolved = 0, works_done = 0 WHERE album_id = ?1 AND (id IN (SELECT track_id FROM tag_overrides) "
            "OR id IN (SELECT track_id FROM credit_overrides))");
        dirty.bind(1, albumId);
        dirty.run();
        Statement drop = db_.prepare("DELETE FROM tag_overrides WHERE track_id IN (SELECT id FROM tracks WHERE album_id = ?1)");
        drop.bind(1, albumId);
        drop.run();
        removed = db_.changes();
        Statement dropCredits = db_.prepare("DELETE FROM credit_overrides WHERE track_id IN (SELECT id FROM tracks WHERE album_id = ?1)");
        dropCredits.bind(1, albumId);
        dropCredits.run();
        removed += db_.changes();
        tx.commit();
    }
    if (removed > 0) {
        settle();
    }
    return removed;
}

std::vector<FieldState> Overrides::fields(std::int64_t trackId) {
    std::vector<FieldState> out;
    for (const std::string& f : kFields) {
        const auto raw = fileValue(db_, trackId, f);
        if (!raw) {
            return {};
        }
        FieldState s;
        s.field = f;
        s.fileValue = *raw;
        s.value = *raw;
        Statement o = db_.prepare("SELECT value, source, COALESCE(source_id, '') FROM tag_overrides WHERE track_id = ?1 AND field = ?2");
        o.bind(1, trackId).bind(2, f);
        if (o.step()) {
            s.overridden = true;
            s.value = o.getText(0);
            s.source = o.getText(1);
            s.sourceId = o.getText(2);
        }
        out.push_back(std::move(s));
    }
    return out;
}

AlbumCorrections Overrides::album(std::int64_t albumId) {
    AlbumCorrections a;
    a.tracks = static_cast<int>(db_.scalarInt("SELECT COUNT(*) FROM tracks WHERE album_id = " + std::to_string(albumId)));
    Statement s = db_.prepare(
        "SELECT COUNT(DISTINCT o.track_id), COUNT(*) FROM tag_overrides o JOIN tracks t ON t.id = o.track_id "
        "WHERE t.album_id = ?1");
    s.bind(1, albumId);
    if (s.step()) {
        a.correctedTracks = static_cast<int>(s.getInt(0));
        a.corrections = static_cast<int>(s.getInt(1));
    }
    a.corrections += static_cast<int>(db_.scalarInt(
        "SELECT COUNT(DISTINCT o.track_id) FROM credit_overrides o JOIN tracks t ON t.id = o.track_id WHERE t.album_id = " +
        std::to_string(albumId)));
    Statement src = db_.prepare(
        "SELECT o.source, o.source_id FROM tag_overrides o JOIN tracks t ON t.id = o.track_id "
        "WHERE t.album_id = ?1 AND o.source_id IS NOT NULL AND o.source_id <> '' ORDER BY o.updated_at DESC LIMIT 1");
    src.bind(1, albumId);
    if (src.step()) {
        a.source = src.getText(0);
        a.sourceId = src.getText(1);
    }
    return a;
}

void Overrides::settle() {
    resolveEntities(db_);
    resolveWorks(db_);
    resolveArt(db_);
}

}  // namespace mp::core::library
