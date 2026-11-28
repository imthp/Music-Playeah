#include <catch2/catch_test_macros.hpp>

#include "core/library/database.hpp"
#include "core/library/history.hpp"
#include "library_fixtures.hpp"

using namespace mp::core::library;
using mp::core::playback::FinishedPlay;
using mp::test::TempDir;

namespace {

constexpr std::int64_t kDay = 86'400;
constexpr std::int64_t kHour = 3'600;
// 2026-11-02 00:00:00 UTC, a Monday. Tests read days and hours in UTC ("+0 seconds"), whatever the machine's zone.
constexpr std::int64_t kNov2 = 1'793'577'600;

// Two artists, two albums, one work with three movements on album 1 and the same work on album 2:
//   tracks 1-3: Bach, Suite BWV 1007 I-III, album 1 (Rostropovich), artist 1
//   track 4:    a song, album 2 (Halden), artist 2
//   track 5:    Suite BWV 1007 I, album 2 (another recording), artist 2
//   track 6:    a song by artist 2, file missing
struct Library {
    TempDir dir;
    Database db{dir.path() / "lib.db"};
    History history{db, "+0 seconds"};

    Library() {
        db.migrate();
        db.exec(R"sql(
INSERT INTO artists(id, name, name_key, sort_name) VALUES (1, 'Rostropovich', 'rostropovich', 'Rostropovich'),
  (2, 'Halden', 'halden', 'Halden'), (3, 'Johann Sebastian Bach', 'johann sebastian bach', 'Bach, Johann Sebastian');
INSERT INTO albums(id, title, album_artist, sort_key, art_hash) VALUES (1, 'Cello Suites', 'Rostropovich', 'a1', 'hash1'),
  (2, 'Low Tide', 'Halden', 'a2', NULL);
INSERT INTO works(id, composer_id, title, catalog_no, sort_key, work_key) VALUES (1, 3, 'Cello Suite No. 1', 'BWV 1007', 'w1', 'w1');
INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, artist_id, album, album_id, work_id, duration_ms) VALUES
  (1, '/1.flac', 1, 1, 1, 'Prelude',    'Rostropovich', 1, 'Cello Suites', 1, 1, 150000),
  (2, '/2.flac', 1, 1, 1, 'Allemande',  'Rostropovich', 1, 'Cello Suites', 1, 1, 240000),
  (3, '/3.flac', 1, 1, 1, 'Courante',   'Rostropovich', 1, 'Cello Suites', 1, 1, 150000),
  (4, '/4.flac', 1, 1, 1, 'Salt Glass', 'Halden',       2, 'Low Tide',     2, NULL, 200000),
  (5, '/5.flac', 1, 1, 1, 'Prelude',    'Halden',       2, 'Low Tide',     2, 1, 160000),
  (6, '/6.flac', 1, 1, 1, 'Coldframe',  'Halden',       2, 'Low Tide',     2, NULL, 180000);
UPDATE tracks SET missing_since = 5 WHERE id = 6;
)sql");
    }
    std::int64_t play(std::int64_t track, std::int64_t at, std::int64_t ms = 100'000, bool completed = true) {
        return history.log(FinishedPlay{track, at, ms, completed});
    }
};

}  // namespace

TEST_CASE("History lists plays newest first, in pages", "[history]") {
    Library lib;
    lib.play(4, kNov2 + 100);
    const auto second = lib.play(1, kNov2 + 200, 150'000, true);
    lib.play(6, kNov2 + 200, 40'000, false);  // same second: the later id is newer
    CHECK(lib.history.playCount() == 3);
    CHECK(lib.history.firstPlayAt() == kNov2 + 100);

    const auto page1 = lib.history.recent(2);
    REQUIRE(page1.size() == 2);
    CHECK(page1[0].trackId == 6);
    CHECK(page1[0].missing);
    CHECK_FALSE(page1[0].completed);
    CHECK(page1[0].playedMs == 40'000);
    CHECK(page1[1].playId == second);
    CHECK(page1[1].title == "Prelude");
    CHECK(page1[1].album == "Cello Suites");
    CHECK(page1[1].artHash == "hash1");
    CHECK(page1[1].workId == 1);
    CHECK(page1[1].durationMs == 150'000);
    CHECK_FALSE(page1[1].missing);

    const auto page2 = lib.history.recent(2, std::pair{page1[1].startedAt, page1[1].playId});
    REQUIRE(page2.size() == 1);
    CHECK(page2[0].trackId == 4);
    CHECK(page2[0].artHash.empty());
    CHECK(lib.history.recent(2, std::pair{page2[0].startedAt, page2[0].playId}).empty());
}

TEST_CASE("A play can be taken out of the history", "[history]") {
    Library lib;
    const auto id = lib.play(4, kNov2);
    CHECK(lib.history.remove(id));
    CHECK_FALSE(lib.history.remove(id));
    CHECK(lib.history.playCount() == 0);
    CHECK(lib.history.firstPlayAt() == 0);
}

TEST_CASE("Logging a play of an unknown track fails", "[history]") {
    Library lib;
    CHECK_THROWS_AS(lib.play(999, kNov2), DatabaseError);
}

TEST_CASE("Album art in the history prefers the user's cover", "[history]") {
    Library lib;
    lib.db.exec("INSERT INTO image_overrides(kind, ref_id, image_hash, source, updated_at) VALUES ('album', 1, 'mine', 'file', 1)");
    lib.play(1, kNov2);
    CHECK(lib.history.recent(1).at(0).artHash == "mine");
    CHECK(lib.history.topAlbums({0, kNov2 + kDay}, 5).at(0).artHash == "mine");
}

TEST_CASE("Totals over a period", "[history]") {
    Library lib;
    lib.play(4, kNov2 - 10 * kDay, 90'000);  // before the period: makes artist 2 not new
    lib.play(1, kNov2 + 1 * kHour, 150'000);
    lib.play(2, kNov2 + 2 * kHour, 60'000, false);
    lib.play(4, kNov2 + kDay + 5, 200'000);
    lib.play(4, kNov2 + 7 * kDay, 200'000);  // the period's end is exclusive

    const auto t = lib.history.totals({kNov2, kNov2 + 7 * kDay});
    CHECK(t.listeningMs == 410'000);
    CHECK(t.plays == 3);
    CHECK(t.completed == 2);
    CHECK(t.artists == 2);
    CHECK(t.newArtists == 1);  // Rostropovich; Halden was heard before
    CHECK(t.days == 2);

    const auto empty = lib.history.totals({0, 10});
    CHECK(empty.plays == 0);
    CHECK(empty.listeningMs == 0);
}

TEST_CASE("Longest streak of days in a row", "[history]") {
    Library lib;
    for (int d : {0, 1, 2, 5, 6, 7, 8, 12}) {
        lib.play(4, kNov2 + d * kDay + 20 * kHour);
        lib.play(4, kNov2 + d * kDay + 21 * kHour);  // two plays the same day are one day
    }
    const auto s = lib.history.longestStreak({kNov2, kNov2 + 30 * kDay});
    CHECK(s.days == 4);
    CHECK(s.first == "2026-11-07");
    CHECK(s.last == "2026-11-10");

    // Inside a shorter period the run is cut at its edge.
    const auto cut = lib.history.longestStreak({kNov2 + 6 * kDay, kNov2 + 30 * kDay});
    CHECK(cut.days == 3);
    CHECK(cut.first == "2026-11-08");

    // A tie goes to the latest run: Nov 2-4 and Nov 7-9 (Nov 10 is outside).
    const auto tie = lib.history.longestStreak({kNov2, kNov2 + 8 * kDay});
    CHECK(tie.days == 3);
    CHECK(tie.first == "2026-11-07");
    const auto none = lib.history.longestStreak({0, 10});
    CHECK(none.days == 0);
    CHECK(none.first.empty());
}

TEST_CASE("Streak days follow the day modifier", "[history]") {
    Library lib;
    History tokyo(lib.db, "+9 hours");
    lib.play(4, kNov2 + 20 * kHour);  // 20:00 UTC on Nov 2 = 05:00 on Nov 3 at +9
    CHECK(tokyo.longestStreak({0, kNov2 + kDay}).first == "2026-11-03");
    CHECK(tokyo.listeningByHour({0, kNov2 + kDay})[5] == 100'000);
}

TEST_CASE("Listening time by hour of day", "[history]") {
    Library lib;
    lib.play(4, kNov2 + 20 * kHour + 59 * 60, 200'000);  // 20:59: counted where it started
    lib.play(4, kNov2 + kDay + 20 * kHour, 100'000);
    lib.play(1, kNov2 + 0 * kHour + 1, 150'000);
    const auto h = lib.history.listeningByHour({kNov2, kNov2 + 2 * kDay});
    CHECK(h[20] == 300'000);
    CHECK(h[0] == 150'000);
    CHECK(h[21] == 0);
}

TEST_CASE("Listening time by day of the week, Monday first", "[history]") {
    Library lib;
    lib.play(4, kNov2 + 10 * kHour, 200'000);            // Monday Nov 2
    lib.play(4, kNov2 + 6 * kDay + 23 * kHour, 100'000); // Sunday Nov 8, 23:00
    lib.play(1, kNov2 + 7 * kDay + 1, 150'000);          // the next Monday
    const auto w = lib.history.listeningByWeekday({kNov2, kNov2 + 8 * kDay});
    CHECK(w[0] == 350'000);
    CHECK(w[6] == 100'000);
    CHECK(w[3] == 0);
}

TEST_CASE("Top artists, albums and tracks rank by plays, then listening time", "[history]") {
    Library lib;
    lib.play(4, kNov2 + 1, 200'000);
    lib.play(4, kNov2 + 2, 200'000);
    lib.play(1, kNov2 + 3, 150'000);
    lib.play(2, kNov2 + 4, 240'000);
    lib.play(5, kNov2 + 5, 160'000);
    lib.play(6, kNov2 + 6, 180'000);  // a missing file still counts in stats

    const Period all{0, kNov2 + kDay};
    const auto artists = lib.history.topArtists(all, 10);
    REQUIRE(artists.size() == 2);
    CHECK(artists[0].name == "Halden");
    CHECK(artists[0].plays == 4);
    CHECK(artists[1].name == "Rostropovich");
    CHECK(artists[1].listeningMs == 390'000);

    const auto albums = lib.history.topAlbums(all, 1);
    REQUIRE(albums.size() == 1);
    CHECK(albums[0].title == "Low Tide");
    CHECK(albums[0].artist == "Halden");
    CHECK(albums[0].plays == 4);

    const auto tracks = lib.history.topTracks(all, 3);
    REQUIRE(tracks.size() == 3);
    CHECK(tracks[0].id == 4);
    CHECK(tracks[0].plays == 2);
    CHECK(tracks[1].id == 2);  // one play each: the longer listen first
    CHECK(tracks[2].id == 6);
}

TEST_CASE("A work counts one listen per sitting with one recording", "[history]") {
    Library lib;
    // Morning: the whole suite (three movements back to back) = 1 listen.
    std::int64_t at = kNov2 + 8 * kHour;
    lib.play(1, at, 150'000);
    lib.play(2, at + 150, 240'000);
    lib.play(3, at + 390, 150'000);
    // A song, then the Prelude again from the same album = a new listen (the run was broken).
    lib.play(4, at + 600, 200'000);
    lib.play(1, at + 800, 150'000);
    // Evening: the other recording's Prelude = a new listen (another album), then album 1 again much later = a new one.
    lib.play(5, kNov2 + 18 * kHour, 160'000);
    lib.play(2, kNov2 + 22 * kHour, 240'000);
    // A pause of 5 minutes between movements still continues the listen.
    lib.play(3, kNov2 + 22 * kHour + 240 + 300, 150'000);

    const auto works = lib.history.topWorks({0, kNov2 + kDay}, 5);
    REQUIRE(works.size() == 1);
    CHECK(works[0].title == "Cello Suite No. 1");
    CHECK(works[0].catalog == "BWV 1007");
    CHECK(works[0].composer == "Johann Sebastian Bach");
    CHECK(works[0].listens == 4);
    CHECK(works[0].plays == 7);
    CHECK(works[0].listeningMs == 150'000 + 240'000 + 150'000 + 150'000 + 160'000 + 240'000 + 150'000);
    CHECK(works[0].albumId == 1);  // the recording heard most: 6 of the 7 plays
    CHECK(works[0].artHash == "hash1");
    // In the evening hour only the other recording (no cover) was heard.
    const auto evening = lib.history.topWorks({kNov2 + 18 * kHour, kNov2 + 19 * kHour}, 5);
    REQUIRE(evening.size() == 1);
    CHECK(evening[0].albumId == 2);
    CHECK(evening[0].artHash.empty());

    // Inside a period that starts mid-listen, the first play in it opens a listen.
    const auto late = lib.history.topWorks({kNov2 + 22 * kHour + 100, kNov2 + kDay}, 5);
    REQUIRE(late.size() == 1);
    CHECK(late[0].listens == 1);
    CHECK(late[0].plays == 1);
}

TEST_CASE("A genre tag is split into its genres", "[history]") {
    using V = std::vector<std::string>;
    CHECK(splitGenres("").empty());
    CHECK(splitGenres("Rock") == V{"Rock"});
    CHECK(splitGenres("Rock; Pop") == V{"Rock", "Pop"});
    CHECK(splitGenres("Rock / Pop") == V{"Rock", "Pop"});
    CHECK(splitGenres("R&B/Soul") == V{"R&B/Soul"});            // no spaces: one genre
    CHECK(splitGenres("Classical, Baroque") == V{"Classical, Baroque"});
    CHECK(splitGenres(" ; Jazz ;; jazz ; ") == V{"Jazz"});     // empty parts and repeats dropped
}

TEST_CASE("Genres rank by listening time, merging spellings and sharing time", "[history]") {
    Library lib;
    lib.db.exec("UPDATE tracks SET genre = 'Classical' WHERE id IN (1, 2, 3);"
                "UPDATE tracks SET genre = 'Rock; Pop' WHERE id = 4;"
                "UPDATE tracks SET genre = 'rock ' WHERE id = 5;"
                "UPDATE tracks SET genre = '' WHERE id = 6;");
    lib.play(1, kNov2 + 1, 300'000);
    lib.play(2, kNov2 + 2, 100'000);
    lib.play(4, kNov2 + 3, 200'001);  // shared by Rock and Pop: 100,001 and 100,000
    lib.play(5, kNov2 + 4, 50'000);   // "rock " is Rock too
    lib.play(6, kNov2 + 5, 10'000);
    lib.play(4, kNov2 + 7 * kDay, 999'999);  // outside the period

    const auto g = lib.history.topGenres({kNov2, kNov2 + kDay}, 10);
    REQUIRE(g.size() == 4);
    CHECK(g[0].name == "Classical");
    CHECK(g[0].plays == 2);
    CHECK(g[0].listeningMs == 400'000);
    CHECK(g[1].name == "Rock");  // the spelling heard most: "Rock" from "Rock; Pop"
    CHECK(g[1].plays == 2);
    CHECK(g[1].listeningMs == 150'001);
    CHECK(g[2].name == "Pop");
    CHECK(g[2].plays == 1);
    CHECK(g[2].listeningMs == 100'000);
    CHECK(g[3].name.empty());  // no genre tag
    CHECK(g[3].listeningMs == 10'000);

    std::int64_t sum = 0;
    for (const auto& x : g) sum += x.listeningMs;
    CHECK(sum == lib.history.totals({kNov2, kNov2 + kDay}).listeningMs);  // the shares add up to the total

    CHECK(lib.history.topGenres({kNov2, kNov2 + kDay}, 2).size() == 2);
    CHECK(lib.history.topGenres({0, 10}, 5).empty());
}

TEST_CASE("An hour range narrows every stat to plays started in those hours", "[history]") {
    Library lib;
    lib.db.exec("UPDATE tracks SET genre = 'Classical' WHERE id IN (1, 2); UPDATE tracks SET genre = 'Rock' WHERE id = 4;");
    lib.play(1, kNov2 + 7 * kHour + 59 * 60, 150'000);  // 07:59: morning
    lib.play(2, kNov2 + 8 * kHour, 240'000);            // 08:00
    lib.play(4, kNov2 + 20 * kHour, 200'000);           // 20:00
    lib.play(4, kNov2 + kDay + 20 * kHour + 30 * 60, 200'000);
    lib.play(5, kNov2 + kDay + 21 * kHour, 160'000);

    Period evening{kNov2, kNov2 + 2 * kDay, 18, 23};
    const auto t = lib.history.totals(evening);
    CHECK(t.plays == 3);
    CHECK(t.listeningMs == 560'000);
    CHECK(t.artists == 1);
    CHECK(t.newArtists == 0);  // not computed inside an hour range
    CHECK(t.days == 2);
    REQUIRE(lib.history.topArtists(evening, 5).size() == 1);
    CHECK(lib.history.topArtists(evening, 5)[0].name == "Halden");
    CHECK(lib.history.topTracks(evening, 5).at(0).id == 4);
    CHECK(lib.history.topGenres(evening, 5).at(0).name == "Rock");
    const auto hours = lib.history.listeningByHour(evening);
    CHECK(hours[20] == 400'000);
    CHECK(hours[8] == 0);

    Period eight{kNov2, kNov2 + 2 * kDay, 8, 8};  // one hour
    CHECK(lib.history.totals(eight).plays == 1);
    CHECK(lib.history.topTracks(eight, 5).at(0).id == 2);
    CHECK(lib.history.topWorks(eight, 5).at(0).listens == 1);

    Period none{kNov2, kNov2 + 2 * kDay, 2, 4};
    CHECK(lib.history.totals(none).plays == 0);
    CHECK(lib.history.topAlbums(none, 5).empty());

    Period lateNight{kNov2, kNov2 + 2 * kDay, 20, 7};  // wraps past midnight: 20:00 to 07:59
    CHECK(lib.history.totals(lateNight).plays == 4);   // 07:59, 20:00, 20:30, 21:00 (not 08:00)
    CHECK(lib.history.listeningByHour(lateNight)[8] == 0);
    CHECK(lib.history.listeningByHour(lateNight)[7] == 150'000);

    Period invalid{kNov2, kNov2 + 2 * kDay, 9, 24};  // not an hour: ignored
    CHECK(lib.history.totals(invalid).plays == 5);
}

TEST_CASE("Listening time per day", "[history]") {
    Library lib;
    lib.play(4, kNov2 + 1 * kHour, 100'000);
    lib.play(4, kNov2 + 2 * kHour, 50'000);
    lib.play(1, kNov2 + 3 * kDay, 70'000);
    const auto days = lib.history.listeningByDay({kNov2, kNov2 + 7 * kDay});
    REQUIRE(days.size() == 2);
    CHECK(days[0].day == "2026-11-02");
    CHECK(days[0].listeningMs == 150'000);
    CHECK(days[1].day == "2026-11-05");
    CHECK(days[1].listeningMs == 70'000);
    CHECK(lib.history.listeningByDay({kNov2, kNov2 + 7 * kDay, 1, 2}).size() == 1);  // 1-2 AM: only Nov 2
}
