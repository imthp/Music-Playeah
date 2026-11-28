// The database schema and its migrations (SPEC §6). Compiled into Database::migrate().
//
// Rules for changing the schema later:
//  - Never edit a migration that has shipped. Add a new one at the end of kMigrations.
//  - Each migration runs in one transaction and ends by bumping PRAGMA user_version.
//  - Raw file tags live in `tracks`; corrections live in `tag_overrides` (D18). Everything that
//    shows, searches or scrobbles a tag reads the `v_tracks` view, never `tracks` directly.

#include <iterator>
#include <string>

#include "core/library/database.hpp"

namespace mp::core::library {

namespace {

// ---- v1 ---------------------------------------------------------------------------------

// Tags a user may override (D18). The name is both the `tag_overrides.field` value and the
// `tracks` column it replaces, so the view below can be generated instead of written 18 times.
constexpr const char* kOverridableText[] = {"title",    "artist",         "album_artist",   "album",
                                            "composer", "genre",          "work_tag",       "movement_name"};
constexpr const char* kOverridableInt[] = {"year", "disc_no", "track_no", "movement_no", "movement_total"};

// Columns the view passes through untouched.
constexpr const char* kPassThrough[] = {"id",          "path",       "mtime",        "size",         "artist_id",
                                        "composer_id", "work_id",    "album_id",     "duration_ms",  "codec",
                                        "sample_rate", "bit_depth",  "channels",     "bitrate",      "rg_track_gain",
                                        "rg_album_gain", "art_hash", "added_at",     "missing_since"};

std::string overrideOf(const std::string& f, bool integer) {
    const std::string pick = integer ? "CAST(o.value AS INTEGER)" : "o.value";
    return "(SELECT " + pick + " FROM tag_overrides o WHERE o.track_id = t.id AND o.field = '" + f + "')";
}

// `detected`: movement number/name fall back to what the work detector derived from the title
// (migration v2) when the file has no such tag. v_tags (detected = false) is what the detector itself
// reads, so its own earlier output never feeds back into it.
std::string effective(const char* field, bool integer, bool detected) {
    const std::string f = field;
    if (detected && f == "movement_no") {
        return "COALESCE(" + overrideOf(f, true) + ", NULLIF(t.movement_no, 0), t.det_movement_no) AS movement_no";
    }
    if (detected && f == "movement_name") {
        return "COALESCE(" + overrideOf(f, false) +
               ", NULLIF(t.movement_name, ''), NULLIF(t.det_movement_name, ''), '') AS movement_name";
    }
    return "COALESCE(" + overrideOf(f, integer) + ", t." + f + ") AS " + f;
}

// v_tracks: the *effective* tags. Override if present, else the file tag. `missing_since` is
// passed through; screens filter `WHERE missing_since IS NULL`.
std::string tracksView(const char* name, bool detected) {
    std::string sql = std::string("CREATE VIEW ") + name + " AS SELECT ";
    bool first = true;
    auto add = [&](const std::string& column) {
        sql += first ? "" : ", ";
        sql += column;
        first = false;
    };
    for (const char* c : kPassThrough) {
        add(std::string("t.") + c);
    }
    for (const char* c : kOverridableText) {
        add(effective(c, false, detected));
    }
    for (const char* c : kOverridableInt) {
        add(effective(c, true, detected));
    }
    sql += " FROM tracks t";
    return sql;
}

void migrateToV1(Database& db) {
    db.exec(R"sql(
CREATE TABLE folders (
  id        INTEGER PRIMARY KEY,
  path      TEXT NOT NULL UNIQUE,            -- UTF-8, '/' separators, no trailing slash
  added_at  INTEGER NOT NULL
);

-- Performers and composers alike; the role comes from the track column (SPEC §6).
CREATE TABLE artists (
  id         INTEGER PRIMARY KEY,
  name       TEXT NOT NULL,
  name_key   TEXT NOT NULL UNIQUE,           -- normalizeText(name)
  sort_name  TEXT NOT NULL,
  mbid       TEXT
);

CREATE TABLE albums (
  id               INTEGER PRIMARY KEY,
  title            TEXT NOT NULL,
  album_artist     TEXT NOT NULL,
  album_artist_id  INTEGER REFERENCES artists(id) ON DELETE SET NULL,
  year             INTEGER NOT NULL DEFAULT 0,
  art_hash         TEXT,
  sort_key         TEXT NOT NULL UNIQUE      -- normalized album_artist + 0x1F + normalized title
);

-- One row per work across the whole library (D24). Filled by milestone 3b.
CREATE TABLE works (
  id          INTEGER PRIMARY KEY,
  composer_id INTEGER REFERENCES artists(id) ON DELETE SET NULL,
  title       TEXT NOT NULL,
  catalog_no  TEXT,
  sort_key    TEXT NOT NULL,
  work_key    TEXT NOT NULL UNIQUE           -- normalized composer + 0x1F + (catalog_no, or title if none)
);

CREATE TABLE tracks (
  id              INTEGER PRIMARY KEY AUTOINCREMENT,   -- ids are never reused: plays/overrides point at them
  path            TEXT NOT NULL UNIQUE,
  mtime           INTEGER NOT NULL,          -- file_time_type ticks in microseconds (only compared, never shown)
  size            INTEGER NOT NULL,
  -- Raw file tags ("" / 0 when absent). Read them through v_tracks, not from here.
  title           TEXT NOT NULL DEFAULT '',
  artist          TEXT NOT NULL DEFAULT '',
  artist_id       INTEGER REFERENCES artists(id) ON DELETE SET NULL,
  album_artist    TEXT NOT NULL DEFAULT '',
  composer        TEXT NOT NULL DEFAULT '',
  composer_id     INTEGER REFERENCES artists(id) ON DELETE SET NULL,
  album           TEXT NOT NULL DEFAULT '',
  work_tag        TEXT NOT NULL DEFAULT '',  -- raw WORK tag; grouping into `works` is milestone 3b
  work_id         INTEGER REFERENCES works(id) ON DELETE SET NULL,
  movement_no     INTEGER NOT NULL DEFAULT 0,
  movement_total  INTEGER NOT NULL DEFAULT 0,
  movement_name   TEXT NOT NULL DEFAULT '',
  disc_no         INTEGER NOT NULL DEFAULT 0,
  track_no        INTEGER NOT NULL DEFAULT 0,
  year            INTEGER NOT NULL DEFAULT 0,
  genre           TEXT NOT NULL DEFAULT '',
  -- Audio properties
  duration_ms     INTEGER NOT NULL DEFAULT 0,
  codec           TEXT NOT NULL DEFAULT '',  -- "FLAC", "MP3", "AAC", "ALAC", "WAV", "AIFF", "DSD", "Opus", "Vorbis"
  sample_rate     INTEGER NOT NULL DEFAULT 0,
  bit_depth       INTEGER NOT NULL DEFAULT 0,
  channels        INTEGER NOT NULL DEFAULT 0,
  bitrate         INTEGER NOT NULL DEFAULT 0,   -- kbps
  rg_track_gain   REAL,                      -- dB, NULL if the file has none
  rg_album_gain   REAL,
  -- Library bookkeeping
  album_id        INTEGER REFERENCES albums(id) ON DELETE SET NULL,
  art_hash        TEXT,
  added_at        INTEGER NOT NULL,          -- Unix seconds
  missing_since   INTEGER,                   -- Unix seconds; NULL while the file exists (never deleted: history survives)
  resolved        INTEGER NOT NULL DEFAULT 0,-- 0 = artist/album ids still to be derived from the tags
  match_key       TEXT NOT NULL DEFAULT ''   -- album + disc + track, to re-find a file that moved (SPEC §7)
);
CREATE INDEX idx_tracks_album_id    ON tracks(album_id);
CREATE INDEX idx_tracks_artist_id   ON tracks(artist_id);
CREATE INDEX idx_tracks_composer_id ON tracks(composer_id);
CREATE INDEX idx_tracks_work_id     ON tracks(work_id);
CREATE INDEX idx_tracks_match_key   ON tracks(match_key) WHERE match_key <> '';
CREATE INDEX idx_tracks_missing     ON tracks(missing_since) WHERE missing_since IS NOT NULL;
CREATE INDEX idx_tracks_unresolved  ON tracks(resolved) WHERE resolved = 0;
CREATE INDEX idx_albums_artist_id   ON albums(album_artist_id);
CREATE INDEX idx_works_composer_id  ON works(composer_id);

-- Who played what (instrument/role), from file tags now, MusicBrainz later (D27).
CREATE TABLE credits (
  track_id    INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
  artist_id   INTEGER NOT NULL REFERENCES artists(id) ON DELETE CASCADE,
  role        TEXT NOT NULL,                 -- performer / conductor / ensemble / ...
  instrument  TEXT,
  source      TEXT NOT NULL DEFAULT 'file'   -- file / musicbrainz / user
);
CREATE INDEX idx_credits_track  ON credits(track_id);
CREATE INDEX idx_credits_artist ON credits(artist_id);

CREATE TABLE album_tags (
  album_id  INTEGER NOT NULL REFERENCES albums(id) ON DELETE CASCADE,
  tag       TEXT NOT NULL,
  kind      TEXT NOT NULL,                   -- instrument / user
  source    TEXT NOT NULL DEFAULT 'user',    -- file / musicbrainz / user
  PRIMARY KEY (album_id, tag, kind)
);

-- Online artist/composer info cache (SPEC §8c, milestone 9).
CREATE TABLE artist_info (
  artist_id   INTEGER PRIMARY KEY REFERENCES artists(id) ON DELETE CASCADE,
  summary     TEXT,
  born        TEXT,
  died        TEXT,
  image_hash  TEXT,
  source_url  TEXT,
  license     TEXT,
  fetched_at  INTEGER
);

-- Covers and artist photos the user chose (D25). Files stay untouched.
CREATE TABLE image_overrides (
  kind        TEXT NOT NULL,                 -- album / artist
  ref_id      INTEGER NOT NULL,
  image_hash  TEXT NOT NULL,
  source      TEXT NOT NULL,                 -- file / url / coverartarchive
  updated_at  INTEGER NOT NULL,
  PRIMARY KEY (kind, ref_id)
);

-- Corrections that win over the file tags (D18). `field` is a tracks column name.
CREATE TABLE tag_overrides (
  track_id    INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
  field       TEXT NOT NULL,
  value       TEXT NOT NULL,
  source      TEXT NOT NULL,                 -- manual / musicbrainz / discogs
  source_id   TEXT,                          -- release id, so a fix can be refreshed
  updated_at  INTEGER NOT NULL,
  PRIMARY KEY (track_id, field)
);

CREATE TABLE plays (
  id          INTEGER PRIMARY KEY,
  track_id    INTEGER NOT NULL REFERENCES tracks(id),
  started_at  INTEGER NOT NULL,
  played_ms   INTEGER NOT NULL,
  completed   INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX idx_plays_track   ON plays(track_id);
CREATE INDEX idx_plays_started ON plays(started_at);

CREATE TABLE scrobble_queue (
  id           INTEGER PRIMARY KEY,
  artist       TEXT NOT NULL,
  track        TEXT NOT NULL,
  album        TEXT,
  started_at   INTEGER NOT NULL,
  duration_s   INTEGER,
  attempts     INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE playlists (
  id          INTEGER PRIMARY KEY,
  name        TEXT NOT NULL,
  created_at  INTEGER NOT NULL
);
CREATE TABLE playlist_items (
  playlist_id INTEGER NOT NULL REFERENCES playlists(id) ON DELETE CASCADE,
  position    INTEGER NOT NULL,
  track_id    INTEGER NOT NULL REFERENCES tracks(id),
  PRIMARY KEY (playlist_id, position)
);

CREATE TABLE lastfm_cache (
  method      TEXT NOT NULL,
  key         TEXT NOT NULL,
  json        TEXT NOT NULL,
  fetched_at  INTEGER NOT NULL,              -- 7-day TTL (SPEC §8)
  PRIMARY KEY (method, key)
);

-- 2,048 bins x (peak, RMS), 8 bits each; made when a track first plays (D15).
CREATE TABLE waveforms (
  track_id  INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
  bins      BLOB NOT NULL,
  made_at   INTEGER NOT NULL
);
)sql");
    db.exec(tracksView("v_tracks", false));
}

// ---- v2 (milestone 3b) -------------------------------------------------------------------

void migrateToV2(Database& db) {
    db.exec(R"sql(
ALTER TABLE tracks ADD COLUMN works_done INTEGER NOT NULL DEFAULT 0;      -- 0 = work detection still to run
ALTER TABLE tracks ADD COLUMN credits_raw TEXT NOT NULL DEFAULT '';       -- "role<TAB>name<TAB>instrument" lines from the file
ALTER TABLE tracks ADD COLUMN det_movement_no INTEGER NOT NULL DEFAULT 0; -- derived by the work detector, not a file tag
ALTER TABLE tracks ADD COLUMN det_movement_name TEXT NOT NULL DEFAULT '';
CREATE INDEX idx_tracks_works_pending ON tracks(works_done) WHERE works_done = 0;

ALTER TABLE albums ADD COLUMN art_source TEXT;                            -- "file:<path>" or "embedded:<track path>"; NULL = no art found
ALTER TABLE albums ADD COLUMN art_checked INTEGER NOT NULL DEFAULT 0;     -- 0 = art lookup still to run
CREATE INDEX idx_albums_art_hash ON albums(art_hash);

-- Existing rows have no credits yet and are read again on the next scan (one time).
UPDATE tracks SET mtime = -1;
)sql");
    db.exec("DROP VIEW v_tracks");
    db.exec(tracksView("v_tracks", true));
    db.exec(tracksView("v_tags", false));
}

// ---- v3 (work identity, D36) --------------------------------------------------------------

void migrateToV3(Database& db) {
    db.exec(R"sql(
CREATE TABLE meta (
  key    TEXT PRIMARY KEY,
  value  TEXT NOT NULL
);
-- Work keys changed meaning (form + number instead of the title text): every track is grouped again on the
-- next scan. The old work rows are replaced by it; nothing outside `works` and tracks.work_id depends on them yet.
UPDATE tracks SET works_done = 0;
)sql");
}

// v4 (M3b, D39): a catalog number decides the work. New work keys, so every work is detected again.
// number_key: the form + number identity ("f:suite#2") of a work that has a catalog number, so recordings
// titled only "Lute Suite No. 2" can join it. titles: every title the work was seen under; family_*: the
// family those titles vote for (D38).
void migrateToV4(Database& db) {
    db.exec(R"sql(
ALTER TABLE works ADD COLUMN number_key TEXT NOT NULL DEFAULT '';
ALTER TABLE works ADD COLUMN titles     TEXT NOT NULL DEFAULT '';
-- The Works view's family (D38), worked out at scan time from all titles so browsing runs no regex.
ALTER TABLE works ADD COLUMN family_key   TEXT NOT NULL DEFAULT '';
ALTER TABLE works ADD COLUMN family_label TEXT NOT NULL DEFAULT '';
CREATE INDEX idx_works_number_key ON works(number_key);
UPDATE tracks SET works_done = 0;
)sql");
}

// v5 (M3b, D40): works built under v3 keys could survive v4 (a recording without a catalog number found its old
// row by key, with that row's stale catalog number), and number_key became a list. Start the works over.
void migrateToV5(Database& db) {
    db.exec(R"sql(
UPDATE tracks SET work_id = NULL, works_done = 0;
DELETE FROM works;
)sql");
}

// v6 (M4a, D46): the larger of embedded picture and cover file now wins. Every album's art is looked at again
// on the next scan (new hashes make new thumbnails; old thumbnail files are simply no longer used).
void migrateToV6(Database& db) { db.exec("UPDATE albums SET art_checked = 0;"); }

// v7 (M4b, D42, D48): likes of every kind in one table (SPEC §8b3). Player-only, never written to files.
// ref_id is a tracks / albums / artists / works id depending on kind; no foreign keys, because one table cannot
// point at four: a scan prunes the likes of rows that no longer exist (core/library/likes.*).
void migrateToV7(Database& db) {
    db.exec(R"sql(
CREATE TABLE likes (
  kind      TEXT NOT NULL CHECK (kind IN ('track', 'album', 'artist', 'composer', 'work')),
  ref_id    INTEGER NOT NULL,
  liked_at  INTEGER NOT NULL,                -- Unix seconds
  PRIMARY KEY (kind, ref_id)
) WITHOUT ROWID;
CREATE INDEX idx_likes_time ON likes(liked_at DESC);
)sql");
}

// v8 (M5, D56): playlists. The two tables from v1 were never used. playlist_items gets its own id so the same track can
// be in a playlist twice and a row can be removed or moved by id; `position` is 0..n-1 without gaps (rewritten after each
// change, playlists are short). The track rows are never deleted (D28), so an item whose file is missing stays in the
// playlist and plays again when the drive is back.
void migrateToV8(Database& db) {
    db.exec(R"sql(
DROP TABLE playlist_items;
CREATE TABLE playlist_items (
  id           INTEGER PRIMARY KEY,
  playlist_id  INTEGER NOT NULL REFERENCES playlists(id) ON DELETE CASCADE,
  position     INTEGER NOT NULL,
  track_id     INTEGER NOT NULL REFERENCES tracks(id)
);
CREATE INDEX idx_playlist_items_list  ON playlist_items(playlist_id, position);
CREATE INDEX idx_playlist_items_track ON playlist_items(track_id);
ALTER TABLE playlists ADD COLUMN updated_at INTEGER NOT NULL DEFAULT 0;
)sql");
}

// v9 (M7a, D71): answers of online services (MusicBrainz, later Discogs and Cover Art Archive), kept so a search the
// user repeats, or a release they apply twice, costs no request (SPEC §7: both services rate-limit). `service` + `key`
// (the request, normalized) identify an answer; the body is stored as received. Old rows are simply ignored after their
// time to live, and are removed by OnlineCache::prune().
void migrateToV9(Database& db) {
    db.exec(R"sql(
CREATE TABLE online_cache (
  service     TEXT NOT NULL,                 -- musicbrainz / coverartarchive / discogs
  key         TEXT NOT NULL,
  body        TEXT NOT NULL,
  fetched_at  INTEGER NOT NULL,              -- Unix seconds
  PRIMARY KEY (service, key)
) WITHOUT ROWID;
)sql");
}

// v10 (M7b, D77–D82): the rest of the metadata fixes.
//  - credit_overrides: performers and instruments from MusicBrainz / Discogs, turned into `credits` rows by the entity
//    pass like the file's own credits (credits_raw). Files untouched (D18).
//  - artist_splits: what one artist text means as people ("Lorn, Dolor" -> Lorn + Dolor, or "keep whole"), the user's
//    or MusicBrainz's word over the automatic rules. album_artists: the album artist parts (track artist parts are
//    `credits` rows with role 'artist', source 'split'). Both rebuilt by the entity pass.
//  - work_aliases / work_assignments: works merged or split by hand, applied after every detection. work_mb: which
//    MusicBrainz work a library work is, and the collection ("The Four Seasons") it belongs to.
void migrateToV10(Database& db) {
    db.exec(R"sql(
CREATE TABLE credit_overrides (
  track_id    INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
  position    INTEGER NOT NULL,
  role        TEXT NOT NULL,                 -- performer / conductor / ensemble
  name        TEXT NOT NULL,
  instrument  TEXT NOT NULL DEFAULT '',
  source      TEXT NOT NULL,                 -- musicbrainz / discogs / manual
  source_id   TEXT,
  updated_at  INTEGER NOT NULL,
  PRIMARY KEY (track_id, position)
) WITHOUT ROWID;

CREATE TABLE artist_splits (
  name_key    TEXT PRIMARY KEY,              -- normalizeText of the artist text as tagged
  name        TEXT NOT NULL,
  parts       TEXT NOT NULL,                 -- newline-separated; one line = keep the text whole
  source      TEXT NOT NULL,                 -- manual / musicbrainz
  updated_at  INTEGER NOT NULL
) WITHOUT ROWID;

CREATE TABLE album_artists (
  album_id    INTEGER NOT NULL REFERENCES albums(id) ON DELETE CASCADE,
  artist_id   INTEGER NOT NULL REFERENCES artists(id) ON DELETE CASCADE,
  position    INTEGER NOT NULL,
  PRIMARY KEY (album_id, artist_id)
) WITHOUT ROWID;
CREATE INDEX idx_album_artists_artist ON album_artists(artist_id);
CREATE INDEX idx_credits_role ON credits(role, artist_id);

CREATE TABLE work_aliases (
  from_key    TEXT PRIMARY KEY,              -- works.work_key of the work merged away
  to_key      TEXT NOT NULL,                 -- the work it became part of
  from_title  TEXT NOT NULL,
  to_title    TEXT NOT NULL,
  created_at  INTEGER NOT NULL
) WITHOUT ROWID;

CREATE TABLE work_assignments (
  track_id    INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
  work_key    TEXT NOT NULL,                 -- '' = in no work
  title       TEXT NOT NULL,
  created_at  INTEGER NOT NULL
);

CREATE TABLE work_mb (
  work_key          TEXT PRIMARY KEY,
  mbid              TEXT NOT NULL,           -- the MusicBrainz work this library work is ('' = looked for, not found)
  title             TEXT NOT NULL DEFAULT '',
  collection_mbid   TEXT NOT NULL DEFAULT '',-- '' = part of no set (or not known yet, see checked_at)
  collection_title  TEXT NOT NULL DEFAULT '',
  source            TEXT NOT NULL,           -- release (the album was matched) / search (found by title)
  checked_at        INTEGER NOT NULL         -- 0 = the collection is still to be asked for
) WITHOUT ROWID;
)sql");
}

// v11 (D85): the file's own lists of artist names (Picard's ARTISTS / ALBUMARTISTS), the best split of an artist text
// short of the user's or MusicBrainz's. Files are read again once to fill them; the artist links are rebuilt (they
// also leave out a composer named in the artist tag now).
void migrateToV11(Database& db) {
    db.exec(R"sql(
ALTER TABLE tracks ADD COLUMN artists_raw TEXT NOT NULL DEFAULT '';        -- ARTISTS values, one per line
ALTER TABLE tracks ADD COLUMN album_artists_raw TEXT NOT NULL DEFAULT '';  -- ALBUMARTISTS values, one per line
UPDATE tracks SET mtime = -1;
DELETE FROM meta WHERE key = 'artist_links';
)sql");
}

// v12 (M8a): what the scrobble queue needs beyond artist and title: the album artist and the track number, which Last.fm
// uses to tell releases apart. The table exists (empty) since v1.
void migrateToV12(Database& db) {
    db.exec(R"sql(
ALTER TABLE scrobble_queue ADD COLUMN album_artist TEXT NOT NULL DEFAULT '';
ALTER TABLE scrobble_queue ADD COLUMN track_no     INTEGER NOT NULL DEFAULT 0;
CREATE INDEX idx_scrobble_queue_started ON scrobble_queue(started_at);
)sql");
}


// v13 (M8b, D69, D89): listening that did not happen in this app, read back from Last.fm.
//  - `plays.source`: 'app' (logged here) or 'lastfm' (a scrobble matched to a library track). One Last.fm play of a
//    track at a given second exists once (the partial unique index), so reading the same scrobbles twice is harmless.
//  - `external_plays`: scrobbles that match no library track. The *_key columns are the matching keys (core/lastfm/
//    history_import), kept so a later scan can move a play over to `plays` once its album is in the library.
//  - `lastfm_import`: where the import is up to, per Last.fm user.
void migrateToV13(Database& db) {
    db.exec(R"sql(
ALTER TABLE plays ADD COLUMN source TEXT NOT NULL DEFAULT 'app';
CREATE UNIQUE INDEX idx_plays_lastfm ON plays(track_id, started_at) WHERE source = 'lastfm';

CREATE TABLE external_plays (
  id           INTEGER PRIMARY KEY,
  artist       TEXT NOT NULL,
  title        TEXT NOT NULL,
  album        TEXT NOT NULL DEFAULT '',
  artist_key   TEXT NOT NULL,
  title_key    TEXT NOT NULL,
  album_key    TEXT NOT NULL DEFAULT '',
  artist_mbid  TEXT NOT NULL DEFAULT '',
  album_mbid   TEXT NOT NULL DEFAULT '',
  track_mbid   TEXT NOT NULL DEFAULT '',
  played_at    INTEGER NOT NULL,
  duration_s   INTEGER,                       -- NULL = unknown (the stats assume 3.5 minutes)
  image_url    TEXT NOT NULL DEFAULT '',
  uid          TEXT                           -- for sync (D70); unused until then
);
CREATE UNIQUE INDEX idx_external_once   ON external_plays(played_at, artist_key, title_key);
CREATE INDEX        idx_external_artist ON external_plays(artist_key);

CREATE TABLE lastfm_import (
  username    TEXT PRIMARY KEY,               -- as typed, compared without case
  newest_ts   INTEGER NOT NULL DEFAULT 0,     -- newest scrobble read so far
  cursor_to   INTEGER NOT NULL DEFAULT 0,     -- an unfinished full import continues below this time
  complete    INTEGER NOT NULL DEFAULT 0,     -- 1 = the whole history was read once
  last_run    INTEGER NOT NULL DEFAULT 0      -- the counts are not kept here: they are counted from plays / external_plays
);
)sql");
}

// Milestone 9 (D92-D96). `artist_info` grows what the online sources give (places, tags, which source, the photo's URL, whether
// the user took the photo away); `love_outbox` holds likes / unlikes waiting to be sent to Last.fm as loved tracks.
void migrateToV14(Database& db) {
    db.exec(R"sql(
ALTER TABLE artist_info ADD COLUMN born_place TEXT;
ALTER TABLE artist_info ADD COLUMN died_place TEXT;
ALTER TABLE artist_info ADD COLUMN tags TEXT;
ALTER TABLE artist_info ADD COLUMN source TEXT;
ALTER TABLE artist_info ADD COLUMN mbid TEXT;
ALTER TABLE artist_info ADD COLUMN photo_url TEXT;
ALTER TABLE artist_info ADD COLUMN photo_declined INTEGER NOT NULL DEFAULT 0;
ALTER TABLE artist_info ADD COLUMN is_group INTEGER NOT NULL DEFAULT 0;

CREATE TABLE love_outbox (
  id          INTEGER PRIMARY KEY,
  artist      TEXT NOT NULL,
  track       TEXT NOT NULL,
  love        INTEGER NOT NULL,              -- 1 = track.love, 0 = track.unlove
  created_at  INTEGER NOT NULL,
  attempts    INTEGER NOT NULL DEFAULT 0
);
)sql");
}

struct Migration {
    int version;
    void (*apply)(Database&);
};

constexpr Migration kMigrations[] = {
    {1, migrateToV1},
    {2, migrateToV2},
    {3, migrateToV3},
    {4, migrateToV4},
    {5, migrateToV5},
    {6, migrateToV6},
    {7, migrateToV7},
    {8, migrateToV8},
    {9, migrateToV9},
    {10, migrateToV10},
    {11, migrateToV11},
    {12, migrateToV12},
    {13, migrateToV13},
    {14, migrateToV14},
};

}  // namespace

int Database::latestVersion() { return kMigrations[std::size(kMigrations) - 1].version; }

void Database::migrate() {
    const int current = userVersion();
    if (current > latestVersion()) {
        throw DatabaseError("The library database (version " + std::to_string(current) +
                            ") was written by a newer version of the app (this one knows up to " +
                            std::to_string(latestVersion()) + ").");
    }
    for (const Migration& m : kMigrations) {
        if (m.version <= current) {
            continue;
        }
        Transaction tx(*this);
        m.apply(*this);
        exec("PRAGMA user_version = " + std::to_string(m.version));
        tx.commit();
    }
}

}  // namespace mp::core::library
