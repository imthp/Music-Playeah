// Metadata corrections (milestone 7a): overrides win over file tags, albums regroup, user data follows a renamed album.
#include <catch2/catch_test_macros.hpp>

#include "core/library/library.hpp"
#include "core/library/likes.hpp"
#include "core/library/online_cache.hpp"
#include "core/library/overrides.hpp"
#include "core/library/scanner.hpp"
#include "library_fixtures.hpp"

using namespace mp::core::library;
using namespace mp::test;

namespace {

struct Env {
    TempDir dir;
    fs::path music = dir.path() / "music";
    Library lib;
    Scanner scanner;
    Overrides overrides;

    Env() : lib(dir.path() / "app" / "library.db"), scanner(lib.dbFile()), overrides(lib.db()) {
        fs::create_directories(music);
        REQUIRE(lib.addFolder(music).ok);
    }

    ScanSummary scan() { return scanAndWait(scanner); }
    std::int64_t one(const std::string& sql) { return lib.db().scalarInt(sql); }
    std::string text(const std::string& sql) {
        Statement s = lib.db().prepare(sql);
        return s.step() ? s.getText(0) : std::string();
    }
    std::int64_t trackId(const std::string& title) { return one("SELECT id FROM tracks WHERE title = '" + title + "'"); }

    // An album of `n` tracks "T1".."Tn" by one artist.
    void album(const std::string& name, const std::string& artist, int n, const std::string& year = "2001") {
        for (int i = 1; i <= n; ++i) {
            TagSpec t;
            t.title = "T" + std::to_string(i);
            t.artist = artist;
            t.album = name;
            t.track = std::to_string(i);
            t.date = year;
            makeTrack(music / name / ("t" + std::to_string(i) + ".wav"), t);
        }
    }
    // The overrides of every track of the album currently called `name`.
    std::vector<OverrideChange> forAlbum(const std::string& name, const std::string& field, const std::string& value) {
        std::vector<OverrideChange> out;
        Statement s = lib.db().prepare("SELECT t.id FROM tracks t JOIN albums a ON a.id = t.album_id WHERE a.title = ?1");
        s.bind(1, name);
        while (s.step()) {
            out.push_back({s.getInt(0), field, value});
        }
        return out;
    }
};

}  // namespace

TEST_CASE("overrides: a correction shows in v_tracks and survives a rescan", "[overrides]") {
    Env env;
    env.album("Old Name", "Someone", 2);
    env.scan();
    const auto id = env.trackId("T1");

    const auto out = env.overrides.apply({{id, "title", "  First  "}}, "manual");
    CHECK(out.written == 1);
    CHECK(env.text("SELECT title FROM v_tracks WHERE id = " + std::to_string(id)) == "First");
    CHECK(env.text("SELECT title FROM tracks WHERE id = " + std::to_string(id)) == "T1");  // the file's tag is untouched

    touchLater(env.music / "Old Name" / "t1.wav");
    env.scan();
    CHECK(env.text("SELECT title FROM v_tracks WHERE id = " + std::to_string(id)) == "First");
    CHECK(env.one("SELECT COUNT(*) FROM tag_overrides") == 1);
}

TEST_CASE("overrides: the file's own value removes the override; bad input is rejected", "[overrides]") {
    Env env;
    env.album("A", "Someone", 1);
    env.scan();
    const auto id = env.trackId("T1");

    CHECK(env.overrides.apply({{id, "title", "Other"}}, "manual").written == 1);
    auto again = env.overrides.apply({{id, "title", "Other"}}, "manual");
    CHECK(again.unchanged == 1);
    CHECK(again.written == 0);

    auto back = env.overrides.apply({{id, "title", "T1"}}, "manual");
    CHECK(back.removed == 1);
    CHECK(env.one("SELECT COUNT(*) FROM tag_overrides") == 0);

    auto bad = env.overrides.apply({{id, "path", "x"}, {id, "year", "19x5"}, {999999, "title", "x"}, {id, "year", "-3"}}, "manual");
    CHECK(bad.rejected == 4);
    CHECK(bad.written == 0);
    CHECK(env.one("SELECT COUNT(*) FROM tag_overrides") == 0);
}

TEST_CASE("overrides: integer fields are numbers", "[overrides]") {
    Env env;
    env.album("A", "Someone", 2, "2001");
    env.scan();
    const auto id = env.trackId("T1");

    CHECK(env.overrides.apply({{id, "year", "1999"}, {id, "track_no", "07"}}, "manual").written == 2);
    CHECK(env.one("SELECT year FROM v_tracks WHERE id = " + std::to_string(id)) == 1999);
    CHECK(env.one("SELECT track_no FROM v_tracks WHERE id = " + std::to_string(id)) == 7);
    // The album's year is its earliest track year: one track now says 1999.
    CHECK(env.one("SELECT year FROM albums") == 1999);

    CHECK(env.overrides.apply({{id, "year", "2001"}}, "manual").removed == 1);  // the file says 2001
    CHECK(env.one("SELECT year FROM albums") == 2001);
}

TEST_CASE("overrides: renaming a whole album keeps its id, heart, tags and cover choice", "[overrides][albums]") {
    Env env;
    env.album("Old Name", "Someone", 3);
    env.album("Other", "Someone", 2);
    env.scan();
    const auto albumId = env.one("SELECT id FROM albums WHERE title = 'Old Name'");
    Likes likes(env.lib.db());
    likes.set(LikeKind::Album, albumId, true, 100);
    env.lib.db().exec("INSERT INTO album_tags(album_id, tag, kind, source) VALUES (" + std::to_string(albumId) + ", 'late night', 'user', 'user')");
    env.lib.db().exec("INSERT INTO image_overrides(kind, ref_id, image_hash, source, updated_at) VALUES ('album', " +
                      std::to_string(albumId) + ", '0123456789abcdef', 'file', 1)");

    const auto out = env.overrides.apply(env.forAlbum("Old Name", "album", "New Name"), "manual");
    CHECK(out.written == 3);

    CHECK(env.one("SELECT COUNT(*) FROM albums") == 2);
    CHECK(env.one("SELECT COUNT(*) FROM albums WHERE title = 'Old Name'") == 0);
    // Same row, new name: what the user attached is still there.
    CHECK(env.text("SELECT title FROM albums WHERE title = 'New Name'") == "New Name");
    const auto renamedId = env.one("SELECT id FROM albums WHERE title = 'New Name'");
    CHECK(env.one("SELECT COUNT(*) FROM tracks WHERE album_id = " + std::to_string(renamedId)) == 3);
    CHECK(env.one("SELECT COUNT(*) FROM likes WHERE kind = 'album' AND ref_id = " + std::to_string(renamedId)) == 1);
    CHECK(env.one("SELECT COUNT(*) FROM album_tags WHERE kind = 'user' AND album_id = " + std::to_string(renamedId)) == 1);
    CHECK(env.one("SELECT COUNT(*) FROM image_overrides WHERE kind = 'album' AND ref_id = " + std::to_string(renamedId)) == 1);

    // Undo: back to the name in the files, data follows again.
    CHECK(env.overrides.revertAlbum(renamedId) == 3);
    CHECK(env.one("SELECT COUNT(*) FROM albums WHERE title = 'Old Name'") == 1);
    CHECK(env.one("SELECT COUNT(*) FROM albums WHERE title = 'New Name'") == 0);
    const auto backId = env.one("SELECT id FROM albums WHERE title = 'Old Name'");
    CHECK(env.one("SELECT COUNT(*) FROM likes WHERE kind = 'album' AND ref_id = " + std::to_string(backId)) == 1);
    CHECK(env.one("SELECT COUNT(*) FROM album_tags WHERE kind = 'user' AND album_id = " + std::to_string(backId)) == 1);
}

TEST_CASE("overrides: correcting one track of an album splits it off and leaves the album's data", "[overrides][albums]") {
    Env env;
    env.album("Whole", "Someone", 3);
    env.scan();
    const auto albumId = env.one("SELECT id FROM albums");
    Likes likes(env.lib.db());
    likes.set(LikeKind::Album, albumId, true, 100);

    env.overrides.apply({{env.trackId("T2"), "album", "Elsewhere"}}, "manual");
    CHECK(env.one("SELECT COUNT(*) FROM albums") == 2);
    CHECK(env.one("SELECT COUNT(*) FROM tracks WHERE album_id = " + std::to_string(albumId)) == 2);
    CHECK(env.one("SELECT COUNT(*) FROM likes WHERE kind = 'album' AND ref_id = " + std::to_string(albumId)) == 1);
    const auto info = env.overrides.album(albumId);
    CHECK(info.tracks == 2);
    CHECK(info.corrections == 0);
}

TEST_CASE("overrides: the artist and album artist regroup tracks", "[overrides][albums]") {
    Env env;
    env.album("Hits", "Misspelt Name", 2);
    env.scan();
    const auto artistBefore = env.one("SELECT artist_id FROM tracks WHERE title = 'T1'");

    env.overrides.apply(env.forAlbum("Hits", "artist", "Proper Name"), "musicbrainz", "rel-1");
    CHECK(env.one("SELECT artist_id FROM tracks WHERE title = 'T1'") != artistBefore);
    CHECK(env.text("SELECT a.name FROM artists a JOIN tracks t ON t.artist_id = a.id WHERE t.title = 'T1'") == "Proper Name");
    // No album artist tag: the album follows the (corrected) artist.
    CHECK(env.text("SELECT album_artist FROM albums") == "Proper Name");
    // The old artist row is gone with its last track.
    CHECK(env.one("SELECT COUNT(*) FROM artists WHERE name = 'Misspelt Name'") == 0);
}

TEST_CASE("overrides: fields() and album() report what was corrected and where it came from", "[overrides]") {
    Env env;
    env.album("A", "Someone", 2);
    env.scan();
    const auto id = env.trackId("T1");
    const auto albumId = env.one("SELECT id FROM albums");

    env.overrides.apply({{id, "title", "Tee One"}}, "musicbrainz", "mbid-1");
    const auto fields = env.overrides.fields(id);
    REQUIRE(fields.size() == overridableFields().size());
    const auto it = std::find_if(fields.begin(), fields.end(), [](const FieldState& f) { return f.field == "title"; });
    REQUIRE(it != fields.end());
    CHECK(it->overridden);
    CHECK(it->fileValue == "T1");
    CHECK(it->value == "Tee One");
    CHECK(it->source == "musicbrainz");
    CHECK(it->sourceId == "mbid-1");
    CHECK(env.overrides.fields(424242).empty());

    const auto info = env.overrides.album(albumId);
    CHECK(info.tracks == 2);
    CHECK(info.correctedTracks == 1);
    CHECK(info.corrections == 1);
    CHECK(info.source == "musicbrainz");
    CHECK(info.sourceId == "mbid-1");

    CHECK(env.overrides.revertField(id, "title") == 1);
    CHECK(env.overrides.revertField(id, "title") == 0);
    CHECK(env.overrides.album(albumId).corrections == 0);
}

TEST_CASE("overrides: a composer correction reaches the composer id and the works pass", "[overrides]") {
    Env env;
    env.album("A", "Someone", 2);
    env.scan();
    CHECK(env.one("SELECT COUNT(*) FROM tracks WHERE composer_id IS NOT NULL") == 0);
    env.overrides.apply(env.forAlbum("A", "composer", "Bach"), "manual");
    CHECK(env.one("SELECT COUNT(*) FROM tracks WHERE composer_id IS NOT NULL") == 2);
    CHECK(env.one("SELECT COUNT(*) FROM tracks WHERE resolved = 0 OR works_done = 0") == 0);
}

TEST_CASE("online cache: answers expire and are replaced", "[overrides][cache]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    OnlineCache cache(db);
    cache.put("musicbrainz", "q1", "{\"a\":1}", 1000);
    CHECK(cache.get("musicbrainz", "q1", 100, 1050).value_or("") == "{\"a\":1}");
    CHECK_FALSE(cache.get("musicbrainz", "q1", 100, 1200).has_value());   // too old
    CHECK_FALSE(cache.get("discogs", "q1", 100, 1050).has_value());       // another service
    cache.put("musicbrainz", "q1", "{\"a\":2}", 1300);
    CHECK(cache.get("musicbrainz", "q1", 100, 1350).value_or("") == "{\"a\":2}");
    CHECK(cache.prune("musicbrainz", 10, 2000) == 1);
    CHECK_FALSE(cache.get("musicbrainz", "q1", 100000, 2000).has_value());
}
