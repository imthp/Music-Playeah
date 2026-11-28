// For You and "Continue with similar music" (milestone 9, SPEC §9, D20, D92): seeds from plays and likes, scoring, the split into
// "In your library" / "Discover", the offline page, and the autoplay picker. Last.fm's answers are made by hand: no network.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <set>
#include <string>

#include "core/lastfm/discovery.hpp"
#include "core/library/database.hpp"
#include "core/library/suggest.hpp"

using namespace mp::core::library;
using namespace mp::core::library::suggest;
using mp::core::lastfm::SimilarArtist;
using mp::core::lastfm::SimilarTrack;

namespace {

constexpr std::int64_t kDay = 86400;
constexpr std::int64_t kNow = 1'800'000'000;

struct TempDb {
    std::filesystem::path file;
    std::unique_ptr<Database> db;
    TempDb() {
        static std::atomic<int> n{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        file = std::filesystem::temp_directory_path() / ("mp_suggest_test_" + std::to_string(stamp) + "_" + std::to_string(n++) + ".db");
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

// Albums and tracks:
//   1 Low Tide       Halden        Ambient    tracks 1 "Salt Glass", 2 "Coldframe"
//   2 Night Shift    The Lanterns  Rock       tracks 3 "Rock & Roll", 4 "Streetlight"
//   3 Undertow       Vesper        Ambient    tracks 5 "Undertow", 6 "Drift"
//   4 Blue Hour      Kora          Jazz       tracks 7 "Blue Hour", 8 "Low Light"
//   5 Cello Suites   Rostropovich  Classical  tracks 9, 10, 11: Bach, work 1 (movements 1-3)
//   6 Partitas       Perlman       Classical  tracks 12, 13: Bach, work 2 (movements 1-2)
void library(Database& db) {
    db.exec(R"sql(
INSERT INTO artists(id, name, name_key, sort_name) VALUES (1, 'Halden', 'halden', 'Halden'), (2, 'The Lanterns', 'the lanterns', 'Lanterns'),
  (3, 'Vesper', 'vesper', 'Vesper'), (4, 'Kora', 'kora', 'Kora'), (5, 'Rostropovich', 'rostropovich', 'Rostropovich'),
  (6, 'Perlman', 'perlman', 'Perlman'), (7, 'Bach', 'bach', 'Bach');
INSERT INTO albums(id, title, album_artist, sort_key, year) VALUES (1, 'Low Tide', 'Halden', 'a1', 2010), (2, 'Night Shift', 'The Lanterns', 'a2', 2012),
  (3, 'Undertow', 'Vesper', 'a3', 2011), (4, 'Blue Hour', 'Kora', 'a4', 2015), (5, 'Cello Suites', 'Rostropovich', 'a5', 1995),
  (6, 'Partitas', 'Perlman', 'a6', 1997);
INSERT INTO works(id, composer_id, title, sort_key, work_key) VALUES (1, 7, 'Cello Suite No. 1', 'w1', 'k1'), (2, 7, 'Partita No. 2', 'w2', 'k2');
INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, artist_id, album, album_id, duration_ms, genre, composer, work_id, movement_no, year) VALUES
  (1,  '/1.flac',  1, 1, 1, 'Salt Glass',   'Halden', 1, 'Low Tide', 1, 200000, 'Ambient', '', NULL, 0, 2010),
  (2,  '/2.flac',  1, 1, 1, 'Coldframe',    'Halden', 1, 'Low Tide', 1, 180000, 'Ambient', '', NULL, 0, 2010),
  (3,  '/3.flac',  1, 1, 1, 'Rock & Roll',  'The Lanterns', 2, 'Night Shift', 2, 190000, 'Rock', '', NULL, 0, 2012),
  (4,  '/4.flac',  1, 1, 1, 'Streetlight',  'The Lanterns', 2, 'Night Shift', 2, 190000, 'Rock', '', NULL, 0, 2012),
  (5,  '/5.flac',  1, 1, 1, 'Undertow',     'Vesper', 3, 'Undertow', 3, 210000, 'Ambient', '', NULL, 0, 2011),
  (6,  '/6.flac',  1, 1, 1, 'Drift',        'Vesper', 3, 'Undertow', 3, 210000, 'Ambient', '', NULL, 0, 2011),
  (7,  '/7.flac',  1, 1, 1, 'Blue Hour',    'Kora', 4, 'Blue Hour', 4, 300000, 'Jazz', '', NULL, 0, 2015),
  (8,  '/8.flac',  1, 1, 1, 'Low Light',    'Kora', 4, 'Blue Hour', 4, 300000, 'Jazz', '', NULL, 0, 2015),
  (9,  '/9.flac',  1, 1, 1, 'Prelude',      'Rostropovich', 5, 'Cello Suites', 5, 150000, 'Classical', 'Bach', 1, 1, 1995),
  (10, '/10.flac', 1, 1, 1, 'Allemande',    'Rostropovich', 5, 'Cello Suites', 5, 240000, 'Classical', 'Bach', 1, 2, 1995),
  (11, '/11.flac', 1, 1, 1, 'Courante',     'Rostropovich', 5, 'Cello Suites', 5, 170000, 'Classical', 'Bach', 1, 3, 1995),
  (12, '/12.flac', 1, 1, 1, 'Allemanda',    'Perlman', 6, 'Partitas', 6, 250000, 'Classical', 'Bach', 2, 1, 1997),
  (13, '/13.flac', 1, 1, 1, 'Corrente',     'Perlman', 6, 'Partitas', 6, 180000, 'Classical', 'Bach', 2, 2, 1997);
)sql");
}

void play(Database& db, std::int64_t track, std::int64_t at) {
    auto s = db.prepare("INSERT INTO plays(track_id, started_at, played_ms, completed) VALUES (?1, ?2, 100000, 1)");
    s.bind(1, track).bind(2, at);
    s.run();
}

// Halden: 5 plays of "Salt Glass" in the last 30 days (the busiest seed). The Lanterns: 2 plays 40 days ago.
void listening(Database& db) {
    for (int i = 0; i < 5; ++i) play(db, 1, kNow - (10 + i) * kDay);
    play(db, 3, kNow - 40 * kDay);
    play(db, 4, kNow - 41 * kDay);
}

SimilarArtist sim(const std::string& name, double match) { return SimilarArtist{name, match, ""}; }

std::vector<ArtistSimilarity> lastfmSays() {
    return {{"Halden", 1.0, {sim("Vesper", 0.9), sim("Stranger", 0.8), sim("Kora", 0.6), sim("The Lanterns", 0.3)}},
            {"The Lanterns", 0.4, {sim("Kora", 0.5), sim("Stranger", 0.4), sim("Vesper", 0.2), sim("Halden", 0.9)}}};
}

}  // namespace

TEST_CASE("suggest: seeds come from what was played and liked", "[suggest]") {
    TempDb t;
    library(*t.db);
    listening(*t.db);
    const Seeds seeds = loadSeeds(*t.db, kNow);
    REQUIRE(seeds.artists.size() == 2);
    CHECK(seeds.artists[0].name == "Halden");
    CHECK(seeds.artists[0].plays == 5);
    CHECK(seeds.artists[0].weight == Catch::Approx(1.0));
    CHECK(seeds.artists[1].name == "The Lanterns");
    CHECK(seeds.artists[1].weight == Catch::Approx(0.4));  // 2 of 5
    REQUIRE(seeds.tracks.size() == 3);
    CHECK(seeds.tracks[0].title == "Salt Glass");
    CHECK(seeds.tracks[0].weight == Catch::Approx(1.0));
    CHECK_FALSE(seeds.empty());
}

TEST_CASE("suggest: plays older than 90 days are not seeds, and an empty history has none", "[suggest]") {
    TempDb t;
    library(*t.db);
    CHECK(loadSeeds(*t.db, kNow).empty());
    play(*t.db, 7, kNow - 91 * kDay);
    CHECK(loadSeeds(*t.db, kNow).empty());
    play(*t.db, 7, kNow - 89 * kDay);
    const Seeds s = loadSeeds(*t.db, kNow);
    REQUIRE(s.artists.size() == 1);
    CHECK(s.artists[0].name == "Kora");
}

TEST_CASE("suggest: likes are strong seeds", "[suggest]") {
    TempDb t;
    library(*t.db);
    listening(*t.db);
    // Kora was never played; a liked track, a liked album and a liked artist make it a seed all the same.
    t.db->exec("INSERT INTO likes(kind, ref_id, liked_at) VALUES ('track', 7, 1), ('album', 4, 2), ('artist', 4, 3)");
    const Seeds seeds = loadSeeds(*t.db, kNow);
    REQUIRE(seeds.artists.size() == 3);
    CHECK(seeds.artists[0].name == "Kora");
    // 0 plays + liked artist 1.5 + one liked track 0.5 + one liked album 0.5
    CHECK(seeds.artists[0].weight == Catch::Approx(2.5));
    CHECK(seeds.artists[0].likes == 3);
    bool liked = false;
    for (const auto& s : seeds.tracks) {
        if (s.title == "Blue Hour") {
            liked = true;
            CHECK(s.weight == Catch::Approx(1.5));
        }
    }
    CHECK(liked);
}

TEST_CASE("suggest: plays read back from Last.fm and external plays count as seeds", "[suggest]") {
    TempDb t;
    library(*t.db);
    t.db->exec(
        "INSERT INTO external_plays(artist, title, artist_key, title_key, played_at) VALUES "
        "('Stranger', 'Song A', 'stranger', 'song a', " + std::to_string(kNow - kDay) + "), "
        "('Stranger', 'Song B', 'stranger', 'song b', " + std::to_string(kNow - 2 * kDay) + ")");
    const Seeds seeds = loadSeeds(*t.db, kNow);
    REQUIRE(seeds.artists.size() == 1);
    CHECK(seeds.artists[0].name == "Stranger");
    CHECK(seeds.artists[0].plays == 2);
}

TEST_CASE("suggest: at most ten artists and twenty tracks, heaviest first", "[suggest]") {
    TempDb t;
    library(*t.db);
    for (int i = 0; i < 15; ++i) {
        const std::string name = "Band " + std::to_string(i);
        for (int k = 0; k <= i; ++k) {
            t.db->exec("INSERT INTO external_plays(artist, title, artist_key, title_key, played_at) VALUES ('" + name + "', 'T" + std::to_string(k) +
                       "', 'band " + std::to_string(i) + "', 't" + std::to_string(k) + "', " + std::to_string(kNow - (1 + k) * 60) + ")");
        }
    }
    const Seeds seeds = loadSeeds(*t.db, kNow);
    CHECK(seeds.artists.size() == 10);
    CHECK(seeds.artists[0].name == "Band 14");
    CHECK(seeds.tracks.size() == 20);
}

TEST_CASE("suggest: scoring adds seed weight times match, and drops seeds", "[suggest]") {
    TempDb t;
    library(*t.db);
    listening(*t.db);
    const Seeds seeds = loadSeeds(*t.db, kNow);
    const auto c = scoreArtists(lastfmSays(), seeds);
    // The seeds themselves (Halden, The Lanterns) are gone; "the lanterns" and "Lanterns" are one key.
    REQUIRE(c.size() == 3);
    CHECK(c[0].name == "Vesper");
    CHECK(c[0].score == Catch::Approx(1.0 * 0.9 + 0.4 * 0.2));
    CHECK(c[0].because == "Halden");
    CHECK(c[1].name == "Stranger");
    CHECK(c[1].score == Catch::Approx(1.0 * 0.8 + 0.4 * 0.4));
    CHECK(c[2].name == "Kora");
    CHECK(c[2].score == Catch::Approx(1.0 * 0.6 + 0.4 * 0.5));

    const std::vector<TrackSimilarity> trackSets = {{"Halden", "Salt Glass", 1.0, {SimilarTrack{"Vesper", "Undertow", 0.7}, SimilarTrack{"Halden", "Salt Glass", 1.0}}},
                                                    {"The Lanterns", "Rock & Roll", 0.4, {SimilarTrack{"Vesper", "Undertow", 0.5}}}};
    const auto tracks = scoreTracks(trackSets, seeds);
    REQUIRE(tracks.size() == 1);  // the seed song is gone
    CHECK(tracks[0].title == "Undertow");
    CHECK(tracks[0].score == Catch::Approx(0.7 + 0.4 * 0.5));
    CHECK(tracks[0].because == "Halden");
}

TEST_CASE("suggest: For You splits into your library and Discover", "[suggest]") {
    TempDb t;
    library(*t.db);
    listening(*t.db);
    const Seeds seeds = loadSeeds(*t.db, kNow);
    const auto cands = scoreArtists(lastfmSays(), seeds);
    const ForYou page = buildForYou(*t.db, seeds, cands, {}, kNow);
    CHECK_FALSE(page.offline);
    CHECK_FALSE(page.noSeeds);
    REQUIRE(page.albums.size() == 2);
    CHECK(page.albums[0].title == "Undertow");
    CHECK(page.albums[0].artist == "Vesper");
    CHECK(page.albums[0].because == "Similar to Halden");
    CHECK(page.albums[1].title == "Blue Hour");
    REQUIRE(page.discover.size() == 1);
    CHECK(page.discover[0].name == "Stranger");
    CHECK(page.discover[0].because == "Because you play Halden");
    CHECK(page.discover[0].url == "https://www.last.fm/music/Stranger");
    CHECK(page.tracks.empty());
}

TEST_CASE("suggest: In your library holds only what was not played for 30+ days", "[suggest]") {
    TempDb t;
    library(*t.db);
    listening(*t.db);
    const Seeds seeds = loadSeeds(*t.db, kNow);  // from the listening above: Vesper and Kora are not seeds
    play(*t.db, 5, kNow - 29 * kDay);  // Vesper's album was played 29 days ago
    play(*t.db, 7, kNow - 31 * kDay);  // Kora's 31 days ago
    const ForYou page = buildForYou(*t.db, seeds, scoreArtists(lastfmSays(), seeds), {}, kNow);
    REQUIRE(page.albums.size() == 1);
    CHECK(page.albums[0].title == "Blue Hour");
    // An owned artist whose albums are all too fresh does not land in Discover either.
    REQUIRE(page.discover.size() == 1);
    CHECK(page.discover[0].name == "Stranger");
}

TEST_CASE("suggest: limits, and at most two albums of one artist, the least recently played first", "[suggest]") {
    TempDb t;
    library(*t.db);
    t.db->exec(R"sql(
INSERT INTO albums(id, title, album_artist, sort_key) VALUES (7, 'Second', 'Vesper', 'a7'), (8, 'Third', 'Vesper', 'a8'), (9, 'Fourth', 'Vesper', 'a9');
INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, artist_id, album, album_id) VALUES
  (21, '/21.flac', 1, 1, 1, 'S1', 'Vesper', 3, 'Second', 7), (22, '/22.flac', 1, 1, 1, 'T1', 'Vesper', 3, 'Third', 8), (23, '/23.flac', 1, 1, 1, 'F1', 'Vesper', 3, 'Fourth', 9);
)sql");
    play(*t.db, 5, kNow - 200 * kDay);  // Undertow: played, long ago
    play(*t.db, 21, kNow - 100 * kDay);
    // Third and Fourth were never played.
    Seeds seeds;
    seeds.artists.push_back({"Halden", "halden", 1.0, 1, 0});
    const std::vector<ArtistSimilarity> sets = {{"Halden", 1.0, {sim("Vesper", 0.9)}}};
    ForYouLimits limits;
    const ForYou page = buildForYou(*t.db, seeds, scoreArtists(sets, seeds), {}, kNow, limits);
    REQUIRE(page.albums.size() == 2);
    CHECK(page.albums[0].title == "Third");   // never played comes first (ties: by id)
    CHECK(page.albums[1].title == "Fourth");
    limits.albumsPerArtist = 4;
    limits.albums = 3;
    const ForYou more = buildForYou(*t.db, seeds, scoreArtists(sets, seeds), {}, kNow, limits);
    CHECK(more.albums.size() == 3);
    CHECK(more.albums[2].title == "Undertow");  // played 200 days ago: before "Second", played 100 days ago
}

TEST_CASE("suggest: similar tracks you own, a whole work for a movement", "[suggest]") {
    TempDb t;
    library(*t.db);
    Seeds seeds;
    seeds.artists.push_back({"Halden", "halden", 1.0, 1, 0});
    const std::vector<TrackCandidate> tracks = {{"Rostropovich", "Allemande", 0.9, "Halden"},   // a movement of a work in the library
                                                {"Rostropovich", "Courante", 0.8, "Halden"},    // another movement: the same work, once
                                                {"Vesper", "Drift", 0.7, "Halden"},             // a single track
                                                {"Stranger", "Not Owned", 0.6, "Halden"}};
    const ForYou page = buildForYou(*t.db, seeds, {}, tracks, kNow);
    REQUIRE(page.tracks.size() == 2);
    CHECK(page.tracks[0].workId == 1);
    CHECK(page.tracks[0].trackId == 9);  // the first movement stands for the work
    CHECK(page.tracks[0].because == "Similar to Halden");
    CHECK(page.tracks[1].workId == 0);
    CHECK(page.tracks[1].trackId == 6);
    // A track played in the last 30 days is not suggested.
    play(*t.db, 6, kNow - 3 * kDay);
    CHECK(buildForYou(*t.db, seeds, {}, tracks, kNow).tracks.size() == 1);
}

TEST_CASE("suggest: nothing played yet", "[suggest]") {
    TempDb t;
    library(*t.db);
    const Seeds seeds = loadSeeds(*t.db, kNow);
    const ForYou online = buildForYou(*t.db, seeds, {}, {}, kNow);
    CHECK(online.noSeeds);
    CHECK(online.albums.empty());
    const ForYou offline = buildOfflineForYou(*t.db, seeds, kNow);
    CHECK(offline.noSeeds);
    CHECK(offline.offline);
    CHECK(offline.albums.empty());
}

TEST_CASE("suggest: the offline page uses genre and artist", "[suggest]") {
    TempDb t;
    library(*t.db);
    listening(*t.db);
    play(*t.db, 7, kNow - 5 * kDay);  // Kora's album is fresh
    const Seeds seeds = loadSeeds(*t.db, kNow);
    const ForYou page = buildOfflineForYou(*t.db, seeds, kNow);
    CHECK(page.offline);
    CHECK(page.discover.empty());
    // Halden's own album was played 10 days ago: out. Vesper shares Halden's genre. The Lanterns' album last played 40 days ago.
    std::set<std::string> titles;
    for (const auto& a : page.albums) titles.insert(a.title);
    CHECK(titles.count("Low Tide") == 0);
    CHECK(titles.count("Undertow") == 1);
    CHECK(titles.count("Night Shift") == 1);   // more from a seed (The Lanterns)
    CHECK(titles.count("Blue Hour") == 0);
    CHECK(titles.count("Cello Suites") == 0);
    for (const auto& a : page.albums) {
        if (a.title == "Undertow") CHECK(a.because == "Same genre as Halden (Ambient)");
        if (a.title == "Night Shift") CHECK(a.because == "More from The Lanterns");
    }
    // Songs played before and left alone: "Rock & Roll" (40 days), not "Salt Glass" (10 days).
    REQUIRE_FALSE(page.tracks.empty());
    for (const auto& tr : page.tracks) CHECK(tr.title != "Salt Glass");
}

// ---- autoplay ---------------------------------------------------------------------------------------------------------------

namespace {

std::string artistOf(Database& db, std::int64_t trackId) {
    auto s = db.prepare("SELECT artist FROM v_tracks WHERE id = ?1");
    s.bind(1, trackId);
    return s.step() ? s.getText(0) : std::string();
}

AutoplayContext context(std::vector<std::int64_t> recent, std::uint64_t seed = 7) {
    AutoplayContext c;
    c.recentTrackIds = std::move(recent);
    c.now = kNow;
    c.wanted = 3;
    c.seed = seed;
    return c;
}

}  // namespace

TEST_CASE("autoplay: the seed artists are the recent tracks' artists, newest weighing most", "[autoplay]") {
    TempDb t;
    library(*t.db);
    const auto seeds = autoplaySeedArtists(*t.db, {1, 3, 2});
    REQUIRE(seeds.size() == 2);
    CHECK(seeds[0].first == "Halden");
    CHECK(seeds[0].second == Catch::Approx(1.0 + 0.75 * 0.75));  // tracks 1 and 2, the third in line
    CHECK(seeds[1].first == "The Lanterns");
    CHECK(seeds[1].second == Catch::Approx(0.75));
    CHECK(autoplaySeedArtists(*t.db, {}).empty());
    CHECK(autoplaySeedArtists(*t.db, {999}).empty());
}

TEST_CASE("autoplay: picks similar artists from the library, never the same artist twice in a row", "[autoplay]") {
    TempDb t;
    library(*t.db);
    const std::vector<ArtistSimilarity> similar = {{"Halden", 1.0, {sim("Vesper", 0.9), sim("Kora", 0.5), sim("Stranger", 0.9)}}};
    for (std::uint64_t seed = 1; seed <= 20; ++seed) {
        const auto picks = pickAutoplay(*t.db, context({1}, seed), similar);
        REQUIRE_FALSE(picks.empty());
        CHECK(picks.size() <= 3);
        std::string previous = "Halden";  // the artist that just played
        std::set<std::int64_t> seen;
        for (const auto& p : picks) {
            const std::string artist = artistOf(*t.db, p.trackId);
            CHECK(artist != previous);
            previous = artist;
            CHECK(p.trackId != 1);
            CHECK(seen.insert(p.trackId).second);
            CHECK(p.label.rfind("Autoplay", 0) == 0);
        }
    }
    const auto picks = pickAutoplay(*t.db, context({1}), similar);
    REQUIRE_FALSE(picks.empty());
    CHECK(picks[0].label == "Autoplay · similar to Halden");
}

TEST_CASE("autoplay: the same seed gives the same picks", "[autoplay]") {
    TempDb t;
    library(*t.db);
    const std::vector<ArtistSimilarity> similar = {{"Halden", 1.0, {sim("Vesper", 0.9), sim("Kora", 0.9), sim("The Lanterns", 0.9)}}};
    const auto a = pickAutoplay(*t.db, context({1}, 42), similar);
    const auto b = pickAutoplay(*t.db, context({1}, 42), similar);
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) CHECK(a[i].trackId == b[i].trackId);
    // A different seed eventually gives a different order.
    bool differs = false;
    for (std::uint64_t seed = 1; seed <= 30 && !differs; ++seed) {
        const auto c = pickAutoplay(*t.db, context({1}, seed), similar);
        for (std::size_t i = 0; i < std::min(a.size(), c.size()); ++i) differs = differs || a[i].trackId != c[i].trackId;
    }
    CHECK(differs);
}

TEST_CASE("autoplay: nothing played in the last 24 hours, and not the tracks just heard", "[autoplay]") {
    TempDb t;
    library(*t.db);
    const std::vector<ArtistSimilarity> similar = {{"Halden", 1.0, {sim("Vesper", 0.9)}}};
    play(*t.db, 5, kNow - 3600);        // Undertow an hour ago
    play(*t.db, 6, kNow - 23 * 3600);   // Drift 23 hours ago
    for (std::uint64_t seed = 1; seed <= 10; ++seed) {
        for (const auto& p : pickAutoplay(*t.db, context({1}, seed), similar)) {
            CHECK(p.trackId != 5);
            CHECK(p.trackId != 6);
        }
    }
    // 25 hours ago is fine again.
    t.db->exec("UPDATE plays SET started_at = " + std::to_string(kNow - 25 * 3600) + " WHERE track_id = 6");
    bool drift = false;
    for (std::uint64_t seed = 1; seed <= 30; ++seed) {
        for (const auto& p : pickAutoplay(*t.db, context({1}, seed), similar)) drift = drift || p.trackId == 6;
    }
    CHECK(drift);
}

TEST_CASE("autoplay: classical music comes as whole works", "[autoplay]") {
    TempDb t;
    library(*t.db);
    // Offline (nothing from Last.fm): a Bach recording was just heard, so the other Bach work in the library fits.
    for (std::uint64_t seed = 1; seed <= 10; ++seed) {
        const auto picks = pickAutoplay(*t.db, context({12}, seed), {});
        REQUIRE_FALSE(picks.empty());
        std::set<std::int64_t> works;
        for (const auto& p : picks) {
            CHECK(p.workId != 0);                    // only works, never a single movement
            CHECK(works.insert(p.workId).second);
            CHECK(p.workId != 2);                    // not the work that is playing
            CHECK(p.trackId == 9);                   // the first movement
        }
    }
    // A movement of the work played in the last 24 hours rules out the whole work.
    play(*t.db, 10, kNow - 100);
    CHECK(pickAutoplay(*t.db, context({12}), {}).empty());
}

TEST_CASE("autoplay: without Last.fm it falls back to composer, genre, artist and year", "[autoplay]") {
    TempDb t;
    library(*t.db);
    // Recent: Halden (Ambient, 2010). Offline: Vesper (the same genre, 2011) and Halden's other track fit; Rock and Jazz do not.
    std::set<std::int64_t> allowed = {5, 6};  // Halden's own other track is excluded as "same artist twice in a row"
    for (std::uint64_t seed = 1; seed <= 10; ++seed) {
        const auto picks = pickAutoplay(*t.db, context({1}, seed), {});
        REQUIRE_FALSE(picks.empty());
        for (const auto& p : picks) {
            const std::string artist = artistOf(*t.db, p.trackId);
            CHECK((artist == "Vesper" || artist == "Halden"));
            CHECK(p.label == "Autoplay · similar to Halden");
        }
        CHECK(allowed.count(picks[0].trackId) == 1);
    }
}

TEST_CASE("autoplay: a library of one artist bends the rule instead of stopping", "[autoplay]") {
    TempDb t;
    t.db->exec(R"sql(
INSERT INTO artists(id, name, name_key, sort_name) VALUES (1, 'Solo', 'solo', 'Solo');
INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, artist_id, genre) VALUES
  (1, '/1', 1, 1, 1, 'One', 'Solo', 1, 'Folk'), (2, '/2', 1, 1, 1, 'Two', 'Solo', 1, 'Folk');
)sql");
    const auto picks = pickAutoplay(*t.db, context({1}), {});
    REQUIRE(picks.size() == 1);
    CHECK(picks[0].trackId == 2);
}

TEST_CASE("autoplay: nothing to go on", "[autoplay]") {
    TempDb t;
    library(*t.db);
    CHECK(pickAutoplay(*t.db, context({}), {}).empty());
    CHECK(pickAutoplay(*t.db, context({999}), {}).empty());
    // A rock track with no similar anything and nothing in the library sharing its genre: nothing to add.
    TempDb u;
    u.db->exec(R"sql(
INSERT INTO artists(id, name, name_key, sort_name) VALUES (1, 'A', 'a', 'A'), (2, 'B', 'b', 'B');
INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, artist_id, genre) VALUES
  (1, '/1', 1, 1, 1, 'One', 'A', 1, 'Rock'), (2, '/2', 1, 1, 1, 'Two', 'B', 2, 'Jazz');
)sql");
    CHECK(pickAutoplay(*u.db, context({1}), {}).empty());
}

TEST_CASE("autoplay: missing files are never picked", "[autoplay]") {
    TempDb t;
    library(*t.db);
    t.db->exec("UPDATE tracks SET missing_since = 5 WHERE artist = 'Vesper'");
    const std::vector<ArtistSimilarity> similar = {{"Halden", 1.0, {sim("Vesper", 0.9), sim("Kora", 0.5)}}};
    for (std::uint64_t seed = 1; seed <= 10; ++seed) {
        for (const auto& p : pickAutoplay(*t.db, context({1}, seed), similar)) CHECK(artistOf(*t.db, p.trackId) != "Vesper");
    }
}
