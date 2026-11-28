// Milestone 7b: performers from MusicBrainz, Discogs answers, artist splitting, works merged / split by hand, MusicBrainz
// collections, composer suggestions. JSON is hand-written in the shape of the real services' answers: no network here.
#include <catch2/catch_test_macros.hpp>

#include "core/library/artist_split.hpp"
#include "core/library/composer_suggest.hpp"
#include "core/library/discogs.hpp"
#include "core/library/library.hpp"
#include "core/library/likes.hpp"
#include "core/library/musicbrainz.hpp"
#include "core/library/overrides.hpp"
#include "core/library/release_match.hpp"
#include "core/library/scanner.hpp"
#include "core/library/work_edits.hpp"
#include "core/library/works.hpp"
#include "library_fixtures.hpp"

using namespace mp::core::library;
using namespace mp::test;
namespace mb = mp::core::library::musicbrainz;
namespace dg = mp::core::library::discogs;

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
    Database& db() { return lib.db(); }
    std::int64_t one(const std::string& sql) { return lib.db().scalarInt(sql); }
    std::string text(const std::string& sql) {
        Statement s = lib.db().prepare(sql);
        return s.step() ? s.getText(0) : std::string();
    }
    std::vector<std::string> texts(const std::string& sql) {
        std::vector<std::string> out;
        Statement s = lib.db().prepare(sql);
        while (s.step()) out.push_back(s.getText(0));
        return out;
    }
    std::int64_t albumId(const std::string& title) { return one("SELECT id FROM albums WHERE title = '" + title + "'"); }
    std::int64_t workId(const std::string& title) { return one("SELECT id FROM works WHERE title = '" + title + "'"); }
    std::int64_t workOfAlbum(const std::string& album) {
        return one("SELECT MIN(t.work_id) FROM tracks t JOIN albums a ON a.id = t.album_id WHERE a.title = '" + album + "'");
    }
    std::int64_t worksOfAlbum(const std::string& album) {
        return one("SELECT COUNT(DISTINCT t.work_id) FROM tracks t JOIN albums a ON a.id = t.album_id WHERE a.title = '" + album + "'");
    }

    // A recording of a work: `movements` tracks with a WORK tag, by `composer`, on album `album` by `artist`.
    void recording(const std::string& album, const std::string& artist, const std::string& composer, const std::string& work,
                   int movements, const std::string& folder = "") {
        for (int i = 1; i <= movements; ++i) {
            TagSpec t;
            t.title = work + ": Movement " + std::to_string(i);
            t.artist = artist;
            t.album = album;
            t.composer = composer;
            t.work = work;
            t.movementNumber = std::to_string(i);
            t.track = std::to_string(i);
            std::string dir = folder.empty() ? album : folder;
            for (char& c : dir) {
                if (std::string("<>:\"/\\|?*").find(c) != std::string::npos) c = '_';  // Windows-safe folder name
            }
            makeTrack(music / dir / (work.substr(0, 3) + std::to_string(i) + ".wav"), t);
        }
    }
    void song(const std::string& album, const std::string& artist, const std::string& title, int n, const std::string& albumArtist = "") {
        TagSpec t;
        t.title = title;
        t.artist = artist;
        t.albumArtist = albumArtist;
        t.album = album;
        t.track = std::to_string(n);
        makeTrack(music / album / (title + ".wav"), t);
    }
};

const char* kClassicalRelease = R"json({
  "id": "44444444-4444-4444-4444-444444444444", "title": "Violin Concertos",
  "artist-credit": [{"name": "Johann Sebastian Bach", "joinphrase": "", "artist": {"name": "Johann Sebastian Bach"}}],
  "date": "2003",
  "relations": [
    {"type": "conductor", "artist": {"name": "Jeffrey Kahane"}},
    {"type": "performing orchestra", "artist": {"name": "Los Angeles Chamber Orchestra"}}
  ],
  "media": [{"position": 1, "tracks": [
    {"position": 1, "title": "Violin Concerto in A minor, BWV 1041: I. Allegro moderato", "length": 200000,
     "artist-credit": [{"name": "Johann Sebastian Bach"}],
     "recording": {"id": "r1", "relations": [
        {"type": "instrument", "attributes": ["violin", "solo"], "artist": {"name": "Hilary Hahn"}},
        {"type": "producer", "artist": {"name": "Someone Else"}},
        {"type": "performance", "work": {"id": "55555555-5555-5555-5555-555555555551", "title": "BWV 1041: I.",
           "relations": [{"type": "composer", "artist": {"name": "Johann Sebastian Bach"}},
                         {"type": "parts", "direction": "backward",
                          "work": {"id": "66666666-6666-6666-6666-666666666666", "title": "Violin Concerto in A minor, BWV 1041"}}]}}]}},
    {"position": 2, "title": "Violin Concerto in A minor, BWV 1041: II. Andante", "length": 300000,
     "artist-credit": [{"name": "Johann Sebastian Bach"}],
     "recording": {"id": "r2", "relations": [
        {"type": "instrument", "attributes": ["violin"], "artist": {"name": "Hilary Hahn"}},
        {"type": "vocal", "attributes": [], "artist": {"name": "A Singer"}},
        {"type": "performance", "work": {"id": "55555555-5555-5555-5555-555555555552", "title": "BWV 1041: II.",
           "relations": [{"type": "composer", "artist": {"name": "Johann Sebastian Bach"}},
                         {"type": "parts", "direction": "backward",
                          "work": {"id": "66666666-6666-6666-6666-666666666666", "title": "Violin Concerto in A minor, BWV 1041"}},
                         {"type": "parts", "direction": "forward",
                          "work": {"id": "77777777-7777-7777-7777-777777777777", "title": "a child"}}]}}]}}
  ]}]})json";

}  // namespace

// ---- MusicBrainz performers ----------------------------------------------------------------------------------------

TEST_CASE("7b musicbrainz: performers, instruments and parent works are read", "[musicbrainz][7b]") {
    const auto r = mb::parseRelease(kClassicalRelease);
    REQUIRE(r.has_value());
    REQUIRE(r->credits.size() == 2);
    CHECK(r->credits[0] == ReleaseCredit{"Jeffrey Kahane", "conductor", ""});
    CHECK(r->credits[1] == ReleaseCredit{"Los Angeles Chamber Orchestra", "ensemble", ""});
    REQUIRE(r->tracks.size() == 2);
    REQUIRE(r->tracks[0].credits.size() == 1);  // the producer is not a performer
    CHECK(r->tracks[0].credits[0] == ReleaseCredit{"Hilary Hahn", "performer", "violin"});  // "solo" is not an instrument
    REQUIRE(r->tracks[1].credits.size() == 2);
    CHECK(r->tracks[1].credits[1] == ReleaseCredit{"A Singer", "performer", "vocals"});
    CHECK(r->tracks[0].workId == "55555555-5555-5555-5555-555555555551");
    REQUIRE(r->tracks[1].workParents.size() == 1);  // the forward "parts" is a child, not a parent
    CHECK(r->tracks[1].workParents[0].title == "Violin Concerto in A minor, BWV 1041");
    CHECK(r->artistNames == std::vector<std::string>{"Johann Sebastian Bach"});
}

TEST_CASE("7b musicbrainz: the performers are proposed as artist when the source names the composer", "[musicbrainz][7b]") {
    const auto r = mb::parseRelease(kClassicalRelease);
    REQUIRE(r.has_value());
    LibraryAlbum album;
    album.id = 1;
    album.title = "Violin Concertos";
    album.albumArtist = "Hahn";
    LibraryTrack a{1, "Violin Concerto in A minor, BWV 1041: I. Allegro moderato", "Hahn", "Johann Sebastian Bach", 1, 1, 0, 200000};
    LibraryTrack b{2, "Violin Concerto in A minor, BWV 1041: II. Andante", "", "Johann Sebastian Bach", 1, 2, 0, 300000};
    album.tracks = {a, b};
    const Alignment al = alignTracks(album, *r);
    const Diff diff = buildDiff(album, *r, al);

    auto find = [&](std::int64_t track, const std::string& field) -> const DiffRow* {
        for (const DiffRow& row : diff.rows) {
            if (row.trackId == track && row.field == field) return &row;
        }
        return nullptr;
    };
    const DiffRow* albumArtist = find(0, "album_artist");
    REQUIRE(albumArtist != nullptr);
    CHECK(albumArtist->proposed == "Los Angeles Chamber Orchestra; Jeffrey Kahane");  // release-level performers
    CHECK(albumArtist->fromPerformers);
    CHECK_FALSE(albumArtist->selected);  // "Hahn" is the user's: not preselected
    const DiffRow* first = find(1, "artist");
    REQUIRE(first != nullptr);
    CHECK(first->proposed == "Hilary Hahn");  // the track's own credits win over the release's
    const DiffRow* second = find(2, "artist");
    REQUIRE(second != nullptr);
    CHECK(second->proposed == "Hilary Hahn; A Singer");
    CHECK(second->selected);  // the file had no artist
    const DiffRow* credits = find(0, "credits");
    REQUIRE(credits != nullptr);
    CHECK(credits->proposed == "Hilary Hahn (violin), A Singer (vocals)");
    CHECK(credits->selected);
    // Nothing proposes the composer as artist.
    for (const DiffRow& row : diff.rows) {
        if (row.field == "artist" || row.field == "album_artist") CHECK(row.proposed != "Johann Sebastian Bach");
    }
    // The credits row is not a tag correction.
    std::vector<int> all;
    for (int i = 0; i < static_cast<int>(diff.rows.size()); ++i) all.push_back(i);
    for (const OverrideChange& c : toChanges(album, diff, all)) CHECK(c.field != "credits");
    const auto credited = creditChanges(album, *r, al);
    REQUIRE(credited.size() == 2);
    CHECK(credited[0].credits.size() == 1);
}

TEST_CASE("7b musicbrainz: performer text and summary", "[musicbrainz][7b]") {
    const std::vector<ReleaseCredit> c = {{"Conductor X", "conductor", ""}, {"Orchestra Y", "ensemble", ""},
                                          {"Soloist Z", "performer", "piano"}, {"Plain P", "performer", ""},
                                          {"soloist z", "performer", "harpsichord"}};
    CHECK(performerText(c) == "Soloist Z; Plain P; Orchestra Y; Conductor X");
    CHECK(performerText({}).empty());
    CHECK(creditsSummary(c, 2) == "Conductor X (conductor), Orchestra Y, +3 more");
}

TEST_CASE("7b musicbrainz: work lookups and the collection to show", "[musicbrainz][7b]") {
    const auto w = mb::parseWork(R"json({"id": "66666666-6666-6666-6666-666666666666", "title": "Concerto RV 269", "type": "Concerto",
      "aliases": [{"name": "La primavera", "locale": "it"}, {"name": "Spring", "locale": "en", "primary": true}],
      "relations": [
        {"type": "parts", "direction": "backward", "work": {"id": "88888888-8888-8888-8888-888888888888", "title": "Il cimento dell'armonia e dell'inventione, Op. 8"}},
        {"type": "parts", "direction": "backward", "work": {"id": "99999999-9999-9999-9999-999999999999", "title": "Le quattro stagioni"}},
        {"type": "composer", "artist": {"name": "Antonio Vivaldi"}}]})json");
    REQUIRE(w.has_value());
    CHECK(w->englishTitle == "Spring");
    CHECK(w->composer == "Antonio Vivaldi");
    REQUIRE(w->parents.size() == 2);
    const auto chosen = mb::chooseCollection(w->parents);
    REQUIRE(chosen.has_value());
    CHECK(chosen->title == "Le quattro stagioni");  // a named set over the opus
    CHECK_FALSE(mb::chooseCollection({}).has_value());
    CHECK_FALSE(mb::parseWork("{}").has_value());
    CHECK(mb::workPath("x").rfind("/ws/2/work/x?inc=", 0) == 0);
    CHECK(mb::workSearchPath("Concerto in F, RV 293", "Antonio Vivaldi").find("artist%3A%28antonio%20vivaldi%29") != std::string::npos);
    const auto hits = mb::parseWorkSearch(R"json({"works": [{"id": "66666666-6666-6666-6666-666666666666", "title": "A", "score": 97},
      {"id": "bad", "title": "B"}]})json");
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].score == 97);
}

// ---- Discogs --------------------------------------------------------------------------------------------------------

TEST_CASE("7b discogs: helpers", "[discogs][7b]") {
    CHECK(dg::cleanName("Glenn Gould (2)") == "Glenn Gould");
    CHECK(dg::cleanName("Bach*") == "Bach");
    CHECK(dg::cleanName("The (International) Noise Conspiracy") == "The (International) Noise Conspiracy");
    CHECK(dg::parseDuration("4:05") == 245000);
    CHECK(dg::parseDuration("1:02:03") == 3723000);
    CHECK(dg::parseDuration("") == 0);
    CHECK(dg::parseDuration("abc") == 0);
    CHECK(dg::roleOf("Violin") == std::pair<std::string, std::string>{"performer", "violin"});
    CHECK(dg::roleOf("Piano [Steinway]") == std::pair<std::string, std::string>{"performer", "piano"});
    CHECK(dg::roleOf("Composed By").first == "composer");
    CHECK(dg::roleOf("Conductor").first == "conductor");
    CHECK(dg::roleOf("Orchestra").first == "ensemble");
    CHECK(dg::roleOf("Recorded By").first.empty());
    CHECK(dg::roleOf("Liner Notes").first.empty());
    CHECK(dg::roleOf("Producer").first.empty());
    CHECK(dg::isReleaseId("12345"));
    CHECK_FALSE(dg::isReleaseId("12a"));
    CHECK_FALSE(dg::isReleaseId(""));
    CHECK(dg::searchPath("Goldberg Variations", "Glenn Gould") == "/database/search?type=release&release_title=Goldberg%20Variations&artist=Glenn%20Gould&per_page=15");
    CHECK(dg::searchPath("Hits", "Various Artists").find("artist=") == std::string::npos);
}

TEST_CASE("7b discogs: a search and a release become the common Release shape", "[discogs][7b]") {
    const auto hits = dg::parseSearch(R"json({"results": [
      {"id": 111, "type": "release", "title": "Glenn Gould - Goldberg Variations", "year": "1982", "country": "US",
       "label": ["CBS"], "format": ["CD", "Album"], "cover_image": "https://i.discogs.com/x.jpg"},
      {"id": 222, "type": "master", "title": "Glenn Gould - Goldberg"},
      {"id": "x", "title": "bad id"}]})json");
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].id == "111");
    CHECK(hits[0].artist == "Glenn Gould");
    CHECK(hits[0].title == "Goldberg Variations");
    CHECK(hits[0].year == 1982);
    CHECK(hits[0].label == "CBS");
    CHECK(hits[0].source == "discogs");

    const auto r = dg::parseRelease(R"json({"id": 111, "title": "Violin Concertos", "year": 2003,
      "artists": [{"name": "Hilary Hahn", "anv": "", "join": "&"}, {"name": "Jeffrey Kahane (2)", "join": ""}],
      "labels": [{"name": "Deutsche Grammophon"}], "formats": [{"name": "CD"}],
      "images": [{"type": "secondary", "uri": "https://i.discogs.com/b.jpg"}, {"type": "primary", "uri": "https://i.discogs.com/a.jpg"}],
      "extraartists": [{"name": "Johann Sebastian Bach", "role": "Composed By", "tracks": "1 to 3"},
                       {"name": "Los Angeles Chamber Orchestra", "role": "Orchestra", "tracks": ""},
                       {"name": "Engineer Joe", "role": "Recorded By", "tracks": ""},
                       {"name": "Igor Stravinsky", "role": "Composed By", "tracks": "4"}],
      "tracklist": [
        {"position": "", "type_": "heading", "title": "Concerto No. 1"},
        {"position": "", "type_": "index", "title": "Violin Concerto In A Minor, BWV 1041", "sub_tracks": [
          {"position": "1", "type_": "track", "title": "I. Allegro Moderato", "duration": "3:20"},
          {"position": "2", "type_": "track", "title": "II. Andante", "duration": "5:00"}]},
        {"position": "3", "type_": "track", "title": "Air", "duration": "4:00",
         "extraartists": [{"name": "Some Cellist", "role": "Cello, Viola"}]},
        {"position": "4", "type_": "track", "title": "Concerto", "duration": "",
         "artists": [{"name": "Hilary Hahn", "join": ""}]}
      ]})json");
    REQUIRE(r.has_value());
    CHECK(r->artist == "Hilary Hahn & Jeffrey Kahane");
    CHECK(r->artistNames == std::vector<std::string>{"Hilary Hahn", "Jeffrey Kahane"});
    CHECK(r->coverUrl == "https://i.discogs.com/a.jpg");
    REQUIRE(r->tracks.size() == 4);
    CHECK(r->tracks[0].title == "Violin Concerto In A Minor, BWV 1041: I. Allegro Moderato");
    CHECK(r->tracks[0].work == "Violin Concerto In A Minor, BWV 1041");
    CHECK(r->tracks[0].lengthMs == 200000);
    CHECK(r->tracks[0].number == 1);
    CHECK(r->tracks[3].number == 4);
    CHECK(r->tracks[0].composer == "Johann Sebastian Bach");
    CHECK(r->tracks[3].composer == "Igor Stravinsky");
    CHECK(r->tracks[0].artist == "Hilary Hahn & Jeffrey Kahane");  // the release's artists when the track has none
    CHECK(r->tracks[3].artist == "Hilary Hahn");
    REQUIRE(r->tracks[2].credits.size() == 3);
    CHECK(r->tracks[2].credits[0] == ReleaseCredit{"Some Cellist", "performer", "cello"});
    CHECK(r->tracks[2].credits[1] == ReleaseCredit{"Some Cellist", "performer", "viola"});
    CHECK(r->tracks[2].credits[2] == ReleaseCredit{"Los Angeles Chamber Orchestra", "ensemble", ""});
    CHECK(dg::parseRelease("{}") == std::nullopt);
    CHECK(dg::parseRelease("nonsense") == std::nullopt);
}

TEST_CASE("7b discogs: disc positions", "[discogs][7b]") {
    const auto r = dg::parseRelease(R"json({"id": 5, "title": "T", "tracklist": [
      {"position": "1-1", "title": "a"}, {"position": "1-2", "title": "b"}, {"position": "2-1", "title": "c"},
      {"position": "CD3-1", "title": "d"}]})json");
    REQUIRE(r.has_value());
    REQUIRE(r->tracks.size() == 4);
    CHECK(r->tracks[1].disc == 1);
    CHECK(r->tracks[1].number == 2);
    CHECK(r->tracks[2].disc == 2);
    CHECK(r->tracks[2].number == 1);
    CHECK(r->tracks[3].disc == 3);
    CHECK(r->discCount == 3);
}

// ---- credits from an online source -------------------------------------------------------------------------------

TEST_CASE("7b credits: stored as corrections, shown as credits and chips, undone with the album", "[overrides][7b]") {
    Env env;
    env.recording("Concertos", "Hahn", "Johann Sebastian Bach", "Violin Concerto", 2);
    env.scan();
    const auto album = env.albumId("Concertos");
    const auto tracks = env.texts("SELECT id FROM tracks ORDER BY id");
    REQUIRE(tracks.size() == 2);
    const std::int64_t t1 = std::stoll(tracks[0]);
    CHECK(env.overrides.applyCredits({{t1, {{"Hilary Hahn", "performer", "violin"}, {"LACO", "ensemble", ""}}}}, "musicbrainz", "rel") == 1);
    CHECK(env.one("SELECT COUNT(*) FROM credits WHERE source = 'musicbrainz'") == 2);
    CHECK(env.text("SELECT tag FROM album_tags WHERE kind = 'instrument'") == "violin");
    CHECK(env.one("SELECT COUNT(*) FROM artists WHERE name = 'Hilary Hahn'") == 1);
    // A rescan keeps them (they are corrections, not file credits).
    touchLater(env.music / "Concertos" / "Vio1.wav");
    env.scan();
    CHECK(env.one("SELECT COUNT(*) FROM credits WHERE source = 'musicbrainz'") == 2);
    CHECK(env.overrides.album(album).corrections >= 1);
    CHECK(env.overrides.revertAlbum(album) > 0);
    CHECK(env.one("SELECT COUNT(*) FROM credits WHERE source = 'musicbrainz'") == 0);
    CHECK(env.one("SELECT COUNT(*) FROM album_tags WHERE kind = 'instrument'") == 0);
}

// ---- artist splitting --------------------------------------------------------------------------------------------

TEST_CASE("7b artists: the split rules", "[artists][7b]") {
    const auto known = [](const std::string& k) { return k == "lorn" || k == "dolor" || k == "simon"; };
    using V = std::vector<std::string>;
    CHECK(splitArtistText("Lorn, Dolor", known) == V{"Lorn", "Dolor"});
    CHECK(splitArtistText("Lorn & Dolor", known) == V{"Lorn", "Dolor"});
    CHECK(splitArtistText("Earth, Wind & Fire", known) == V{"Earth, Wind & Fire"});
    CHECK(splitArtistText("Simon & Garfunkel", known) == V{"Simon & Garfunkel"});  // one part unknown: whole
    CHECK(splitArtistText("A; B", known) == V{"A", "B"});
    CHECK(splitArtistText("A / B", known) == V{"A", "B"});
    CHECK(splitArtistText("AC/DC", known) == V{"AC/DC"});
    CHECK(splitArtistText("A feat. B", known) == V{"A", "B"});
    CHECK(splitArtistText("A Feat. B", known) == V{"A", "B"});
    CHECK(splitArtistText("A (feat. B)", known) == V{"A", "B"});
    CHECK(splitArtistText("A ft. Lorn, Dolor", known) == V{"A", "Lorn", "Dolor"});
    CHECK(splitArtistText("A; a", known) == V{"A"});
    CHECK(splitArtistText("Various Artists", known) == V{"Various Artists"});
    CHECK(splitArtistText("  ", known).empty());
    const auto rule = [](const std::string& k) { return k == "earth, wind & fire" ? V{"Earth", "Wind", "Fire"} : V{}; };
    CHECK(splitArtistText("Earth, Wind & Fire", known, rule) == V{"Earth", "Wind", "Fire"});
}

TEST_CASE("7b artists: links for the parts, rules by hand, nothing for one artist", "[artists][7b]") {
    Env env;
    env.song("Solo One", "Lorn", "a", 1);
    env.song("Solo Two", "Dolor", "b", 1);
    env.song("Together", "Lorn, Dolor", "c", 1, "Lorn, Dolor");
    env.song("Band", "Earth, Wind & Fire", "d", 1);
    env.scan();
    const auto lorn = env.one("SELECT id FROM artists WHERE name = 'Lorn'");
    const auto together = env.albumId("Together");
    REQUIRE(lorn != 0);
    CHECK(env.one("SELECT COUNT(*) FROM album_artists WHERE album_id = " + std::to_string(together)) == 2);
    CHECK(env.one("SELECT COUNT(*) FROM credits WHERE role = 'artist' AND source = 'split' AND artist_id = " + std::to_string(lorn)) == 1);
    CHECK(env.one("SELECT COUNT(*) FROM album_artists a JOIN albums b ON b.id = a.album_id WHERE b.title = 'Band'") == 0);
    // The combined artist keeps its own row and page.
    CHECK(env.one("SELECT COUNT(*) FROM artists WHERE name = 'Lorn, Dolor'") == 1);

    // Keep it whole, by hand.
    setArtistSplit(env.db(), "Lorn, Dolor", {"Lorn, Dolor"}, "manual");
    CHECK(env.one("SELECT COUNT(*) FROM album_artists") == 0);
    CHECK(artistSplit(env.db(), "Lorn, Dolor").rule == "manual");
    // MusicBrainz does not overrule the user.
    setArtistSplit(env.db(), "lorn, dolor", {"Lorn", "Dolor"}, "musicbrainz");
    CHECK(env.one("SELECT COUNT(*) FROM album_artists") == 0);
    // Back to automatic.
    setArtistSplit(env.db(), "Lorn, Dolor", {}, "manual");
    CHECK(env.one("SELECT COUNT(*) FROM album_artists") == 2);
    CHECK(artistSplit(env.db(), "Lorn, Dolor").parts == std::vector<std::string>{"Lorn", "Dolor"});
    // A split that names a new person creates them; a rescan keeps the links.
    setArtistSplit(env.db(), "Earth, Wind & Fire", {"Earth", "Wind", "Fire"}, "manual");
    CHECK(env.one("SELECT COUNT(*) FROM artists WHERE name IN ('Earth', 'Wind', 'Fire')") == 3);
    touchLater(env.music / "Band" / "d.wav");
    env.scan();
    CHECK(env.one("SELECT COUNT(*) FROM album_artists") == 5);  // Together (2) and Band (3: its album artist comes from the track)
    CHECK(env.one("SELECT COUNT(*) FROM credits WHERE source = 'split' AND artist_id IN (SELECT id FROM artists WHERE name = 'Wind')") == 1);
}

// ---- works by hand -----------------------------------------------------------------------------------------------

TEST_CASE("7b works: merge, survives a rescan, unmerge", "[works][7b]") {
    Env env;
    env.recording("Ballet A", "Orchestra A", "Pyotr Tchaikovsky", "The Nutcracker", 2);
    env.recording("Ballet B", "Orchestra B", "Pyotr Tchaikovsky", "Nutcracker Suite", 2);
    env.scan();
    const auto a = env.workOfAlbum("Ballet A");
    const auto b = env.workOfAlbum("Ballet B");
    REQUIRE(a != 0);
    REQUIRE(b != 0);
    REQUIRE(a != b);
    {
        Likes likes(env.db());
        likes.set(LikeKind::Work, b, true, 1000);
    }
    REQUIRE(mergeWorks(env.db(), b, a));
    CHECK(env.workOfAlbum("Ballet B") == a);
    CHECK(env.one("SELECT COUNT(*) FROM works") == 1);
    CHECK(env.one("SELECT COUNT(*) FROM likes WHERE kind = 'work' AND ref_id = " + std::to_string(a)) == 1);  // the heart came along
    const auto state = workEditState(env.db(), a);
    REQUIRE(state.merged.size() == 1);
    CHECK(state.merged[0].title == "Nutcracker Suite");

    touchLater(env.music / "Ballet B" / "Nut1.wav");
    env.scan();
    CHECK(env.workOfAlbum("Ballet B") == env.workOfAlbum("Ballet A"));
    CHECK(env.one("SELECT COUNT(*) FROM works") == 1);

    REQUIRE(unmergeWork(env.db(), state.merged[0].key));
    CHECK(env.workOfAlbum("Ballet B") != env.workOfAlbum("Ballet A"));
    CHECK(env.one("SELECT COUNT(*) FROM works") == 2);
    CHECK_FALSE(mergeWorks(env.db(), a, a));
}

TEST_CASE("7b works: split a recording off, move one, take one out, reset", "[works][7b]") {
    Env env;
    env.recording("Suites One", "Player 1", "Johann Sebastian Bach", "Cello Suite No. 1", 3);
    env.recording("Suites Two", "Player 2", "Johann Sebastian Bach", "Cello Suite No. 1", 3);
    env.recording("Suites Three", "Player 3", "Johann Sebastian Bach", "Cello Suite No. 2", 2);
    env.scan();
    const auto w = env.workOfAlbum("Suites One");
    REQUIRE(w == env.workOfAlbum("Suites Two"));
    const auto two = env.albumId("Suites Two");

    const auto split = splitRecording(env.db(), w, two, "Cello Suite No. 1 (arranged)");
    REQUIRE(split > 0);
    CHECK(split != w);
    CHECK(env.workOfAlbum("Suites Two") == split);
    CHECK(env.worksOfAlbum("Suites Two") == 1);
    CHECK(env.text("SELECT title FROM works WHERE id = " + std::to_string(split)) == "Cello Suite No. 1 (arranged)");
    CHECK(workEditState(env.db(), split).madeByHand);
    // A rescan detects the album again: the split holds.
    touchLater(env.music / "Suites Two" / "Cel1.wav");
    env.scan();
    const auto splitAfter = env.workOfAlbum("Suites Two");
    CHECK(splitAfter != env.workOfAlbum("Suites One"));

    // Put it back.
    REQUIRE(resetWorkAssignments(env.db(), splitAfter));
    CHECK(env.workOfAlbum("Suites Two") == env.workOfAlbum("Suites One"));

    // Move "Suite No. 2" of album three into Suite No. 1, then take album three out of works altogether.
    const auto w2 = env.workOfAlbum("Suites Three");
    const auto w1 = env.workOfAlbum("Suites One");
    const auto three = env.albumId("Suites Three");
    CHECK(moveRecording(env.db(), w2, three, w1) == w1);
    CHECK(env.workOfAlbum("Suites Three") == w1);
    CHECK(workEditState(env.db(), w1).assignedTracks == 2);
    CHECK(detachRecording(env.db(), w1, three) == 0);
    CHECK(env.one("SELECT COUNT(*) FROM tracks t JOIN albums a ON a.id = t.album_id WHERE a.title = 'Suites Three' AND t.work_id IS NOT NULL") == 0);
    touchLater(env.music / "Suites Three" / "Cel1.wav");
    env.scan();
    CHECK(env.one("SELECT COUNT(*) FROM tracks t JOIN albums a ON a.id = t.album_id WHERE a.title = 'Suites Three' AND t.work_id IS NOT NULL") == 0);
}

// ---- MusicBrainz works and collections ---------------------------------------------------------------------------

TEST_CASE("7b collections: a link names the family, a release link merges one piece", "[works][7b]") {
    Env env;
    env.recording("Seasons A", "Ensemble A", "Antonio Vivaldi", "Concerto RV 269", 2);
    env.recording("Seasons B", "Ensemble B", "Antonio Vivaldi", "Concerto RV 315", 2);
    env.recording("Seasons C", "Ensemble C", "Antonio Vivaldi", "La Primavera", 2);
    env.scan();
    const auto spring = env.workOfAlbum("Seasons A");
    const auto summer = env.workOfAlbum("Seasons B");
    const auto primavera = env.workOfAlbum("Seasons C");
    REQUIRE(env.one("SELECT COUNT(*) FROM works") == 3);
    const std::string springKey = env.text("SELECT work_key FROM works WHERE id = " + std::to_string(spring));
    const std::string summerKey = env.text("SELECT work_key FROM works WHERE id = " + std::to_string(summer));
    const std::string primaveraKey = env.text("SELECT work_key FROM works WHERE id = " + std::to_string(primavera));

    WorkLink l{springKey, "a1111111-1111-1111-1111-111111111111", "Spring", "c1111111-1111-1111-1111-111111111111", "The Four Seasons", "release", true};
    storeWorkLink(env.db(), l);
    l.workKey = summerKey;
    l.mbid = "a2222222-2222-2222-2222-222222222222";
    storeWorkLink(env.db(), l);
    CHECK(env.text("SELECT family_label FROM works WHERE id = " + std::to_string(spring)) == "The Four Seasons");
    CHECK(env.text("SELECT family_key FROM works WHERE id = " + std::to_string(summer)) == "mb:c1111111-1111-1111-1111-111111111111");
    CHECK(workEditState(env.db(), spring).collectionTitle == "The Four Seasons");
    // A rescan keeps the family.
    touchLater(env.music / "Seasons A" / "Con1.wav");
    env.scan();
    CHECK(env.text("SELECT family_label FROM works WHERE work_key = '" + springKey + "'") == "The Four Seasons");

    // A search link does not merge; a release link to the same piece does.
    WorkLink p{primaveraKey, "a1111111-1111-1111-1111-111111111111", "Spring", "", "", "search", false};
    storeWorkLink(env.db(), p);
    CHECK(env.one("SELECT COUNT(*) FROM works") == 3);
    CHECK(pendingWorkLinks(env.db()).size() == 1);
    p.source = "release";
    storeWorkLink(env.db(), p);
    CHECK(env.one("SELECT COUNT(*) FROM works") == 2);
    CHECK(env.workOfAlbum("Seasons C") == env.workOfAlbum("Seasons A"));
    // A search link never replaces what a matched album said.
    WorkLink q = l;
    q.workKey = summerKey;
    q.source = "search";
    q.mbid = "b9999999-9999-9999-9999-999999999999";
    storeWorkLink(env.db(), q);
    CHECK(env.text("SELECT mbid FROM work_mb WHERE work_key = '" + summerKey + "'") == "a2222222-2222-2222-2222-222222222222");
}

TEST_CASE("7b collections: the piece of a library work from a matched release", "[works][7b]") {
    Env env;
    env.recording("Concertos", "Hahn", "Johann Sebastian Bach", "Violin Concerto in A minor, BWV 1041", 2);
    env.scan();
    const auto r = mb::parseRelease(kClassicalRelease);
    REQUIRE(r.has_value());
    const LibraryAlbum album = loadAlbum(env.db(), env.albumId("Concertos"));
    REQUIRE(album.tracks.size() == 2);
    CHECK(album.tracks[0].workId != 0);
    const auto links = linksFromRelease(env.db(), album, *r, {0, 1});
    REQUIRE(links.size() == 1);
    CHECK(links[0].mbid == "66666666-6666-6666-6666-666666666666");  // the parent both movements share
    CHECK(links[0].title == "Violin Concerto in A minor, BWV 1041");
    CHECK_FALSE(links[0].checked);
    // One track alone: its own work.
    const auto single = linksFromRelease(env.db(), album, *r, {0, -1});
    REQUIRE(single.size() == 1);
    CHECK(single[0].mbid == "55555555-5555-5555-5555-555555555551");
    const auto unlinked = unlinkedWorks(env.db(), {});
    REQUIRE(unlinked.size() == 1);
    CHECK(unlinked[0].composer == "Johann Sebastian Bach");
}

// ---- composer suggestions ----------------------------------------------------------------------------------------

TEST_CASE("7b composers: albums without one, and who it probably is", "[composers][7b]") {
    Env env;
    env.recording("Known Vivaldi", "Il Giardino", "Antonio Vivaldi", "Concerto in E, RV 269", 2);
    env.recording("Bach: Cello Suites", "Casals", "Johann Sebastian Bach", "Cello Suite No. 3, BWV 1009", 2, "known bach");
    env.recording("Unknown Concertos", "Il Pomo d'Oro", "", "Concerto in G minor, RV 315", 2);
    env.recording("Bach: Lute Suites", "Hopkinson Smith", "", "Lute Suite No. 1", 2);
    env.scan();
    const auto missing = albumsWithoutComposer(env.db());
    REQUIRE(missing.size() == 2);
    CHECK(missing[0].title == "Bach: Lute Suites");

    const auto v = suggestComposers(env.db(), env.albumId("Unknown Concertos"));
    REQUIRE(v.size() >= 2);
    CHECK(v[0].name == "Antonio Vivaldi");
    CHECK(v[0].reason == "catalog");
    CHECK(v.back().name == "Il Pomo d'Oro");
    CHECK(v.back().reason == "album_artist");

    const auto b = suggestComposers(env.db(), env.albumId("Bach: Lute Suites"));
    REQUIRE(!b.empty());
    CHECK(b[0].name == "Johann Sebastian Bach");
    CHECK(b[0].reason == "title");
    CHECK(suggestComposers(env.db(), 99999).empty());
}

// ---- artist roles and the ARTISTS tag (D85) ------------------------------------------------------------------------

TEST_CASE("7b artists: a part names the composer", "[artists][7b]") {
    CHECK(namesComposer("Bach", "Johann Sebastian Bach"));
    CHECK(namesComposer("J.S. Bach", "Johann Sebastian Bach"));
    CHECK(namesComposer("J. S. Bach", "Johann Sebastian Bach"));
    CHECK(namesComposer("Johann Sebastian Bach", "Bach"));
    CHECK(namesComposer("BACH", "Bach, Johann Sebastian"));
    CHECK(namesComposer("Strauss", "Johann Strauss II"));
    CHECK(namesComposer("Rimsky-Korsakov", "Nikolai Rimsky-Korsakov"));
    CHECK(namesComposer("Dvořák", "Antonín Dvořák"));
    CHECK_FALSE(namesComposer("C.P.E. Bach", "Johann Sebastian Bach"));
    CHECK_FALSE(namesComposer("Leopold Mozart", "Wolfgang Amadeus Mozart"));
    CHECK_FALSE(namesComposer("Bach Collegium Japan", "Johann Sebastian Bach"));
    CHECK_FALSE(namesComposer("Dunedin Consort", "Johann Sebastian Bach"));
    CHECK_FALSE(namesComposer("John Butt", "Johann Sebastian Bach"));
}

TEST_CASE("7b artists: the composer in the artist tag is not linked as an artist", "[artists][7b]") {
    Env env;
    // The classical style: composer first, then the performers. One album with the composer tag, one without.
    for (int i = 1; i <= 2; ++i) {
        TagSpec t;
        t.title = "Magnificat " + std::to_string(i);
        t.artist = "Bach; Dunedin Consort";
        t.albumArtist = "Bach; Dunedin Consort";
        t.album = "Magnificat";
        t.composer = "Johann Sebastian Bach";
        t.track = std::to_string(i);
        makeTrack(env.music / "Magnificat" / (std::to_string(i) + ".wav"), t);
    }
    {
        TagSpec t;
        t.title = "Suite";
        t.artist = "Bach; Thomas Dunford";
        t.album = "Lute";
        t.track = "1";
        makeTrack(env.music / "Lute" / "1.wav", t);
    }
    // A composer who is the only name keeps the link (playing their own music); so does the user's own split.
    {
        TagSpec t;
        t.title = "Prelude";
        t.artist = "Lutoslawski; Panufnik";  // two composers playing their own duets
        t.album = "Plays Himself";
        t.composer = "Witold Lutoslawski; Andrzej Panufnik";
        t.track = "1";
        makeTrack(env.music / "Plays Himself" / "1.wav", t);
    }
    env.scan();

    const auto linked = [&](const std::string& album) {
        return env.texts("SELECT a.name FROM credits c JOIN artists a ON a.id = c.artist_id JOIN tracks t ON t.id = c.track_id "
                         "JOIN albums al ON al.id = t.album_id WHERE c.source = 'split' AND al.title = '" + album +
                         "' GROUP BY a.name ORDER BY a.name");
    };
    CHECK(linked("Magnificat") == std::vector<std::string>{"Dunedin Consort"});
    CHECK(env.texts("SELECT a.name FROM album_artists x JOIN artists a ON a.id = x.artist_id JOIN albums al ON al.id = x.album_id "
                    "WHERE al.title = 'Magnificat'") == std::vector<std::string>{"Dunedin Consort"});
    // No composer tag: nothing says "Bach" is the composer, so it stays an artist until one is set.
    CHECK(linked("Lute") == std::vector<std::string>{"Bach", "Thomas Dunford"});
    CHECK(linked("Plays Himself") == std::vector<std::string>{"Lutoslawski", "Panufnik"});

    // The edit form says why.
    const auto state = artistSplit(env.db(), "Bach; Dunedin Consort", env.albumId("Magnificat"));
    CHECK(state.parts == std::vector<std::string>{"Bach", "Dunedin Consort"});
    CHECK(state.composerParts == std::vector<std::string>{"Bach"});
    CHECK(artistSplit(env.db(), "Bach; Dunedin Consort").composerParts.empty());  // no album: no roles

    // Setting the composer on the other album takes "Bach" off its artists too.
    const std::int64_t lute = env.one("SELECT id FROM tracks WHERE title = 'Suite'");
    env.overrides.apply({{lute, "composer", "Johann Sebastian Bach"}}, "manual");
    CHECK(linked("Lute") == std::vector<std::string>{"Thomas Dunford"});
    CHECK(env.one("SELECT COUNT(*) FROM artists WHERE name = 'Bach'") == 0);  // the made-up artist is gone

    // The user's own split is taken as written, composer or not.
    setArtistSplit(env.db(), "Bach; Dunedin Consort", {"Bach", "Dunedin Consort"}, "manual");
    CHECK(linked("Magnificat") == std::vector<std::string>{"Bach", "Dunedin Consort"});
}

TEST_CASE("7b artists: the file's ARTISTS tag splits its own text", "[artists][7b]") {
    Env env;
    {
        TagSpec t;
        t.title = "Shining Star";
        t.artist = "Earth, Wind & Fire";
        t.artists = {"Earth, Wind & Fire"};
        t.album = "That's the Way";
        t.track = "1";
        makeTrack(env.music / "EWF" / "1.wav", t);
    }
    {
        TagSpec t;
        t.title = "Duet";
        t.artist = "Lorn x Dolor";  // no separator the parser knows
        t.artists = {"Lorn", "Dolor"};
        t.album = "Together";
        t.track = "1";
        makeTrack(env.music / "Together" / "1.wav", t);
    }
    {
        TagSpec t;  // "Earth" and "Wind" and "Fire" exist on their own, so the parser alone would split
        t.title = "Elements";
        t.artist = "Earth; Wind; Fire";
        t.album = "Elements";
        t.track = "1";
        makeTrack(env.music / "Elements" / "1.wav", t);
    }
    env.scan();
    CHECK(env.text("SELECT artists_raw FROM tracks WHERE title = 'Duet'") == "Lorn\nDolor");

    CHECK(artistSplit(env.db(), "Earth, Wind & Fire").parts == std::vector<std::string>{"Earth, Wind & Fire"});
    CHECK(artistSplit(env.db(), "Earth, Wind & Fire").rule == "tag");
    const auto duet = artistSplit(env.db(), "Lorn x Dolor");
    CHECK(duet.parts == std::vector<std::string>{"Lorn", "Dolor"});
    CHECK(duet.rule == "tag");
    CHECK(env.one("SELECT COUNT(*) FROM credits c JOIN tracks t ON t.id = c.track_id WHERE t.title = 'Duet' AND c.source = 'split'") == 2);
    CHECK(env.one("SELECT COUNT(*) FROM credits c JOIN tracks t ON t.id = c.track_id WHERE t.title = 'Shining Star' AND c.source = 'split'") == 0);

    // Correcting the artist text: the file's list no longer describes it.
    const std::int64_t duetId = env.one("SELECT id FROM tracks WHERE title = 'Duet'");
    env.overrides.apply({{duetId, "artist", "Lorn x Dolor x Friend"}}, "manual");
    CHECK(artistSplit(env.db(), "Lorn x Dolor x Friend").rule.empty());
    CHECK(env.one("SELECT COUNT(*) FROM credits WHERE track_id = " + std::to_string(duetId) + " AND source = 'split'") == 0);

    // A stored rule (the user's) beats the tag.
    setArtistSplit(env.db(), "Earth, Wind & Fire", {"Earth", "Wind", "Fire"}, "manual");
    CHECK(artistSplit(env.db(), "Earth, Wind & Fire").rule == "manual");
}
