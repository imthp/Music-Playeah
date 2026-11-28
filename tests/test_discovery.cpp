// Last.fm for discovery (milestone 9, D92, D95): requests, the similar-artist / similar-track / artist-info / loved-tracks
// parsers, and the loved tracks <-> likes plumbing (apply, outbox). The JSON is shaped like the real service's answers but
// written by hand: no network in the tests.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

#include "core/lastfm/discovery.hpp"
#include "core/library/database.hpp"

using namespace mp::core::lastfm;
using mp::core::library::Database;

namespace {

struct TempDb {
    std::filesystem::path file;
    std::unique_ptr<Database> db;
    TempDb() {
        static std::atomic<int> n{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        file = std::filesystem::temp_directory_path() / ("mp_discovery_test_" + std::to_string(stamp) + "_" + std::to_string(n++) + ".db");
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

void fill(Database& db) {
    db.exec(R"sql(
INSERT INTO artists(id, name, name_key, sort_name) VALUES (1, 'Halden', 'halden', 'Halden'), (2, 'The Lanterns', 'the lanterns', 'Lanterns');
INSERT INTO albums(id, title, album_artist, sort_key) VALUES (1, 'Low Tide', 'Halden', 'a1'), (2, 'Night Shift', 'The Lanterns', 'a2');
INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, artist_id, album, album_id, duration_ms) VALUES
  (1, '/1.flac', 1, 1, 1, 'Salt Glass', 'Halden', 1, 'Low Tide', 1, 200000),
  (2, '/2.flac', 1, 1, 1, 'Coldframe', 'Halden', 1, 'Low Tide', 1, 180000),
  (3, '/3.flac', 1, 1, 1, 'Rock & Roll', 'The Lanterns', 2, 'Night Shift', 2, 190000);
)sql");
}

}  // namespace

TEST_CASE("discovery: requests carry the method, the key and the artist", "[discovery]") {
    const auto p = similarArtistsParams("KEY", "Earth, Wind & Fire", 500);
    CHECK(p[0] == std::pair<std::string, std::string>{"method", "artist.getSimilar"});
    const std::string url = getUrl(p);
    CHECK(url.find("artist=Earth%2C%20Wind%20%26%20Fire") != std::string::npos);
    CHECK(url.find("api_key=KEY") != std::string::npos);
    CHECK(url.find("limit=100") != std::string::npos);  // clamped
    CHECK(url.find("autocorrect=1") != std::string::npos);

    const std::string tracks = getUrl(similarTracksParams("KEY", "Halden", "Salt Glass"));
    CHECK(tracks.find("method=track.getSimilar") != std::string::npos);
    CHECK(tracks.find("track=Salt%20Glass") != std::string::npos);

    CHECK(getUrl(artistInfoParams("KEY", "Halden")).find("method=artist.getInfo") != std::string::npos);
    const std::string loved = getUrl(lovedTracksParams("KEY", "imthp", 0));
    CHECK(loved.find("page=1") != std::string::npos);  // page 0 becomes 1
    CHECK(loved.find("user=imthp") != std::string::npos);
}

TEST_CASE("discovery: love / unlove are signed POSTs with the session key", "[discovery]") {
    const auto love = loveParams("KEY", "SK", "Halden", "Salt Glass", true);
    const auto unlove = loveParams("KEY", "SK", "Halden", "Salt Glass", false);
    CHECK(love[0].second == "track.love");
    CHECK(unlove[0].second == "track.unlove");
    const std::string body = signedBody(love, "SECRET");
    CHECK(body.find("sk=SK") != std::string::npos);
    CHECK(body.find("api_sig=") != std::string::npos);
    CHECK(body.find("artist=Halden") != std::string::npos);
}

TEST_CASE("discovery: similar artists", "[discovery]") {
    const char* json = R"({"similarartists":{"artist":[
        {"name":"Vesper","mbid":"abc","match":"1","url":"x"},
        {"name":"Low Tide Club","match":"0.5"},
        {"name":"","match":"0.9"}],"@attr":{"artist":"Halden"}}})";
    const auto list = parseSimilarArtists(json);
    REQUIRE(list.has_value());
    REQUIRE(list->size() == 2);  // the nameless one is dropped
    CHECK((*list)[0].name == "Vesper");
    CHECK((*list)[0].match == 1.0);
    CHECK((*list)[0].mbid == "abc");
    CHECK((*list)[1].match == 0.5);

    // A single similar artist arrives as an object, not a list; match may be a number.
    const auto one = parseSimilarArtists(R"({"similarartists":{"artist":{"name":"Vesper","match":0.25}}})");
    REQUIRE(one.has_value());
    REQUIRE(one->size() == 1);
    CHECK((*one)[0].match == 0.25);

    // No similar artists is an answer, not an error.
    const auto none = parseSimilarArtists(R"({"similarartists":{"artist":[],"@attr":{"artist":"Nobody"}}})");
    REQUIRE(none.has_value());
    CHECK(none->empty());

    // An error answer and nonsense are not similar-artist answers.
    CHECK_FALSE(parseSimilarArtists(R"({"error":6,"message":"The artist you supplied could not be found"})").has_value());
    CHECK_FALSE(parseSimilarArtists("<html>").has_value());
    CHECK(parseError(R"({"error":6,"message":"x"})").code == 6);
}

TEST_CASE("discovery: similar tracks", "[discovery]") {
    const char* json = R"({"similartracks":{"track":[
        {"name":"Undertow","match":0.8,"artist":{"name":"Vesper","mbid":""}},
        {"name":"No Artist","match":0.7}],"@attr":{"artist":"Halden","track":"Salt Glass"}}})";
    const auto list = parseSimilarTracks(json);
    REQUIRE(list.has_value());
    REQUIRE(list->size() == 1);
    CHECK((*list)[0].artist == "Vesper");
    CHECK((*list)[0].title == "Undertow");
    CHECK((*list)[0].match == 0.8);
    CHECK_FALSE(parseSimilarTracks(R"({"similarartists":{}})").has_value());
}

TEST_CASE("discovery: Last.fm's bio text becomes plain text", "[discovery]") {
    CHECK(plainBio(R"(Halden is a duo from Bergen. <a href="https://www.last.fm/music/Halden">Read more on Last.fm</a>)") ==
          "Halden is a duo from Bergen.");
    CHECK(plainBio("Rock &amp; roll &quot;band&quot; &#39;s <b>bold</b>") == "Rock & roll \"band\" 's bold");
    CHECK(plainBio("&amp;lt;") == "&lt;");
    CHECK(plainBio("   ") == "");
    CHECK(plainBio("") == "");
}

TEST_CASE("discovery: artist.getInfo", "[discovery]") {
    const char* json = R"({"artist":{"name":"Halden","url":"https://www.last.fm/music/Halden",
        "bio":{"summary":"Halden is a duo. <a href=\"https://www.last.fm/music/Halden\">Read more on Last.fm</a>","content":"..."},
        "tags":{"tag":[{"name":"ambient"},{"name":"drone"}]}}})";
    const auto bio = parseArtistInfo(json);
    REQUIRE(bio.has_value());
    CHECK(bio->name == "Halden");
    CHECK(bio->summary == "Halden is a duo.");
    CHECK(bio->url == "https://www.last.fm/music/Halden");
    REQUIRE(bio->tags.size() == 2);
    CHECK(bio->tags[0] == "ambient");

    const auto empty = parseArtistInfo(R"({"artist":{"name":"X","bio":{"summary":""}}})");
    REQUIRE(empty.has_value());
    CHECK(empty->summary.empty());
    CHECK_FALSE(parseArtistInfo(R"({"error":6,"message":"no"})").has_value());
}

TEST_CASE("discovery: loved tracks page", "[discovery]") {
    const char* json = R"({"lovedtracks":{"track":[
        {"name":"Salt Glass","artist":{"name":"Halden","mbid":""},"date":{"uts":"1700000000","#text":"x"}},
        {"name":"Gone","artist":{"name":"Nobody"}}],
        "@attr":{"user":"imthp","page":"2","perPage":"200","totalPages":"3","total":"450"}}})";
    const auto page = parseLovedTracks(json);
    REQUIRE(page.has_value());
    CHECK(page->page == 2);
    CHECK(page->totalPages == 3);
    CHECK(page->total == 450);
    REQUIRE(page->entries.size() == 2);
    CHECK(page->entries[0].lovedAt == 1700000000);
    CHECK(page->entries[1].lovedAt == 0);

    const auto single = parseLovedTracks(R"({"lovedtracks":{"track":{"name":"A","artist":{"name":"B"}},"@attr":{"page":"1","totalPages":"1","total":"1"}}})");
    REQUIRE(single.has_value());
    CHECK(single->entries.size() == 1);
    const auto none = parseLovedTracks(R"({"lovedtracks":{"@attr":{"page":"1","totalPages":"0","total":"0"}}})");
    REQUIRE(none.has_value());
    CHECK(none->entries.empty());
    CHECK(none->totalPages == 1);
    CHECK_FALSE(parseLovedTracks("{}").has_value());
}

TEST_CASE("discovery: loved tracks become likes, never the other way", "[discovery]") {
    TempDb t;
    fill(*t.db);
    t.db->exec("INSERT INTO likes(kind, ref_id, liked_at) VALUES ('track', 2, 5)");
    const TrackMatcher matcher(*t.db);
    const std::vector<LovedEntry> loved = {{"Halden", "Salt Glass", 1000}, {"Halden", "Coldframe", 2000}, {"Stranger", "Unknown Song", 3000},
                                           {"The Lanterns", "Rock and Roll", 0}};
    const auto counts = applyLoved(*t.db, matcher, loved, 99);
    CHECK(counts.matched == 3);
    CHECK(counts.already == 1);   // Coldframe was liked already
    CHECK(counts.unmatched == 1);
    CHECK(t.db->scalarInt("SELECT liked_at FROM likes WHERE kind = 'track' AND ref_id = 1") == 1000);  // Last.fm's date
    CHECK(t.db->scalarInt("SELECT liked_at FROM likes WHERE kind = 'track' AND ref_id = 2") == 5);     // the existing like stays
    CHECK(t.db->scalarInt("SELECT liked_at FROM likes WHERE kind = 'track' AND ref_id = 3") == 99);    // no date: now
    // Again: nothing changes.
    const auto again = applyLoved(*t.db, matcher, loved, 200);
    CHECK(again.matched == 3);
    CHECK(again.already == 3);
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM likes") == 3);
    // A like Last.fm does not have is kept.
    t.db->exec("DELETE FROM likes WHERE ref_id = 1");
    applyLoved(*t.db, matcher, {}, 300);
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM likes") == 2);
}

TEST_CASE("discovery: the love outbox keeps only the newest wish per song", "[discovery]") {
    TempDb t;
    fill(*t.db);
    enqueueLove(*t.db, "Halden", "Salt Glass", true, 10);
    enqueueLove(*t.db, "Halden", "Coldframe", true, 11);
    enqueueLove(*t.db, "Halden", "Salt Glass", false, 12);  // liked, then unliked before it was sent
    auto list = pendingLoves(*t.db);
    REQUIRE(list.size() == 2);
    CHECK(pendingLoveCount(*t.db) == 2);
    CHECK(list[0].track == "Coldframe");
    CHECK(list[0].love);
    CHECK(list[1].track == "Salt Glass");
    CHECK_FALSE(list[1].love);
    notePendingLoveFailed(*t.db, list[0].id);
    CHECK(pendingLoves(*t.db)[0].attempts == 1);
    removePendingLove(*t.db, list[0].id);
    CHECK(pendingLoveCount(*t.db) == 1);
    CHECK(pendingLoves(*t.db, 0).empty());
}

TEST_CASE("discovery: sending all likes, and a track's names", "[discovery]") {
    TempDb t;
    fill(*t.db);
    t.db->exec("INSERT INTO likes(kind, ref_id, liked_at) VALUES ('track', 1, 1), ('track', 3, 2), ('album', 1, 3)");
    CHECK(enqueueAllLikedTracks(*t.db, 50) == 2);
    CHECK(enqueueAllLikedTracks(*t.db, 60) == 2);  // again: still two rows, not four
    CHECK(pendingLoveCount(*t.db) == 2);
    const auto names = trackNames(*t.db, 3);
    REQUIRE(names.has_value());
    CHECK(names->first == "The Lanterns");
    CHECK(names->second == "Rock & Roll");
    // A correction counts: the effective tags are what Last.fm hears.
    t.db->exec("INSERT INTO tag_overrides(track_id, field, value, source, updated_at) VALUES (3, 'title', 'Rock and Roll', 'manual', 1)");
    CHECK(trackNames(*t.db, 3)->second == "Rock and Roll");
    CHECK_FALSE(trackNames(*t.db, 99).has_value());
}
