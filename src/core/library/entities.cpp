#include "core/library/entities.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/library/artist_split.hpp"
#include "core/library/likes.hpp"
#include "core/library/tag_reader.hpp"
#include "core/text.hpp"

namespace mp::core::library {

namespace {

constexpr const char* kVariousArtists = "Various Artists";
constexpr char kKeySeparator = '\x1F';

struct Row {
    std::int64_t id = 0;
    std::string dir;  // folder of the file, for compilation detection
    std::string artist;
    std::string albumArtist;
    std::string composer;
    std::string album;
    std::string creditsRaw;
    int year = 0;
    std::int64_t oldAlbumId = 0;  // 0 = none; where the track was grouped before this pass
};

std::string parentDir(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// Moves what the user attached to album `from` onto album `to` (which keeps its own where both have the same).
void carryAlbumData(Database& db, std::int64_t from, std::int64_t to) {
    const std::string f = std::to_string(from);
    const std::string t = std::to_string(to);
    db.exec("UPDATE OR IGNORE likes SET ref_id = " + t + " WHERE kind = 'album' AND ref_id = " + f);
    db.exec("UPDATE OR IGNORE image_overrides SET ref_id = " + t + " WHERE kind = 'album' AND ref_id = " + f);
    // Instrument chips from the files are recomputed from the credits below; everything else is the user's or MusicBrainz's.
    db.exec("UPDATE OR IGNORE album_tags SET album_id = " + t + " WHERE album_id = " + f +
            " AND NOT (kind = 'instrument' AND source IN ('file', 'musicbrainz', 'discogs'))");
}

}  // namespace

ResolveStats resolveEntities(Database& db) {
    ResolveStats stats;
    Transaction tx(db);

    // Everything below reads the *effective* tags (v_tags: the user's corrections win over the file, D18/D31), so a
    // corrected album title or artist regroups the track. v_tags has no detected movements, which are not needed here.
    //
    // A track without an album artist is grouped with the others of its album name. If one of them
    // changed, all of them must be looked at again (a new track by another artist turns the album
    // into a compilation).
    if (db.scalarInt("SELECT EXISTS(SELECT 1 FROM tracks WHERE resolved = 0)") != 0) {
        db.exec(
            "UPDATE tracks SET resolved = 0 WHERE resolved = 1 AND id IN ("
            "SELECT id FROM v_tags WHERE album_artist = '' AND album <> '' AND album IN ("
            "SELECT g.album FROM v_tags g JOIN tracks u ON u.id = g.id "
            "WHERE u.resolved = 0 AND g.album_artist = '' AND g.album <> ''))");
    }

    std::vector<Row> rows;
    {
        Statement s = db.prepare(
            "SELECT t.id, t.path, v.artist, v.album_artist, v.composer, v.album, v.year, t.credits_raw, t.album_id "
            "FROM tracks t JOIN v_tags v ON v.id = t.id WHERE t.resolved = 0");
        while (s.step()) {
            Row r;
            r.id = s.getInt(0);
            r.dir = parentDir(s.getText(1));
            r.artist = s.getText(2);
            r.albumArtist = s.getText(3);
            r.composer = s.getText(4);
            r.album = s.getText(5);
            r.year = static_cast<int>(s.getInt(6));
            r.creditsRaw = s.getText(7);
            r.oldAlbumId = s.isNull(8) ? 0 : s.getInt(8);
            rows.push_back(std::move(r));
        }
    }

    // Compilation detection: (folder, album) groups without any album artist and with >1 distinct artist.
    std::map<std::pair<std::string, std::string>, std::set<std::string>> artistsOfGroup;
    for (const Row& r : rows) {
        if (r.albumArtist.empty() && !r.album.empty()) {
            artistsOfGroup[{r.dir, normalizeText(r.album)}].insert(normalizeText(r.artist));
        }
    }

    std::unordered_map<std::string, std::int64_t> artistIds;
    std::unordered_map<std::string, std::int64_t> albumIds;
    std::set<std::int64_t> touchedAlbums;
    // Old album -> the albums its tracks went to in this pass, to carry the user's data along (below).
    std::map<std::int64_t, std::set<std::int64_t>> movedTo;

    Statement findArtist = db.prepare("SELECT id FROM artists WHERE name_key = ?1");
    Statement insertArtist = db.prepare("INSERT INTO artists(name, name_key, sort_name) VALUES (?1, ?2, ?3)");
    auto artistId = [&](const std::string& name) -> std::optional<std::int64_t> {
        const std::string key = normalizeText(name);
        if (key.empty()) {
            return std::nullopt;
        }
        if (const auto it = artistIds.find(key); it != artistIds.end()) {
            return it->second;
        }
        findArtist.bind(1, key);
        std::int64_t id = 0;
        if (findArtist.step()) {
            id = findArtist.getInt(0);
        }
        findArtist.reset();
        if (id == 0) {
            insertArtist.bind(1, trimText(name)).bind(2, key).bind(3, sortName(name));
            insertArtist.run();
            id = db.lastInsertRowId();
            ++stats.artistsCreated;
        }
        artistIds.emplace(key, id);
        return id;
    };

    Statement findAlbum = db.prepare("SELECT id FROM albums WHERE sort_key = ?1");
    Statement insertAlbum = db.prepare(
        "INSERT INTO albums(title, album_artist, album_artist_id, year, sort_key) VALUES (?1, ?2, ?3, ?4, ?5)");
    auto albumId = [&](const std::string& albumArtist, const std::string& title, int year) -> std::int64_t {
        const std::string key = normalizeText(albumArtist) + kKeySeparator + normalizeText(title);
        if (const auto it = albumIds.find(key); it != albumIds.end()) {
            return it->second;
        }
        findAlbum.bind(1, key);
        std::int64_t id = 0;
        if (findAlbum.step()) {
            id = findAlbum.getInt(0);
        }
        findAlbum.reset();
        if (id == 0) {
            const std::optional<std::int64_t> artist = artistId(albumArtist);
            insertAlbum.bind(1, trimText(title)).bind(2, trimText(albumArtist));
            if (artist) {
                insertAlbum.bind(3, *artist);
            } else {
                insertAlbum.bind(3, nullptr);
            }
            insertAlbum.bind(4, year).bind(5, key);
            insertAlbum.run();
            id = db.lastInsertRowId();
            ++stats.albumsCreated;
        }
        albumIds.emplace(key, id);
        return id;
    };

    Statement update = db.prepare(
        "UPDATE tracks SET artist_id = ?1, composer_id = ?2, album_id = ?3, resolved = 1 WHERE id = ?4");
    // The file's credits and those an online source added (credit_overrides, M7b) are made again; split links
    // (source 'split') are rebuilt for the whole library below.
    Statement clearCredits = db.prepare("DELETE FROM credits WHERE track_id = ?1 AND source IN ('file', 'musicbrainz', 'discogs', 'manual')");
    Statement insertCredit =
        db.prepare("INSERT INTO credits(track_id, artist_id, role, instrument, source) VALUES (?1, ?2, ?3, ?4, ?5)");
    Statement onlineCredits = db.prepare(
        "SELECT role, name, instrument, source FROM credit_overrides WHERE track_id = ?1 ORDER BY position");
    for (const Row& r : rows) {
        const std::optional<std::int64_t> artist = artistId(r.artist);
        const std::optional<std::int64_t> composer = artistId(r.composer);

        std::optional<std::int64_t> album;
        if (!r.album.empty()) {
            std::string albumArtist = r.albumArtist;
            if (albumArtist.empty()) {
                const auto& artists = artistsOfGroup[{r.dir, normalizeText(r.album)}];
                albumArtist = artists.size() > 1 ? kVariousArtists : r.artist;
            }
            album = albumId(albumArtist, r.album, r.year);
            touchedAlbums.insert(*album);
        }
        if (r.oldAlbumId != 0 && (!album || *album != r.oldAlbumId)) {
            movedTo[r.oldAlbumId].insert(album ? *album : 0);
        }

        artist ? update.bind(1, *artist) : update.bind(1, nullptr);
        composer ? update.bind(2, *composer) : update.bind(2, nullptr);
        album ? update.bind(3, *album) : update.bind(3, nullptr);
        update.bind(4, r.id);
        update.run();
        ++stats.tracks;

        // Credits written in the file (D27): replace this track's file credits with what the tags say now.
        clearCredits.bind(1, r.id);
        clearCredits.run();
        for (const Credit& c : parseCredits(r.creditsRaw)) {
            if (const std::optional<std::int64_t> who = artistId(c.name)) {
                insertCredit.bind(1, r.id).bind(2, *who).bind(3, c.role);
                c.instrument.empty() ? insertCredit.bind(4, nullptr) : insertCredit.bind(4, c.instrument);
                insertCredit.bind(5, "file");
                insertCredit.run();
            }
        }
        onlineCredits.bind(1, r.id);
        while (onlineCredits.step()) {
            const std::string role = onlineCredits.getText(0);
            const std::string instrument = onlineCredits.getText(2);
            const std::string source = onlineCredits.getText(3);
            if (const std::optional<std::int64_t> who = artistId(onlineCredits.getText(1))) {
                insertCredit.bind(1, r.id).bind(2, *who).bind(3, role);
                instrument.empty() ? insertCredit.bind(4, nullptr) : insertCredit.bind(4, instrument);
                insertCredit.bind(5, source);
                insertCredit.run();
            }
        }
        onlineCredits.reset();
    }

    // An album's year is its earliest year among its tracks.
    Statement updateYear = db.prepare(
        "UPDATE albums SET year = COALESCE((SELECT MIN(year) FROM v_tags WHERE album_id = albums.id AND year > 0), 0) "
        "WHERE id = ?1");
    Statement artAgain = db.prepare("UPDATE albums SET art_checked = 0 WHERE id = ?1");
    for (const std::int64_t id : touchedAlbums) {
        updateYear.bind(1, id);
        updateYear.run();
        artAgain.bind(1, id);  // a changed album may have a new cover
        artAgain.run();
    }

    // Instrument chips of an album come from its tracks' credits (SPEC §8b2). Recomputed for all albums:
    // one statement, and it also fixes the album a retagged track left. User tags (source 'user') stay.
    if (stats.tracks > 0) {
        db.exec("DELETE FROM album_tags WHERE kind = 'instrument' AND source IN ('file', 'musicbrainz', 'discogs')");
        // File credits first, so an instrument both name is marked as the file's.
        db.exec(
            "INSERT OR IGNORE INTO album_tags(album_id, tag, kind, source) "
            "SELECT DISTINCT t.album_id, c.instrument, 'instrument', 'file' FROM credits c "
            "JOIN tracks t ON t.id = c.track_id "
            "WHERE c.instrument IS NOT NULL AND c.instrument <> '' AND c.source = 'file' AND t.album_id IS NOT NULL");
        db.exec(
            "INSERT OR IGNORE INTO album_tags(album_id, tag, kind, source) "
            "SELECT DISTINCT t.album_id, c.instrument, 'instrument', c.source FROM credits c "
            "JOIN tracks t ON t.id = c.track_id "
            "WHERE c.instrument IS NOT NULL AND c.instrument <> '' AND c.source IN ('musicbrainz', 'discogs') "
            "AND t.album_id IS NOT NULL");
    }

    // An album whose tracks all moved to one other album (its title or artist was corrected, in the files or by the
    // user) keeps what the user attached to it: the heart, the chosen cover and the tags. Without this a rename would
    // look like a new album and the old one's data would be deleted with it. A partial move carries nothing: the
    // album is still there and keeps its own data.
    for (const auto& [from, targets] : movedTo) {
        if (targets.size() != 1 || *targets.begin() == 0) {
            continue;
        }
        const std::int64_t to = *targets.begin();
        if (db.scalarInt("SELECT EXISTS(SELECT 1 FROM tracks WHERE album_id = " + std::to_string(from) + ")") != 0) {
            continue;
        }
        carryAlbumData(db, from, to);
    }

    // Several artists in one tag (D79): links from the parts to the tracks and albums, for the whole library (a new
    // artist elsewhere can make "A, B" splittable). Also once after the upgrade that brought them.
    if (stats.tracks > 0 || db.scalarInt("SELECT EXISTS(SELECT 1 FROM meta WHERE key = 'artist_links')") == 0) {
        db.exec("DELETE FROM albums WHERE NOT EXISTS (SELECT 1 FROM tracks WHERE album_id = albums.id)");
        rebuildArtistLinks(db);
    }

    // Retagged files leave empty albums and unused artists behind. Albums/artists the user added
    // data to (tags, photos, bios, credits, works) are kept.
    db.exec(
        "DELETE FROM albums WHERE NOT EXISTS (SELECT 1 FROM tracks WHERE album_id = albums.id)");
    db.exec(
        "DELETE FROM artists WHERE "
        "NOT EXISTS (SELECT 1 FROM tracks WHERE artist_id = artists.id) AND "
        "NOT EXISTS (SELECT 1 FROM tracks WHERE composer_id = artists.id) AND "
        "NOT EXISTS (SELECT 1 FROM albums WHERE album_artist_id = artists.id) AND "
        "NOT EXISTS (SELECT 1 FROM album_artists WHERE artist_id = artists.id) AND "
        "NOT EXISTS (SELECT 1 FROM credits WHERE artist_id = artists.id) AND "
        "NOT EXISTS (SELECT 1 FROM works WHERE composer_id = artists.id) AND "
        "NOT EXISTS (SELECT 1 FROM artist_info WHERE artist_id = artists.id) AND "
        "NOT EXISTS (SELECT 1 FROM image_overrides WHERE kind = 'artist' AND ref_id = artists.id)");
    pruneLikes(db);  // ids of deleted albums and artists can be reused: a heart must not move to another item (D48)

    tx.commit();
    return stats;
}

}  // namespace mp::core::library
