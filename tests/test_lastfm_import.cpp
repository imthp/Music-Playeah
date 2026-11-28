// Last.fm history import (milestone 8b, D69): matching keys, the recenttracks parser, matching scrobbles to library tracks,
// storing them (plays / external_plays), not counting the app's own scrobbles twice, resuming. The JSON is shaped like
// the real service's answers but written by hand: no network in the tests.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "core/lastfm/history_import.hpp"
#include "core/library/database.hpp"
#include "core/library/history.hpp"

using namespace mp::core::lastfm;
using mp::core::library::Database;
using mp::core::library::History;
using mp::core::library::Period;
using mp::core::playback::FinishedPlay;

namespace {

struct TempDb {
    std::filesystem::path file;
    std::unique_ptr<Database> db;
    TempDb() {
        static std::atomic<int> n{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        file = std::filesystem::temp_directory_path() / ("mp_import_test_" + std::to_string(stamp) + "_" + std::to_string(n++) + ".db");
        std::filesystem::remove(file);
        db = std::make_unique<Database>(file);
        db->migrate();
    }
    ~TempDb() {
        db.reset();
        std::error_code ec;
        std::filesystem::remove(file, ec);
        std::filesystem::remove(file.string() + "-wal", ec);
        std::filesystem::remove(file.string() + "-shm", ec);
    }
};

// 2026-11-02 00:00:00 UTC, a Monday.
constexpr std::int64_t kNov2 = 1'793'577'600;

// Three artists and four albums:
//   tracks 1-2  Rostropovich, "Cello Suites" (album 1): "Prelude", "Allemande"
//   track 3     Halden, "Low Tide" (album 2): "Salt Glass (Remastered 2011)"
//   track 4     Halden, "Greatest Hits" (album 3): "Salt Glass (Remastered 2011)"   (the same song on a compilation)
//   track 5     Halden, "Low Tide": "Coldframe", file missing
//   track 6     "The Lanterns", "Night Shift" (album 4): "Rock & Roll"
void fill(Database& db) {
    db.exec(R"sql(
INSERT INTO artists(id, name, name_key, sort_name) VALUES (1, 'Rostropovich', 'rostropovich', 'Rostropovich'),
  (2, 'Halden', 'halden', 'Halden'), (3, 'The Lanterns', 'the lanterns', 'Lanterns');
INSERT INTO albums(id, title, album_artist, sort_key) VALUES (1, 'Cello Suites', 'Rostropovich', 'a1'),
  (2, 'Low Tide', 'Halden', 'a2'), (3, 'Greatest Hits', 'Various Artists', 'a3'), (4, 'Night Shift', 'The Lanterns', 'a4');
INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, artist_id, album, album_id, duration_ms) VALUES
  (1, '/1.flac', 1, 1, 1, 'Prelude',    'Rostropovich', 1, 'Cello Suites', 1, 150000),
  (2, '/2.flac', 1, 1, 1, 'Allemande',  'Rostropovich', 1, 'Cello Suites', 1, 240000),
  (3, '/3.flac', 1, 1, 1, 'Salt Glass (Remastered 2011)', 'Halden', 2, 'Low Tide', 2, 200000),
  (4, '/4.flac', 1, 1, 1, 'Salt Glass (Remastered 2011)', 'Halden', 2, 'Greatest Hits', 3, 200000),
  (5, '/5.flac', 1, 1, 1, 'Coldframe',  'Halden', 2, 'Low Tide', 2, 180000),
  (6, '/6.flac', 1, 1, 1, 'Rock & Roll', 'The Lanterns', 3, 'Night Shift', 4, 190000);
UPDATE tracks SET missing_since = 5 WHERE id = 5;
)sql");
}

ScrobbleEntry scrobble(const std::string& artist, const std::string& title, const std::string& album, std::int64_t at) {
    ScrobbleEntry e;
    e.artist = artist;
    e.title = title;
    e.album = album;
    e.playedAt = at;
    return e;
}

}  // namespace

TEST_CASE("match keys fold case, punctuation, ampersands and a leading The", "[lastfm][import]") {
    CHECK(matchKey("  Rock & Roll!  ") == "rock and roll");
    CHECK(matchKey("Rock and Roll") == "rock and roll");
    CHECK(matchKey("Don't Stop") == "don t stop");
    CHECK(matchKey("BJÖRK") == matchKey("Björk"));
    CHECK(matchKey("Beyoncé") != matchKey("Beyonce"));
    CHECK(matchKey("") == "");
    CHECK(artistKey("The Beatles") == artistKey("Beatles"));
    CHECK(artistKey("The Beatles") == "beatles");

    CHECK(looseTitleKey("Blue in Green (Remastered 2009)") == "blue in green");
    CHECK(looseTitleKey("Blue in Green - 2011 Remaster") == "blue in green");
    CHECK(looseTitleKey("Blue in Green [Live]") == "blue in green");
    CHECK(looseTitleKey("Blue in Green - Radio Edit") == "blue in green");
    CHECK(looseTitleKey("Heroes - Part 2") == "heroes part 2");  // a dash that is part of the title stays
    CHECK(looseTitleKey("(Untitled)") == matchKey("(Untitled)"));  // nothing left: fall back
}

TEST_CASE("recent tracks request and url", "[lastfm][import]") {
    const Params p = recentTracksParams("KEY", "Some User", 3, 1000, 2000);
    const std::string url = getUrl(p);
    CHECK(url.rfind("https://ws.audioscrobbler.com/2.0/?", 0) == 0);
    CHECK(url.find("method=user.getRecentTracks") != std::string::npos);
    CHECK(url.find("user=Some%20User") != std::string::npos);
    CHECK(url.find("page=3") != std::string::npos);
    CHECK(url.find("limit=200") != std::string::npos);
    CHECK(url.find("from=1000") != std::string::npos);
    CHECK(url.find("to=2000") != std::string::npos);
    CHECK(url.find("api_key=KEY") != std::string::npos);
    CHECK(url.size() >= 11);
    CHECK(url.substr(url.size() - 11) == "format=json");
    // No range: neither from nor to.
    const std::string open = getUrl(recentTracksParams("KEY", "u", 1));
    CHECK(open.find("from=") == std::string::npos);
    CHECK(open.find("to=") == std::string::npos);
}

TEST_CASE("recent tracks answer: scrobbles, now playing, quirks", "[lastfm][import]") {
    const std::string json = R"json({"recenttracks":{"track":[
      {"@attr":{"nowplaying":"true"},"artist":{"mbid":"","#text":"Halden"},"name":"Playing Now","album":{"mbid":"","#text":"X"},
       "image":[{"size":"small","#text":""}]},
      {"artist":{"mbid":"a-1","#text":"Halden"},"streamable":"0","mbid":"t-1","album":{"mbid":"b-1","#text":"Low Tide"},
       "name":"Salt Glass","url":"https://www.last.fm/music/Halden","date":{"uts":"1793580000","#text":"02 Nov 2026, 00:40"},
       "image":[{"size":"small","#text":"https://img/s.jpg"},{"size":"medium","#text":"https://img/m.jpg"},
                {"size":"large","#text":"https://img/l.jpg"},{"size":"extralarge","#text":"https://img/xl.jpg"}]},
      {"artist":{"mbid":"","#text":"Nobody"},"mbid":"","album":{"mbid":"","#text":""},"name":"No Cover","date":{"uts":"1793579000","#text":""},
       "image":[{"size":"small","#text":"https://lastfm.freetls.fastly.net/i/u/34s/2a96cbd8b46e442fc41c2b86b821562f.png"}]}
    ],"@attr":{"user":"someone","totalPages":"12","page":"2","perPage":"200","total":"2345"}}})json";
    const auto page = parseRecentTracks(json);
    REQUIRE(page);
    CHECK(page->page == 2);
    CHECK(page->totalPages == 12);
    CHECK(page->total == 2345);
    REQUIRE(page->entries.size() == 2);  // the "now playing" entry has no date and is left out
    CHECK(page->entries[0].artist == "Halden");
    CHECK(page->entries[0].title == "Salt Glass");
    CHECK(page->entries[0].album == "Low Tide");
    CHECK(page->entries[0].playedAt == 1793580000);
    CHECK(page->entries[0].artistMbid == "a-1");
    CHECK(page->entries[0].albumMbid == "b-1");
    CHECK(page->entries[0].trackMbid == "t-1");
    CHECK(page->entries[0].imageUrl == "https://img/xl.jpg");
    CHECK(page->entries[1].album.empty());
    CHECK(page->entries[1].imageUrl.empty());  // Last.fm's grey placeholder is no cover

    // One scrobble comes as an object, not a list.
    const auto single = parseRecentTracks(
        R"({"recenttracks":{"track":{"artist":{"#text":"A"},"name":"T","album":{"#text":""},"date":{"uts":"5"}},
            "@attr":{"page":"1","totalPages":"1","total":"1"}}})");
    REQUIRE(single);
    REQUIRE(single->entries.size() == 1);
    CHECK(single->entries[0].playedAt == 5);

    // Nothing in the range, an error answer, garbage.
    const auto none = parseRecentTracks(R"({"recenttracks":{"track":[],"@attr":{"page":"1","totalPages":"0","total":"0"}}})");
    REQUIRE(none);
    CHECK(none->entries.empty());
    CHECK(none->totalPages == 1);
    CHECK_FALSE(parseRecentTracks(R"({"error":6,"message":"User not found"})"));
    CHECK_FALSE(parseRecentTracks("<html>"));
    CHECK_FALSE(parseRecentTracks(""));
    CHECK(parseError(R"({"error":6,"message":"User not found"})").code == 6);
}

TEST_CASE("matcher finds tracks by artist and title, with the album as the tie-break", "[lastfm][import]") {
    TempDb t;
    fill(*t.db);
    const TrackMatcher m(*t.db);
    CHECK(m.size() == 6);

    const auto exact = m.find("rostropovich", "PRELUDE", "");
    REQUIRE(exact);
    CHECK(exact->trackId == 1);
    CHECK(exact->durationMs == 150000);

    // A remaster note on either side.
    REQUIRE(m.find("Halden", "Salt Glass", "Low Tide"));
    CHECK(m.find("Halden", "Salt Glass", "Low Tide")->trackId == 3);
    CHECK(m.find("Halden", "Salt Glass (Remastered 2011)", "Greatest Hits")->trackId == 4);  // the album decides
    CHECK(m.find("Halden", "Salt Glass - 2011 Remaster", "")->trackId == 3);                 // no album: the oldest
    CHECK(m.find("Halden", "Salt Glass", "Low Tide")->sameSong.size() == 2);

    // "&" / "and", a leading The, the album's artist.
    CHECK(m.find("The Lanterns", "Rock and Roll", "")->trackId == 6);
    CHECK(m.find("Lanterns", "Rock & Roll", "")->trackId == 6);
    REQUIRE(m.find("Various Artists", "Salt Glass", ""));  // the compilation's album artist
    CHECK(m.find("Various Artists", "Salt Glass", "")->trackId == 4);

    // A missing file still matches (its history must not be lost); nothing else does.
    CHECK(m.find("Halden", "Coldframe", "")->trackId == 5);
    CHECK_FALSE(m.find("Halden", "Unknown Song", ""));
    CHECK_FALSE(m.find("Somebody Else", "Prelude", ""));
    CHECK_FALSE(m.find("", "Prelude", ""));
}

TEST_CASE("an import stores matches as plays and the rest as external plays", "[lastfm][import]") {
    TempDb t;
    fill(*t.db);
    const TrackMatcher m(*t.db);
    HistoryImport imp(*t.db, "SomeUser");
    ScrobbleEntry unknown = scrobble("Tidal Only", "Streamed Song", "Streamed Album", kNov2 + 300);
    unknown.imageUrl = "https://img/streamed.jpg";
    unknown.albumMbid = "b-9";
    const auto counts = imp.apply({scrobble("Rostropovich", "Prelude", "Cello Suites", kNov2 + 100), unknown,
                                   scrobble("Halden", "Salt Glass", "Greatest Hits", kNov2 + 200), scrobble("", "No Artist", "", kNov2 + 400)},
                                  m);
    CHECK(counts.matched == 2);
    CHECK(counts.external == 1);
    CHECK(counts.skipped == 1);

    auto s = t.db->prepare("SELECT track_id, started_at, played_ms, completed, source FROM plays ORDER BY started_at");
    REQUIRE(s.step());
    CHECK(s.getInt(0) == 1);
    CHECK(s.getInt(1) == kNov2 + 100);
    CHECK(s.getInt(2) == 150000);  // Last.fm records no listened time: the track's length
    CHECK(s.getInt(3) == 1);
    CHECK(s.getText(4) == "lastfm");
    REQUIRE(s.step());
    CHECK(s.getInt(0) == 4);  // on the album it was scrobbled with

    auto e = t.db->prepare("SELECT artist, title, album, artist_key, title_key, album_key, album_mbid, played_at, image_url, duration_s FROM external_plays");
    REQUIRE(e.step());
    CHECK(e.getText(0) == "Tidal Only");
    CHECK(e.getText(3) == "tidal only");
    CHECK(e.getText(4) == "streamed song");
    CHECK(e.getText(5) == "streamed album");
    CHECK(e.getText(6) == "b-9");
    CHECK(e.getInt(7) == kNov2 + 300);
    CHECK(e.getText(8) == "https://img/streamed.jpg");
    CHECK(e.isNull(9));
    CHECK_FALSE(e.step());

    const ImportState st = imp.state();
    CHECK(st.matched == 2);
    CHECK(st.external == 1);
    CHECK(st.imported == 3);
    CHECK(st.newestTs == kNov2 + 400);
    CHECK(st.cursorTo == kNov2 + 100);
    CHECK_FALSE(st.complete);
}

TEST_CASE("reading the same scrobbles twice changes nothing", "[lastfm][import]") {
    TempDb t;
    fill(*t.db);
    const TrackMatcher m(*t.db);
    HistoryImport imp(*t.db, "u");
    const std::vector<ScrobbleEntry> page = {scrobble("Rostropovich", "Prelude", "", kNov2 + 100),
                                             scrobble("Tidal Only", "Streamed Song", "", kNov2 + 300)};
    CHECK(imp.apply(page, m).total() == 2);
    const auto again = imp.apply(page, m);
    CHECK(again.matched == 0);
    CHECK(again.external == 0);
    CHECK(again.skipped == 2);
    CHECK(imp.state().imported == 2);
}

TEST_CASE("the app's own plays are not counted a second time", "[lastfm][import]") {
    TempDb t;
    fill(*t.db);
    History history(*t.db, "+0 seconds");
    history.log(FinishedPlay{1, kNov2 + 1000, 150000, true});  // played here, then scrobbled by M8a with the same start
    history.log(FinishedPlay{3, kNov2 + 5000, 200000, true});  // "Salt Glass" on Low Tide
    const TrackMatcher m(*t.db);
    HistoryImport imp(*t.db, "u");
    const auto counts = imp.apply({scrobble("Rostropovich", "Prelude", "Cello Suites", kNov2 + 1000),     // exactly the same start
                                   scrobble("Rostropovich", "Prelude", "Cello Suites", kNov2 + 1170),     // 170 s later: still that play
                                   scrobble("Rostropovich", "Prelude", "Cello Suites", kNov2 + 1500),     // 500 s later: a new listen
                                   scrobble("Halden", "Salt Glass", "Greatest Hits", kNov2 + 5010)},      // the same song on another album
                                  m);
    CHECK(counts.skipped == 3);
    CHECK(counts.matched == 1);
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM plays") == 3);
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM plays WHERE source = 'lastfm'") == 1);
}

TEST_CASE("the window: everything first, then only what is new", "[lastfm][import]") {
    TempDb t;
    fill(*t.db);
    const TrackMatcher m(*t.db);
    HistoryImport imp(*t.db, "u");
    auto w = imp.window(kNov2 + 9000);
    CHECK(w.from == 0);
    CHECK(w.to == kNov2 + 9000);  // a fixed end, so pages do not shift while scrobbles keep arriving

    imp.apply({scrobble("Rostropovich", "Prelude", "", kNov2 + 7000), scrobble("Rostropovich", "Allemande", "", kNov2 + 6000)}, m);
    w = imp.window(kNov2 + 9100);  // an unfinished import carries on below where it stopped
    CHECK(w.from == 0);
    CHECK(w.to == kNov2 + 6000);

    imp.finishFull(kNov2 + 9200);
    CHECK(imp.state().complete);
    CHECK(imp.state().lastRun == kNov2 + 9200);
    w = imp.window(kNov2 + 10000);
    CHECK(w.from == kNov2 + 7000 - kPullOverlapS);
    CHECK(w.to == 0);

    // Later pages only move the newest scrobble forward, and a finished import's cursor stays put.
    imp.apply({scrobble("Rostropovich", "Prelude", "", kNov2 + 8000), scrobble("Rostropovich", "Allemande", "", kNov2 + 100)}, m);
    CHECK(imp.state().newestTs == kNov2 + 8000);
    CHECK(imp.state().cursorTo == 0);

    imp.restart();
    CHECK_FALSE(imp.state().complete);
    CHECK(imp.window(kNov2 + 20000).to == kNov2 + 20000);
    CHECK(imp.state().imported == 4);  // nothing stored was lost

    // Users are kept apart, and their names compare without case.
    HistoryImport other(*t.db, "OTHER");
    CHECK_FALSE(other.state().complete);
    HistoryImport same(*t.db, "U");
    CHECK(same.state().newestTs == 0);  // after the restart above
}

TEST_CASE("external plays move over to plays once the library has the track", "[lastfm][import]") {
    TempDb t;
    fill(*t.db);
    HistoryImport imp(*t.db, "u");
    {
        const TrackMatcher m(*t.db);
        imp.apply({scrobble("Newcomer", "First Light", "Debut", kNov2 + 100), scrobble("Newcomer", "First Light", "Debut", kNov2 + 900),
                   scrobble("Tidal Only", "Streamed Song", "", kNov2 + 300)},
                  m);
    }
    CHECK(imp.state().external == 3);
    t.db->exec(R"sql(
INSERT INTO artists(id, name, name_key, sort_name) VALUES (4, 'Newcomer', 'newcomer', 'Newcomer');
INSERT INTO albums(id, title, album_artist, sort_key) VALUES (5, 'Debut', 'Newcomer', 'a5');
INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, artist_id, album, album_id, duration_ms) VALUES
  (7, '/7.flac', 1, 1, 1, 'First Light', 'Newcomer', 4, 'Debut', 5, 123000);
)sql");
    const TrackMatcher after(*t.db);
    CHECK(rematchExternal(*t.db, after) == 2);
    CHECK(externalPlayCount(*t.db) == 1);
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM plays WHERE track_id = 7 AND source = 'lastfm' AND played_ms = 123000") == 2);
    CHECK(rematchExternal(*t.db, after) == 0);
}

TEST_CASE("forgetting removes what was read from Last.fm and nothing else", "[lastfm][import]") {
    TempDb t;
    fill(*t.db);
    History history(*t.db, "+0 seconds");
    history.log(FinishedPlay{2, kNov2 + 50, 240000, true});
    const TrackMatcher m(*t.db);
    HistoryImport imp(*t.db, "u");
    imp.apply({scrobble("Rostropovich", "Prelude", "", kNov2 + 100), scrobble("Tidal Only", "Streamed Song", "", kNov2 + 300)}, m);
    forgetImported(*t.db);
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM plays") == 1);
    CHECK(externalPlayCount(*t.db) == 0);
    CHECK(imp.state().newestTs == 0);
}

TEST_CASE("schema v13: plays have a source, and a Last.fm play exists once per track and second", "[lastfm][import]") {
    TempDb t;
    fill(*t.db);
    CHECK(Database::latestVersion() >= 13);
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM sqlite_master WHERE name IN ('external_plays', 'lastfm_import')") == 2);
    t.db->exec("INSERT INTO plays(track_id, started_at, played_ms, completed) VALUES (1, 100, 1000, 1)");
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM plays WHERE source = 'app'") == 1);  // the default
    t.db->exec("INSERT INTO plays(track_id, started_at, played_ms, completed, source) VALUES (1, 100, 1000, 1, 'lastfm')");
    t.db->exec("INSERT OR IGNORE INTO plays(track_id, started_at, played_ms, completed, source) VALUES (1, 100, 1000, 1, 'lastfm')");
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM plays") == 2);  // the app's play and one from Last.fm at the same second: both are kept
}
