// Online artist / composer info (milestone 9, D93, D94): MusicBrainz, Wikidata and Wikipedia answers, the request chain
// (`Fetch`, driven here by hand-made answers: no network), and what is stored. JSON is shaped like the real services' answers
// but written by hand.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

#include "core/library/artist_info.hpp"
#include "core/library/database.hpp"

using namespace mp::core::library;
using namespace mp::core::library::artistinfo;

namespace {

struct TempDb {
    std::filesystem::path file;
    std::unique_ptr<Database> db;
    TempDb() {
        static std::atomic<int> n{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        file = std::filesystem::temp_directory_path() / ("mp_artistinfo_test_" + std::to_string(stamp) + "_" + std::to_string(n++) + ".db");
        std::filesystem::remove(file);
        db = std::make_unique<Database>(file);
        db->migrate();
        db->exec("INSERT INTO artists(id, name, name_key, sort_name) VALUES (1, 'Bach', 'bach', 'Bach'), (2, 'Halden', 'halden', 'Halden')");
    }
    ~TempDb() {
        db.reset();
        std::error_code ec;
        std::filesystem::remove(file, ec);
        std::filesystem::remove(file.string() + "-wal", ec);
        std::filesystem::remove(file.string() + "-shm", ec);
    }
};

const char* kSearchBach = R"({"count":3,"artists":[
  {"id":"24f1766e","score":100,"name":"Johann Sebastian Bach","sort-name":"Bach, Johann Sebastian","type":"Person"},
  {"id":"other-1","score":78,"name":"Bach","sort-name":"Bach","type":"Group"},
  {"id":"other-2","score":60,"name":"C. P. E. Bach","sort-name":"Bach, Carl Philipp Emanuel","type":"Person"}]})";

const char* kLookupBach = R"({"id":"24f1766e","name":"Johann Sebastian Bach","type":"Person",
  "life-span":{"begin":"1685-03-31","end":"1750-07-28","ended":true},
  "begin-area":{"name":"Eisenach"},"end-area":{"name":"Leipzig"},
  "tags":[{"name":"baroque","count":40},{"name":"classical","count":55},{"name":"organ","count":3}],
  "relations":[{"type":"wikidata","url":{"resource":"https://www.wikidata.org/wiki/Q1339"}},
               {"type":"official homepage","url":{"resource":"https://example.org"}}]})";

const char* kWikidata = R"({"entities":{"Q1339":{"type":"item","id":"Q1339","sitelinks":{"enwiki":{"site":"enwiki","title":"Johann Sebastian Bach"}}}}})";

const char* kSummaryBach = R"({"type":"standard","title":"Johann Sebastian Bach",
  "extract":"Johann Sebastian Bach was a German composer of the Baroque period.",
  "thumbnail":{"source":"https://upload.wikimedia.org/wikipedia/commons/thumb/6/6a/Bach.jpg/320px-Bach.jpg","width":320,"height":400},
  "content_urls":{"desktop":{"page":"https://en.wikipedia.org/wiki/Johann_Sebastian_Bach"}}})";

}  // namespace

TEST_CASE("artist info: dates read the way a person says them", "[artistinfo]") {
    CHECK(formatDate("1685-03-31") == "31 March 1685");
    CHECK(formatDate("1750-07-08") == "8 July 1750");
    CHECK(formatDate("1685-03") == "March 1685");
    CHECK(formatDate("1685") == "1685");
    CHECK(formatDate("1685-13-01") == "1685");   // not a month: the year is still true
    CHECK(formatDate("1685-03-99") == "March 1685");
    CHECK(formatDate("") == "");
    CHECK(formatDate("March") == "");
    CHECK(formatDate("85-03-31") == "");
}

TEST_CASE("artist info: a bigger thumbnail", "[artistinfo]") {
    CHECK(biggerThumbnail("https://upload.wikimedia.org/wikipedia/commons/thumb/6/6a/Bach.jpg/320px-Bach.jpg", 640) ==
          "https://upload.wikimedia.org/wikipedia/commons/thumb/6/6a/Bach.jpg/640px-Bach.jpg");
    CHECK(biggerThumbnail("https://upload.wikimedia.org/wikipedia/commons/6/6a/Bach.jpg", 640) ==
          "https://upload.wikimedia.org/wikipedia/commons/6/6a/Bach.jpg");
    CHECK(biggerThumbnail("https://x/thumb/a/b/File.jpg/abcpx-File.jpg", 640) == "https://x/thumb/a/b/File.jpg/abcpx-File.jpg");
}

TEST_CASE("artist info: request URLs", "[artistinfo]") {
    const std::string search = mbSearchUrl("Earth, Wind & Fire");
    CHECK(search.rfind("https://musicbrainz.org/ws/2/artist/?query=", 0) == 0);
    CHECK(search.find("&fmt=json") != std::string::npos);
    CHECK(search.find("Earth%2C%20Wind%20%26%20Fire") != std::string::npos);
    CHECK(mbSearchUrl("Say \"Hi\"").find("%5C%22") != std::string::npos);  // a quote is escaped for the search syntax
    CHECK(mbLookupUrl("24f1766e") == "https://musicbrainz.org/ws/2/artist/24f1766e?inc=url-rels+tags&fmt=json");
    CHECK(wikidataUrl("Q1339").find("ids=Q1339") != std::string::npos);
    CHECK(wikipediaSummaryUrl("Johann Sebastian Bach") == "https://en.wikipedia.org/api/rest_v1/page/summary/Johann_Sebastian_Bach");
    // A title that arrives percent-encoded (from a MusicBrainz link) is not encoded twice.
    CHECK(wikipediaSummaryUrl("Beyonc%C3%A9") == "https://en.wikipedia.org/api/rest_v1/page/summary/Beyonc%C3%A9");
    CHECK(wikipediaSummaryUrl("AC/DC").find("AC%2FDC") != std::string::npos);
}

TEST_CASE("artist info: which MusicBrainz artist is meant", "[artistinfo]") {
    // The sort name "Bach, Johann Sebastian" is the same person as "Johann Sebastian Bach".
    CHECK(chooseArtist(kSearchBach, "Johann Sebastian Bach") == "24f1766e");
    CHECK(chooseArtist(kSearchBach, "Bach, Johann Sebastian") == "24f1766e");
    // "Bach" alone is a group on MusicBrainz with a lower score; it is named exactly, but a score of 78 is not enough.
    CHECK(chooseArtist(kSearchBach, "Bach") == "");
    // A two-word name no entry spells the same way: a clear winner (>= 95 and 15 ahead) is taken.
    CHECK(chooseArtist(kSearchBach, "J. S. Bach") == "24f1766e");
    // No clear winner: nothing.
    const char* close = R"({"artists":[{"id":"a","score":100,"name":"Foo Bar"},{"id":"b","score":96,"name":"Foo Baz"}]})";
    CHECK(chooseArtist(close, "Foo Bor") == "");
    // An alias counts.
    const char* alias = R"({"artists":[{"id":"a","score":90,"name":"Antonio Vivaldi","aliases":[{"name":"Vivaldi","sort-name":"Vivaldi"}]}]})";
    CHECK(chooseArtist(alias, "Vivaldi") == "a");
    // "The" and punctuation do not matter.
    const char* the = R"({"artists":[{"id":"t","score":100,"name":"The Lanterns"}]})";
    CHECK(chooseArtist(the, "Lanterns") == "t");
    CHECK(chooseArtist(R"({"artists":[]})", "Anyone Here") == "");
    CHECK(chooseArtist("not json", "Anyone Here") == "");
}

TEST_CASE("artist info: a MusicBrainz artist", "[artistinfo]") {
    const auto f = parseLookup(kLookupBach);
    REQUIRE(f.has_value());
    CHECK(f->mbid == "24f1766e");
    CHECK(f->type == "Person");
    CHECK(f->born == "1685-03-31");
    CHECK(f->died == "1750-07-28");
    CHECK(f->bornPlace == "Eisenach");
    CHECK(f->diedPlace == "Leipzig");
    REQUIRE(f->tags.size() == 3);
    CHECK(f->tags[0] == "classical");  // the most used first
    CHECK(f->wikidataId == "Q1339");
    CHECK(f->wikipediaTitle.empty());

    const auto direct = parseLookup(R"({"id":"x","name":"X","relations":[
        {"type":"wikipedia","url":{"resource":"https://en.wikipedia.org/wiki/Beyonc%C3%A9"}},
        {"type":"wikipedia","url":{"resource":"https://de.wikipedia.org/wiki/Foo"}}]})");
    REQUIRE(direct.has_value());
    CHECK(direct->wikipediaTitle == "Beyoncé");
    CHECK_FALSE(parseLookup("{}").has_value());
    CHECK_FALSE(parseLookup("[]").has_value());
}

TEST_CASE("artist info: Wikidata and Wikipedia answers", "[artistinfo]") {
    CHECK(parseWikidataTitle(kWikidata, "Q1339") == "Johann Sebastian Bach");
    CHECK(parseWikidataTitle(kWikidata, "Q1") == "");
    CHECK(parseWikidataTitle(R"({"entities":{"Q5":{"sitelinks":{}}}})", "Q5") == "");
    CHECK(parseWikidataTitle("nope", "Q5") == "");

    const auto s = parseWikipediaSummary(kSummaryBach);
    REQUIRE(s.has_value());
    CHECK(s->title == "Johann Sebastian Bach");
    CHECK(s->text.rfind("Johann Sebastian Bach was a German composer", 0) == 0);
    CHECK(s->pageUrl == "https://en.wikipedia.org/wiki/Johann_Sebastian_Bach");
    CHECK(s->imageUrl.find("320px-Bach.jpg") != std::string::npos);
    CHECK_FALSE(s->disambiguation);

    const auto d = parseWikipediaSummary(R"({"type":"disambiguation","title":"Bach","extract":"Bach may refer to:"})");
    REQUIRE(d.has_value());
    CHECK(d->disambiguation);
    // The original image is the fallback when there is no thumbnail.
    const auto o = parseWikipediaSummary(R"({"title":"X","extract":"x","originalimage":{"source":"https://img/x.jpg"}})");
    REQUIRE(o.has_value());
    CHECK(o->imageUrl == "https://img/x.jpg");
    CHECK_FALSE(parseWikipediaSummary(R"({"type":"https://mediawiki.org/wiki/HyperSwitch/errors/not_found","title":"Not found."})").has_value());
}

TEST_CASE("artist info: the whole chain MusicBrainz -> Wikidata -> Wikipedia", "[artistinfo]") {
    Fetch f("Johann Sebastian Bach", "", "LFKEY");
    auto r = f.next();
    REQUIRE(r.has_value());
    CHECK(r->service == "musicbrainz");
    CHECK(r->url == mbSearchUrl("Johann Sebastian Bach"));
    CHECK(r->ttlSeconds == kRefreshSeconds);
    f.accept(kSearchBach);

    r = f.next();
    REQUIRE(r.has_value());
    CHECK(r->url == mbLookupUrl("24f1766e"));
    f.accept(kLookupBach);

    r = f.next();
    REQUIRE(r.has_value());
    CHECK(r->service == "wikidata");
    CHECK(r->url == wikidataUrl("Q1339"));
    f.accept(kWikidata);

    r = f.next();
    REQUIRE(r.has_value());
    CHECK(r->service == "wikipedia");
    CHECK(r->url == wikipediaSummaryUrl("Johann Sebastian Bach"));
    f.accept(kSummaryBach);

    CHECK(f.finished());
    CHECK_FALSE(f.next().has_value());
    CHECK(f.complete());
    const Info& i = f.result();
    CHECK(i.source == "wikipedia");
    CHECK(i.license == "CC BY-SA 4.0");
    CHECK(i.sourceUrl == "https://en.wikipedia.org/wiki/Johann_Sebastian_Bach");
    CHECK(i.born == "31 March 1685");
    CHECK(i.died == "28 July 1750");
    CHECK(i.bornPlace == "Eisenach");
    CHECK(i.mbid == "24f1766e");
    CHECK(i.photoUrl.find("640px-Bach.jpg") != std::string::npos);
    CHECK_FALSE(i.isGroup);
    CHECK_FALSE(i.empty());
}

TEST_CASE("artist info: a link to English Wikipedia skips Wikidata; a known mbid skips the search", "[artistinfo]") {
    Fetch f("Beyonce", "mbid-1", "");
    auto r = f.next();
    REQUIRE(r.has_value());
    CHECK(r->url == mbLookupUrl("mbid-1"));
    f.accept(R"({"id":"mbid-1","name":"Beyoncé","type":"Person","life-span":{"begin":"1981-09-04"},
        "relations":[{"type":"wikipedia","url":{"resource":"https://en.wikipedia.org/wiki/Beyonc%C3%A9"}}]})");
    r = f.next();
    REQUIRE(r.has_value());
    CHECK(r->service == "wikipedia");
    CHECK(r->url.find("Beyonc%C3%A9") != std::string::npos);
    f.accept(R"({"title":"Beyoncé","extract":"Beyoncé is an American singer."})");
    CHECK(f.finished());
    CHECK(f.result().born == "4 September 1981");
    CHECK(f.result().photoUrl.empty());
}

TEST_CASE("artist info: a group is formed and disbanded", "[artistinfo]") {
    Fetch f("Halden", "g", "");
    f.accept(R"({"id":"g","name":"Halden","type":"Group","life-span":{"begin":"2004","end":"2012"},"begin-area":{"name":"Bergen"}})");
    CHECK(f.finished());  // no Wikipedia link, no Last.fm key
    CHECK(f.result().isGroup);
    CHECK(f.result().born == "2004");
    CHECK(f.result().died == "2012");
    CHECK(f.result().summary.empty());
    CHECK_FALSE(f.result().empty());  // dates alone are something to show
}

TEST_CASE("artist info: nothing at MusicBrainz falls back to Last.fm", "[artistinfo]") {
    Fetch f("Halden", "", "LFKEY");
    f.accept(R"({"artists":[]})");
    auto r = f.next();
    REQUIRE(r.has_value());
    CHECK(r->service == "lastfm");
    CHECK(r->url.find("method=artist.getInfo") != std::string::npos);
    CHECK(r->url.find("api_key=LFKEY") != std::string::npos);
    f.accept(R"({"artist":{"name":"Halden","url":"https://www.last.fm/music/Halden","bio":{"summary":"A duo. <a href=\"x\">Read more on Last.fm</a>"},"tags":{"tag":[{"name":"ambient"}]}}})");
    CHECK(f.finished());
    CHECK(f.result().source == "lastfm");
    CHECK(f.result().summary == "A duo.");
    CHECK(f.result().license.empty());
    REQUIRE(f.result().tags.size() == 1);
    CHECK(f.result().tags[0] == "ambient");
}

TEST_CASE("artist info: a disambiguation page is not a bio", "[artistinfo]") {
    Fetch f("Foo Bar", "m", "LFKEY");
    f.accept(R"({"id":"m","name":"Foo Bar","relations":[{"type":"wikipedia","url":{"resource":"https://en.wikipedia.org/wiki/Foo"}}]})");
    f.accept(R"({"type":"disambiguation","title":"Foo","extract":"Foo may refer to:"})");
    auto r = f.next();
    REQUIRE(r.has_value());
    CHECK(r->service == "lastfm");
    f.accept(R"({"error":6,"message":"The artist you supplied could not be found"})");
    CHECK(f.finished());
    CHECK(f.result().summary.empty());
    CHECK(f.complete());  // a definite "nothing": remembered
}

TEST_CASE("artist info: failures move on, and only a temporary one is not remembered", "[artistinfo]") {
    {
        Fetch f("Halden", "", "LFKEY");
        f.fail(404);  // nothing at MusicBrainz
        CHECK(f.complete());
        auto r = f.next();
        REQUIRE(r.has_value());
        CHECK(r->service == "lastfm");
        f.fail(404);
        CHECK(f.finished());
        CHECK(f.complete());
    }
    {
        Fetch f("Halden", "", "");
        f.fail(0);  // no network at all
        CHECK(f.finished());
        CHECK_FALSE(f.complete());
    }
    {
        Fetch f("Halden", "", "K");
        f.fail(503);
        CHECK_FALSE(f.complete());
        CHECK(f.next()->service == "lastfm");
    }
    {
        Fetch f("Halden", "", "K");
        f.fail(429);
        CHECK_FALSE(f.complete());
    }
}

TEST_CASE("artist info: Last.fm only", "[artistinfo]") {
    Fetch f("Halden", "", "K", true);
    REQUIRE(f.next().has_value());
    CHECK(f.next()->service == "lastfm");
    Fetch none("Halden", "", "", true);
    CHECK(none.finished());
}

TEST_CASE("artist info: store, refresh rules and the photo the user took away", "[artistinfo]") {
    TempDb t;
    CHECK_FALSE(load(*t.db, 1).has_value());
    CHECK(needsRefresh(std::nullopt, 100));

    Info i;
    i.summary = "Bach was a composer.";
    i.born = "31 March 1685";
    i.bornPlace = "Eisenach";
    i.tags = {"baroque", "organ"};
    i.source = "wikipedia";
    i.sourceUrl = "https://en.wikipedia.org/wiki/Bach";
    i.license = "CC BY-SA 4.0";
    i.mbid = "24f1766e";
    i.photoUrl = "https://img/bach.jpg";
    save(*t.db, 1, i, 1000);
    auto back = load(*t.db, 1);
    REQUIRE(back.has_value());
    CHECK(back->summary == i.summary);
    CHECK(back->born == i.born);
    CHECK(back->bornPlace == "Eisenach");
    REQUIRE(back->tags.size() == 2);
    CHECK(back->tags[1] == "organ");
    CHECK(back->license == "CC BY-SA 4.0");
    CHECK(back->photoUrl == "https://img/bach.jpg");
    CHECK(back->fetchedAt == 1000);
    CHECK_FALSE(back->photoDeclined);

    CHECK_FALSE(needsRefresh(back, 1000 + kRefreshSeconds - 1));
    CHECK(needsRefresh(back, 1000 + kRefreshSeconds));

    // A photo saved by the app is kept when a refresh does not name one.
    Info withPhoto = *back;
    withPhoto.photoHash = "abc123";
    save(*t.db, 1, withPhoto, 1100);
    Info refreshed = i;
    refreshed.summary = "Newer text.";
    save(*t.db, 1, refreshed, 2000);
    back = load(*t.db, 1);
    CHECK(back->summary == "Newer text.");
    CHECK(back->photoHash == "abc123");

    // The user removes the photo: remembered over a refresh.
    declinePhoto(*t.db, 1);
    save(*t.db, 1, refreshed, 3000);
    CHECK(load(*t.db, 1)->photoDeclined);
    forgetPhotoDecision(*t.db, 1);
    CHECK_FALSE(load(*t.db, 1)->photoDeclined);

    // Declining before anything was fetched makes a row that still asks for a fetch.
    declinePhoto(*t.db, 2);
    const auto fresh = load(*t.db, 2);
    REQUIRE(fresh.has_value());
    CHECK(fresh->photoDeclined);
    CHECK(needsRefresh(fresh, 5));

    // "Nothing found" is looked for again after a day, not a month.
    Info nothing;
    save(*t.db, 2, nothing, 5000);
    const auto none = load(*t.db, 2);
    CHECK(none->empty());
    CHECK_FALSE(needsRefresh(none, 5000 + kRetrySeconds - 1));
    CHECK(needsRefresh(none, 5000 + kRetrySeconds));

    clearAll(*t.db);
    CHECK_FALSE(load(*t.db, 1).has_value());
}

TEST_CASE("artist info: deleting an artist removes its info", "[artistinfo]") {
    TempDb t;
    Info i;
    i.summary = "x";
    save(*t.db, 2, i, 10);
    t.db->exec("PRAGMA foreign_keys = ON");
    t.db->exec("DELETE FROM artists WHERE id = 2");
    CHECK_FALSE(load(*t.db, 2).has_value());
    CHECK(Database::latestVersion() >= 14);
}
