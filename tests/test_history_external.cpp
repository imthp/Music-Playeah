// Listening outside the app in the stats (milestone 8b, D69): external plays count in the totals, days, hours and the top
// lists only when asked for, are marked as external, and merge with library artists / albums of the same name.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

#include "core/lastfm/history_import.hpp"
#include "core/library/database.hpp"
#include "core/library/history.hpp"

using namespace mp::core::library;
using mp::core::playback::FinishedPlay;

namespace {

constexpr std::int64_t kDay = 86'400;
constexpr std::int64_t kHour = 3'600;
constexpr std::int64_t kNov2 = 1'793'577'600;  // 2026-11-02 00:00:00 UTC, a Monday; days and hours are read in UTC here

struct Lib {
    std::filesystem::path file;
    std::unique_ptr<Database> db;
    std::unique_ptr<History> history;
    Lib() {
        static std::atomic<int> n{0};
        file = std::filesystem::temp_directory_path() /
               ("mp_histext_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(n++) + ".db");
        std::filesystem::remove(file);
        db = std::make_unique<Database>(file);
        db->migrate();
        history = std::make_unique<History>(*db, "+0 seconds");
        db->exec(R"sql(
INSERT INTO artists(id, name, name_key, sort_name) VALUES (1, 'Rostropovich', 'rostropovich', 'Rostropovich'), (2, 'Halden', 'halden', 'Halden');
INSERT INTO albums(id, title, album_artist, sort_key, art_hash) VALUES (1, 'Cello Suites', 'Rostropovich', 'a1', 'hash1'), (2, 'Low Tide', 'Halden', 'a2', NULL);
INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, artist_id, album, album_id, duration_ms, genre) VALUES
  (1, '/1.flac', 1, 1, 1, 'Prelude',    'Rostropovich', 1, 'Cello Suites', 1, 150000, 'Classical'),
  (2, '/2.flac', 1, 1, 1, 'Salt Glass', 'Halden',       2, 'Low Tide',     2, 200000, 'Rock');
)sql");
    }
    ~Lib() {
        history.reset();
        db.reset();
        std::error_code ec;
        std::filesystem::remove(file, ec);
        std::filesystem::remove(file.string() + "-wal", ec);
        std::filesystem::remove(file.string() + "-shm", ec);
    }
    void play(std::int64_t track, std::int64_t at, std::int64_t ms = 100'000) { history->log(FinishedPlay{track, at, ms, true}); }
    // An external play, the way the importer stores it.
    void outside(const std::string& artist, const std::string& title, const std::string& album, std::int64_t at, const std::string& image = "") {
        auto s = db->prepare(
            "INSERT INTO external_plays(artist, title, album, artist_key, title_key, album_key, played_at, image_url) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)");
        s.bind(1, artist).bind(2, title).bind(3, album);
        s.bind(4, mp::core::lastfm::artistKey(artist)).bind(5, mp::core::lastfm::matchKey(title)).bind(6, mp::core::lastfm::matchKey(album));
        s.bind(7, at).bind(8, image);
        s.run();
    }
};

const Period kWeek{kNov2, kNov2 + 7 * kDay};

}  // namespace

TEST_CASE("external plays are left out unless asked for", "[history][external]") {
    Lib lib;
    lib.play(1, kNov2 + 100);
    lib.outside("Tidal Only", "Streamed Song", "Streamed Album", kNov2 + 200);
    CHECK(lib.history->totals(kWeek).plays == 1);
    CHECK(lib.history->totals(kWeek).externalPlays == 0);
    CHECK(lib.history->topArtists(kWeek, 10).size() == 1);
    CHECK(lib.history->topTracks(kWeek, 10).size() == 1);
    CHECK(lib.history->topAlbums(kWeek, 10).size() == 1);
    CHECK(lib.history->recent(10).size() == 1);
    CHECK(lib.history->playCount() == 1);
    CHECK(lib.history->listeningByDay(kWeek).size() == 1);
}

TEST_CASE("totals, days, hours and artists include external listening", "[history][external]") {
    Lib lib;
    lib.history->setIncludeExternal(true);
    lib.play(1, kNov2 + 9 * kHour, 150'000);                        // Mon 09:00, library, Rostropovich
    lib.outside("Tidal Only", "Streamed Song", "", kNov2 + 9 * kHour + 10);  // Mon 09:00, 3.5 min assumed
    lib.outside("Tidal Only", "Another One", "", kNov2 + kDay + 20 * kHour);  // Tue 20:00
    lib.outside("Rostropovich", "Not Owned Piece", "", kNov2 + 3 * kDay + 5 * kHour);  // Thu: an artist you own, a track you do not

    const auto t = lib.history->totals(kWeek);
    CHECK(t.plays == 4);
    CHECK(t.completed == 4);
    CHECK(t.externalPlays == 3);
    CHECK(t.externalMs == 3 * 210'000);
    CHECK(t.listeningMs == 150'000 + 3 * 210'000);
    CHECK(t.days == 3);     // Mon, Tue, Thu
    CHECK(t.artists == 2);  // Rostropovich (both kinds, one artist) and Tidal Only
    CHECK(t.newArtists == 2);

    const auto hours = lib.history->listeningByHour(kWeek);
    CHECK(hours[9] == 150'000 + 210'000);
    CHECK(hours[20] == 210'000);
    CHECK(hours[5] == 210'000);

    const auto days = lib.history->listeningByDay(kWeek);
    REQUIRE(days.size() == 3);
    CHECK(days[0].listeningMs == 150'000 + 210'000);

    CHECK(lib.history->longestStreak(kWeek).days == 2);  // Mon + Tue; Thu stands alone

    // An hour range reaches the external plays too.
    Period evening = kWeek;
    evening.hourFrom = 20;
    evening.hourTo = 21;
    const auto e = lib.history->totals(evening);
    CHECK(e.plays == 1);
    CHECK(e.externalPlays == 1);
    CHECK(e.artists == 1);
}

TEST_CASE("an artist or album heard elsewhere merges with the one you own", "[history][external]") {
    Lib lib;
    lib.history->setIncludeExternal(true);
    lib.play(1, kNov2 + 100);
    lib.play(2, kNov2 + 200);
    lib.outside("The Halden", "Elsewhere", "Low Tide", kNov2 + 300, "https://img/lt.jpg");           // "The" is ignored: Halden
    lib.outside("Halden", "Elsewhere", "Low Tide", kNov2 + 400, "https://img/lt.jpg");
    lib.outside("Tidal Only", "Song A", "Streamed Album", kNov2 + 500, "https://img/sa.jpg");
    lib.outside("Tidal Only", "Song A", "Streamed Album", kNov2 + 600, "https://img/sa.jpg");
    lib.outside("Tidal Only", "Song B", "", kNov2 + 700);

    const auto artists = lib.history->topArtists(kWeek, 10);
    REQUIRE(artists.size() == 3);
    CHECK(artists[0].name == "Tidal Only");  // 3 plays
    CHECK(artists[0].external);
    CHECK(artists[0].id == 0);
    CHECK(artists[0].plays == 3);
    CHECK(artists[1].name == "Halden");  // 1 + 2: merged into the library artist
    CHECK_FALSE(artists[1].external);
    CHECK(artists[1].id == 2);
    CHECK(artists[1].plays == 3);
    CHECK(artists[2].name == "Rostropovich");

    const auto albums = lib.history->topAlbums(kWeek, 10);
    REQUIRE(albums.size() == 3);
    CHECK(albums[0].plays == 3);  // Low Tide: 1 in the library + 2 elsewhere
    CHECK(albums[0].id == 2);
    CHECK_FALSE(albums[0].external);
    CHECK(albums[1].external);
    CHECK(albums[1].title == "Streamed Album");
    CHECK(albums[1].artist == "Tidal Only");
    CHECK(albums[1].imageUrl == "https://img/sa.jpg");
    CHECK(albums[1].plays == 2);
    CHECK(albums[2].id == 1);

    const auto tracks = lib.history->topTracks(kWeek, 10);
    REQUIRE(tracks.size() == 5);
    CHECK(tracks[0].external);  // Elsewhere / Song A: 2 plays each; the later one first
    CHECK(tracks[0].title == "Song A");
    CHECK(tracks[0].plays == 2);
    CHECK(tracks[1].title == "Elsewhere");
    CHECK(tracks[1].artist == "The Halden");  // one of the spellings it was scrobbled with (the greater string, stable)
    CHECK(tracks[2].plays == 1);
    CHECK(tracks.back().plays == 1);

    // The limit applies to the merged list.
    CHECK(lib.history->topTracks(kWeek, 2).size() == 2);
    CHECK(lib.history->topArtists(kWeek, 1).size() == 1);

    // Genres and works stay library-only.
    CHECK(lib.history->topGenres(kWeek, 10).size() == 2);
}

TEST_CASE("the history list mixes both kinds, newest first, and external plays can be removed", "[history][external]") {
    Lib lib;
    lib.history->setIncludeExternal(true);
    lib.play(1, kNov2 + 100);
    lib.outside("Tidal Only", "Streamed Song", "Streamed Album", kNov2 + 300, "https://img/sa.jpg");
    lib.play(2, kNov2 + 200);
    lib.outside("Tidal Only", "Same Second", "", kNov2 + 200);

    CHECK(lib.history->playCount() == 4);
    CHECK(lib.history->firstPlayAt() == kNov2 + 100);
    const auto rows = lib.history->recent(10);
    REQUIRE(rows.size() == 4);
    CHECK(rows[0].external);
    CHECK(rows[0].title == "Streamed Song");
    CHECK(rows[0].album == "Streamed Album");
    CHECK(rows[0].imageUrl == "https://img/sa.jpg");
    CHECK(rows[0].trackId == 0);
    CHECK(rows[0].playId > kExternalPlayIdBase);
    CHECK(rows[0].playedMs == 210'000);
    CHECK(rows[1].external);  // 200: the same second as the library play; the external id is the higher, so it is the newer
    CHECK_FALSE(rows[2].external);
    CHECK(rows[2].title == "Salt Glass");
    CHECK(rows[3].title == "Prelude");

    // Paging through both kinds with one cursor.
    const auto first = lib.history->recent(2);
    REQUIRE(first.size() == 2);
    const auto next = lib.history->recent(2, std::pair{first[1].startedAt, first[1].playId});
    REQUIRE(next.size() == 2);
    CHECK(next[0].title == "Salt Glass");
    CHECK(next[1].title == "Prelude");

    CHECK(lib.history->remove(rows[0].playId));
    CHECK_FALSE(lib.history->remove(rows[0].playId));
    CHECK(lib.history->playCount() == 3);
    CHECK(lib.history->remove(rows[2].playId));  // a library play, still by its own id
    CHECK(lib.history->playCount() == 2);
}

TEST_CASE("listening time of external plays uses the duration when it is known", "[history][external]") {
    Lib lib;
    lib.history->setIncludeExternal(true);
    lib.outside("Tidal Only", "Song", "", kNov2 + 100);
    lib.db->exec("UPDATE external_plays SET duration_s = 100");
    lib.outside("Tidal Only", "Other", "", kNov2 + 200);
    CHECK(lib.history->totals(kWeek).listeningMs == 100'000 + 210'000);
}

// A big history read from Last.fm: `core_tests "[.perf]"`. Prints how long the stats queries take.
TEST_CASE("stats over 150,000 external plays stay quick", "[.perf][history][external]") {
    Lib lib;
    lib.history->setIncludeExternal(true);
    {
        Transaction tx(*lib.db);
        auto s = lib.db->prepare(
            "INSERT INTO external_plays(artist, title, album, artist_key, title_key, album_key, played_at, image_url) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, '')");
        for (int i = 0; i < 150'000; ++i) {
            const std::string artist = "Artist " + std::to_string(i % 3000);
            const std::string title = "Song " + std::to_string(i % 40000);
            const std::string album = "Album " + std::to_string(i % 9000);
            s.bind(1, artist).bind(2, title).bind(3, album).bind(4, mp::core::lastfm::artistKey(artist));
            s.bind(5, mp::core::lastfm::matchKey(title)).bind(6, mp::core::lastfm::matchKey(album)).bind(7, kNov2 - (i * 1500LL));
            s.run();
        }
        tx.commit();
    }
    const Period all{0, kNov2 + kDay};
    auto timed = [](const char* what, auto&& f) {
        const auto t0 = std::chrono::steady_clock::now();
        f();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        WARN(what << ": " << ms << " ms");
    };
    HistoryTotals totals;
    timed("totals", [&] { totals = lib.history->totals(all); });
    timed("topArtists", [&] { lib.history->topArtists(all, 8); });
    timed("topAlbums", [&] { lib.history->topAlbums(all, 6); });
    timed("topTracks", [&] { lib.history->topTracks(all, 20); });
    timed("listeningByDay", [&] { lib.history->listeningByDay(all); });
    timed("listeningByHour", [&] { lib.history->listeningByHour(all); });
    timed("longestStreak", [&] { lib.history->longestStreak(all); });
    timed("recent(100)", [&] { lib.history->recent(100); });
    CHECK(totals.externalPlays == 150'000);
}

TEST_CASE("an external album without a Last.fm picture falls back to the Cover Art Archive", "[history][external]") {
    Lib lib;
    lib.history->setIncludeExternal(true);
    lib.outside("Minsoo Sohn", "Prelude in C", "Well-Tempered Clavier", kNov2 + 100);
    lib.outside("Elsewhere", "Song", "No Id", kNov2 + 200);
    lib.outside("Pictured", "Song", "Has Picture", kNov2 + 300, "https://img/p.jpg");
    lib.db->exec("UPDATE external_plays SET album_mbid = 'abc-123' WHERE artist IN ('Minsoo Sohn', 'Pictured')");

    const auto albums = lib.history->topAlbums(kWeek, 10);
    REQUIRE(albums.size() == 3);
    for (const auto& a : albums) {
        if (a.title == "Well-Tempered Clavier") CHECK(a.imageUrl == "https://coverartarchive.org/release/abc-123/front-250");
        if (a.title == "No Id") CHECK(a.imageUrl.empty());
        if (a.title == "Has Picture") CHECK(a.imageUrl == "https://img/p.jpg");  // Last.fm's own picture wins
    }
    const auto rows = lib.history->recent(10);
    REQUIRE(rows.size() == 3);
    CHECK(rows[2].imageUrl == "https://coverartarchive.org/release/abc-123/front-250");
}
