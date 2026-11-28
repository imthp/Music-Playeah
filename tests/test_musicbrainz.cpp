// MusicBrainz answers, matching and diffing (milestone 7a). The JSON below is shaped like the real web service's
// answers (https://musicbrainz.org/doc/MusicBrainz_API) but written by hand: no network in the tests.
#include <catch2/catch_test_macros.hpp>

#include "core/library/library.hpp"
#include "core/library/musicbrainz.hpp"
#include "core/library/overrides.hpp"
#include "core/library/release_match.hpp"
#include "core/library/scanner.hpp"
#include "library_fixtures.hpp"

using namespace mp::core::library;
using namespace mp::test;
namespace mb = mp::core::library::musicbrainz;

namespace {

const char* kSearch = R"json({
  "created": "2026-11-27T20:00:00.000Z", "count": 2, "offset": 0,
  "releases": [
    {"id": "11111111-1111-1111-1111-111111111111", "score": 100, "title": "Bach: Cello Suites",
     "artist-credit": [{"name": "Pablo Casals", "joinphrase": "", "artist": {"id": "a1", "name": "Pablo Casals"}}],
     "release-group": {"id": "22222222-2222-2222-2222-222222222222"},
     "date": "1939-06-02", "country": "XW", "track-count": 3,
     "label-info": [{"label": {"name": "EMI"}}],
     "media": [{"format": "CD", "disc-count": 1, "track-count": 3}]},
    {"id": "33333333-3333-3333-3333-333333333333", "score": 88, "title": "Cello Suites",
     "artist-credit": [{"name": "Casals", "joinphrase": " & ", "artist": {"name": "Pablo Casals"}},
                       {"name": "Friends", "joinphrase": ""}],
     "date": "2005", "track-count": 6, "media": [{"format": "Digital Media", "track-count": 3}, {"track-count": 3}]},
    {"score": 50, "title": "no id: dropped"}
  ]})json";

const char* kRelease = R"json({
  "id": "11111111-1111-1111-1111-111111111111", "title": "Bach: Cello Suites",
  "artist-credit": [{"name": "Pablo Casals", "joinphrase": "", "artist": {"name": "Pablo Casals"}}],
  "date": "1939-06", "country": "XW",
  "release-group": {"id": "22222222-2222-2222-2222-222222222222"},
  "label-info": [{"label": {"name": "EMI"}}],
  "media": [{"position": 1, "format": "CD", "track-count": 3, "tracks": [
     {"id": "t1", "position": 1, "number": "1", "title": "Suite No. 1 in G major, BWV 1007: Prélude", "length": 140000,
      "artist-credit": [{"name": "Pablo Casals", "joinphrase": ""}],
      "recording": {"id": "r1", "title": "Prelude", "length": 141000,
        "relations": [{"type": "performance", "work": {"id": "w1", "title": "Cello Suite No. 1 in G major, BWV 1007: I. Prélude",
            "relations": [{"type": "composer", "artist": {"name": "Johann Sebastian Bach"}},
                          {"type": "lyricist", "artist": {"name": "Nobody"}}]}}]}},
     {"id": "t2", "position": 2, "title": "Allemande", "length": null, "recording": {"id": "r2", "title": "Allemande", "length": 200000}},
     {"id": "t3", "position": 3, "title": "Courante", "length": 130000, "recording": {"id": "r3", "title": "Courante"}}
  ]}]})json";

Release makeRelease() {
    auto r = mb::parseRelease(kRelease);
    REQUIRE(r.has_value());
    return *r;
}

LibraryAlbum albumOf(std::initializer_list<LibraryTrack> tracks, const char* title = "Bach: Cello Suites", const char* artist = "Pablo Casals") {
    LibraryAlbum a;
    a.id = 1;
    a.title = title;
    a.albumArtist = artist;
    a.tracks = tracks;
    return a;
}

}  // namespace

TEST_CASE("musicbrainz: requests are built safely", "[musicbrainz]") {
    CHECK(mb::searchQuery("Bach: \"Cello\" Suites", "Pablo Casals") == "release:(bach cello suites) AND artist:(pablo casals)");
    CHECK(mb::searchQuery("Bach, J.S.: Works for Lute Vol.2", "G\xC3\xB6ran S\xC3\xB6llscher") ==
          "release:(bach works for lute vol 2) AND artist:(g\xC3\xB6ran s\xC3\xB6llscher)");
    CHECK(mb::searchQuery("Hits", "Various Artists") == "release:(hits)");
    CHECK(mb::searchQuery("Hits", "") == "release:(hits)");
    CHECK(mb::searchQuery("...", "") == "release:\"...\"");
    const std::string path = mb::searchPath("release:\"A b\" AND artist:\"Ü\"", 10);
    CHECK(path == "/ws/2/release/?query=release%3A%22A%20b%22%20AND%20artist%3A%22%C3%9C%22&limit=10&fmt=json");
    CHECK(mb::searchPath("x", 1000).find("limit=25") != std::string::npos);
    CHECK(mb::isMbid("11111111-1111-1111-1111-111111111111"));
    CHECK_FALSE(mb::isMbid("../../etc/passwd"));
    CHECK_FALSE(mb::isMbid(""));
    CHECK(mb::releasePath("11111111-1111-1111-1111-111111111111").rfind("/ws/2/release/11111111-1111-1111-1111-111111111111?inc=", 0) == 0);
    CHECK(mb::coverFrontUrl("abc", 700) == "https://coverartarchive.org/release/abc/front-1200");
    CHECK(mb::yearOfDate("1939-06-02") == 1939);
    CHECK(mb::yearOfDate("19") == 0);
    CHECK(mb::yearOfDate("n/a!") == 0);
}

TEST_CASE("musicbrainz: a search answer becomes releases without tracks", "[musicbrainz]") {
    const auto hits = mb::parseSearch(kSearch);
    REQUIRE(hits.size() == 2);  // the one without an id is dropped
    CHECK(hits[0].id == "11111111-1111-1111-1111-111111111111");
    CHECK(hits[0].title == "Bach: Cello Suites");
    CHECK(hits[0].artist == "Pablo Casals");
    CHECK(hits[0].year == 1939);
    CHECK(hits[0].label == "EMI");
    CHECK(hits[0].groupId == "22222222-2222-2222-2222-222222222222");
    CHECK(hits[0].trackCount == 3);
    CHECK(hits[0].score == 100);
    CHECK(hits[0].tracks.empty());
    CHECK(hits[1].artist == "Casals & Friends");  // name + joinphrase, in order
    CHECK(hits[1].discCount == 2);
    CHECK(hits[1].format == "Digital Media");

    CHECK(mb::parseSearch("").empty());
    CHECK(mb::parseSearch("not json").empty());
    CHECK(mb::parseSearch("[1,2]").empty());
    CHECK(mb::parseSearch(R"({"releases": 5})").empty());
}

TEST_CASE("musicbrainz: a release answer gives tracks, composer and work", "[musicbrainz]") {
    const Release r = makeRelease();
    CHECK(r.source == "musicbrainz");
    CHECK(r.year == 1939);
    CHECK(r.date == "1939-06");
    CHECK(r.trackCount == 3);
    CHECK(r.discCount == 1);
    REQUIRE(r.tracks.size() == 3);
    CHECK(r.tracks[0].title == "Suite No. 1 in G major, BWV 1007: Prélude");  // the release's title wins over the recording's
    CHECK(r.tracks[0].artist == "Pablo Casals");
    CHECK(r.tracks[0].composer == "Johann Sebastian Bach");  // only the composer relation, not the lyricist
    CHECK(r.tracks[0].work == "Cello Suite No. 1 in G major, BWV 1007: I. Prélude");
    CHECK(r.tracks[0].lengthMs == 140000);
    CHECK(r.tracks[0].id == "r1");
    CHECK(r.tracks[1].lengthMs == 200000);  // length null on the track: the recording's
    CHECK(r.tracks[1].composer.empty());
    CHECK(r.tracks[2].number == 3);

    CHECK_FALSE(mb::parseRelease("{}").has_value());
    CHECK_FALSE(mb::parseRelease("garbage").has_value());
    CHECK_FALSE(mb::parseRelease(R"({"id":"x","media":"oops"})").has_value());
}

TEST_CASE("musicbrainz: a two-disc release numbers its tracks per disc", "[musicbrainz]") {
    const auto r = mb::parseRelease(R"json({"id": "x", "title": "Two", "media": [
        {"position": 1, "tracks": [{"title": "a"}, {"title": "b"}]},
        {"position": 2, "tracks": [{"position": 1, "title": "c"}]}]})json");
    REQUIRE(r.has_value());
    REQUIRE(r->tracks.size() == 3);
    CHECK(r->tracks[1].disc == 1);
    CHECK(r->tracks[1].number == 2);  // no position given: counted
    CHECK(r->tracks[2].disc == 2);
    CHECK(r->tracks[2].number == 1);
    CHECK(r->discCount == 2);
}

TEST_CASE("musicbrainz: the cover list puts fronts first", "[musicbrainz]") {
    const auto images = mb::parseCoverList(R"json({"images": [
        {"image": "http://x/back.jpg", "front": false, "thumbnails": {"500": "http://x/back-500.jpg"}},
        {"image": "http://x/front.jpg", "front": true, "thumbnails": {"large": "http://x/front-large.jpg"}},
        {"front": true}]})json");
    REQUIRE(images.size() == 2);
    CHECK(images[0].url == "http://x/front.jpg");
    CHECK(images[0].thumbnail == "http://x/front-large.jpg");
    CHECK(images[1].thumbnail == "http://x/back-500.jpg");
    CHECK(mb::parseCoverList("{}").empty());
}

TEST_CASE("release matching: titles and ranking", "[musicbrainz][match]") {
    CHECK(titleSimilarity("Prélude (Live)", "prélude live") == 1.0);
    CHECK(titleSimilarity("Allemande", "Courante") == 0.0);
    CHECK(titleSimilarity("", "") == 1.0);
    CHECK(titleSimilarity("a", "") == 0.0);
    CHECK(titleSimilarity("Suite No. 1", "Suite No. 2") > 0.0);
    CHECK(titleSimilarity("Suite No. 1", "Suite No. 2") < 1.0);

    const auto hits = mb::parseSearch(kSearch);
    const auto album = albumOf({{1, "a", "", "", 1, 1, 0, 0}, {2, "b", "", "", 1, 2, 0, 0}, {3, "c", "", "", 1, 3, 0, 0}});
    CHECK(rankRelease(album, hits[0]) > rankRelease(album, hits[1]));
    CHECK(rankRelease(album, hits[0]) > 0.9);
}

TEST_CASE("release matching: tracks line up by position, by title when the counts differ", "[musicbrainz][match]") {
    const Release r = makeRelease();

    // Same count, same order: i-th with i-th even though the titles are junk.
    auto junk = albumOf({{10, "Track 1", "", "", 1, 1, 0, 140000}, {11, "Track 2", "", "", 1, 2, 0, 200500}, {12, "Track 3", "", "", 1, 3, 0, 131000}});
    auto a = alignTracks(junk, r);
    CHECK(a.releaseIndex == std::vector<int>{0, 1, 2});
    CHECK(a.matched == 3);
    CHECK(a.confidence > 0.5);

    // One track missing from the library, titles are right: matched by title, whatever the order.
    auto partial = albumOf({{20, "Courante", "", "", 1, 1, 0, 130000}, {21, "Allemande", "", "", 1, 2, 0, 200000}});
    a = alignTracks(partial, r);
    CHECK(a.releaseIndex == std::vector<int>{2, 1});
    CHECK(a.matched == 2);

    // Nothing in common: nothing matched, no confidence.
    auto other = albumOf({{30, "Zzz", "", "", 0, 0, 0, 1000}});
    a = alignTracks(other, r);
    CHECK(a.releaseIndex == std::vector<int>{-1});
    CHECK(a.confidence == 0.0);

    CHECK(alignTracks(albumOf({}), r).releaseIndex.empty());
}

TEST_CASE("release diff: only changes are listed, empty values are preselected", "[musicbrainz][match]") {
    const Release r = makeRelease();
    auto album = albumOf({{10, "prélude", "Casals", "", 0, 1, 0, 140000}, {11, "Allemande", "", "", 1, 2, 0, 200000}, {12, "Courante", "", "", 1, 3, 0, 130000}},
                         "bach cello suites", "");
    album.year = 0;
    const auto alignment = alignTracks(album, r);
    const Diff diff = buildDiff(album, r, alignment);

    auto find = [&](const char* field, std::int64_t trackId) -> const DiffRow* {
        for (const DiffRow& row : diff.rows) {
            if (row.field == field && row.trackId == trackId) {
                return &row;
            }
        }
        return nullptr;
    };
    const DiffRow* albumTitle = find("album", 0);
    REQUIRE(albumTitle != nullptr);
    CHECK(albumTitle->scope == DiffRow::Scope::Album);
    CHECK(albumTitle->proposed == "Bach: Cello Suites");
    CHECK_FALSE(albumTitle->selected);  // differs in more than case: the user decides
    REQUIRE(find("album_artist", 0) != nullptr);
    CHECK(find("album_artist", 0)->selected);  // fills an empty value
    REQUIRE(find("year", 0) != nullptr);
    CHECK(find("year", 0)->proposed == "1939");
    CHECK(find("year", 0)->selected);

    REQUIRE(find("title", 10) != nullptr);
    CHECK_FALSE(find("title", 10)->selected);        // "prélude" vs a longer title: more than case
    CHECK(find("title", 11) == nullptr);             // "Allemande" already right
    REQUIRE(find("artist", 10) != nullptr);          // "Casals" vs "Pablo Casals": a different spelling, proposed
    CHECK_FALSE(find("artist", 10)->selected);       // but not preselected: the file had a value
    CHECK(find("artist", 11) == nullptr);            // the release has no artist credit for track 2: nothing proposed
    CHECK(find("composer", 10) != nullptr);
    CHECK(find("composer", 10)->proposed == "Johann Sebastian Bach");
    CHECK(find("composer", 10)->selected);           // empty now
    CHECK(find("composer", 11) == nullptr);          // the release knows no composer for it: nothing proposed
    CHECK(find("disc_no", 10) != nullptr);           // 0 -> 1
    CHECK(find("track_no", 10) == nullptr);          // already 1
    CHECK(diff.unmatchedTracks.empty());
    CHECK(diff.unmatchedReleaseTracks == 0);
}

TEST_CASE("release diff: a composer credited as artist does not replace the performer", "[musicbrainz][match]") {
    Release r = makeRelease();
    r.artist = "Johann Sebastian Bach";
    for (ReleaseTrack& t : r.tracks) {
        t.artist = "Johann Sebastian Bach";
        t.composer = "Johann Sebastian Bach";
    }
    auto album = albumOf({{10, "Prélude", "Göran Söllscher", "", 1, 1, 0, 140000}, {11, "Allemande", "", "", 1, 2, 0, 200000}}, "Lute Works", "Göran Söllscher");
    const Diff diff = buildDiff(album, r, alignTracks(album, r));
    int artistRows = 0;
    bool emptyFilled = false;
    for (const DiffRow& row : diff.rows) {
        if (row.field == "album_artist") ++artistRows;
        if (row.field == "artist" && row.trackId == 10) ++artistRows;
        if (row.field == "artist" && row.trackId == 11) emptyFilled = true;
    }
    CHECK(artistRows == 0);   // the performer stays
    CHECK_FALSE(emptyFilled); // an empty artist is not filled with the composer either
}

TEST_CASE("release diff: chosen rows become corrections, album rows reach every track", "[musicbrainz][match]") {
    const Release r = makeRelease();
    auto album = albumOf({{10, "x", "", "", 1, 1, 0, 140000}, {11, "y", "", "", 1, 2, 0, 200000}, {12, "z", "", "", 1, 3, 0, 130000}});
    const Diff diff = buildDiff(album, r, alignTracks(album, r));
    int albumRow = -1;
    int titleRow = -1;
    for (int i = 0; i < static_cast<int>(diff.rows.size()); ++i) {
        if (diff.rows[static_cast<std::size_t>(i)].field == "year") {
            albumRow = i;
        }
        if (diff.rows[static_cast<std::size_t>(i)].field == "title" && diff.rows[static_cast<std::size_t>(i)].trackId == 11) {
            titleRow = i;
        }
    }
    REQUIRE(albumRow >= 0);
    REQUIRE(titleRow >= 0);
    const auto changes = toChanges(album, diff, {albumRow, titleRow, titleRow, 99, -1});  // duplicates and bad indexes ignored
    REQUIRE(changes.size() == 4);
    CHECK(changes[0].field == "year");
    CHECK(changes[0].trackId == 10);
    CHECK(changes[2].trackId == 12);
    CHECK(changes[3].field == "title");
    CHECK(changes[3].trackId == 11);
    CHECK(changes[3].value == "Allemande");
}

TEST_CASE("release diff: applying a release fixes a messy album end to end", "[musicbrainz][match][overrides]") {
    TempDir dir;
    const fs::path music = dir.path() / "music";
    fs::create_directories(music);
    Library lib(dir.path() / "app" / "library.db");
    REQUIRE(lib.addFolder(music).ok);
    for (int i = 1; i <= 3; ++i) {
        TagSpec t;
        t.title = std::string("track ") + std::to_string(i);
        t.artist = "casals";
        t.album = "bach cello suites";
        t.track = std::to_string(i);
        makeTrack(music / "x" / ("t" + std::to_string(i) + ".wav"), t, 44100 * (i + 1));  // lengths 2 s, 3 s, 4 s
    }
    Scanner scanner(lib.dbFile());
    scanAndWait(scanner);

    const auto albumId = lib.db().scalarInt("SELECT id FROM albums");
    const LibraryAlbum album = loadAlbum(lib.db(), albumId);
    REQUIRE(album.tracks.size() == 3);
    CHECK(album.title == "bach cello suites");

    const Release release = makeRelease();
    const Alignment alignment = alignTracks(album, release);
    CHECK(alignment.matched == 3);
    const Diff diff = buildDiff(album, release, alignment);
    std::vector<int> all;
    for (int i = 0; i < static_cast<int>(diff.rows.size()); ++i) {
        all.push_back(i);
    }
    Overrides overrides(lib.db());
    const auto out = overrides.apply(toChanges(album, diff, all), "musicbrainz", release.id);
    CHECK(out.written > 0);
    CHECK(out.rejected == 0);

    const LibraryAlbum after = loadAlbum(lib.db(), lib.db().scalarInt("SELECT id FROM albums"));
    CHECK(after.title == "Bach: Cello Suites");
    CHECK(after.albumArtist == "Pablo Casals");
    CHECK(after.year == 1939);
    REQUIRE(after.tracks.size() == 3);
    CHECK(after.tracks[0].title == "Suite No. 1 in G major, BWV 1007: Prélude");
    CHECK(after.tracks[0].composer == "Johann Sebastian Bach");
    CHECK(overrides.album(lib.db().scalarInt("SELECT id FROM albums")).sourceId == release.id);

    // The same release again changes nothing.
    const Diff again = buildDiff(after, release, alignTracks(after, release));
    CHECK(again.rows.empty());
}
