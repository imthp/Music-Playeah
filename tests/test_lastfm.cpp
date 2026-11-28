// Last.fm protocol and scrobble queue (milestone 8a). The JSON below is shaped like the real service's answers
// (https://www.last.fm/api) but written by hand: no network in the tests.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <vector>
#include <string>

#include "core/lastfm/lastfm.hpp"
#include "core/lastfm/md5.hpp"
#include "core/lastfm/scrobble_queue.hpp"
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
        file = std::filesystem::temp_directory_path() / ("mp_lastfm_test_" + std::to_string(stamp) + "_" + std::to_string(n++) + ".db");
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

}  // namespace

TEST_CASE("md5 matches the RFC 1321 test vectors", "[lastfm]") {
    CHECK(md5Hex("") == "d41d8cd98f00b204e9800998ecf8427e");
    CHECK(md5Hex("a") == "0cc175b9c0f1b6a831c399e269772661");
    CHECK(md5Hex("abc") == "900150983cd24fb0d6963f7d28e17f72");
    CHECK(md5Hex("message digest") == "f96b697d7cb7938d525a2f31aaf161d0");
    CHECK(md5Hex("abcdefghijklmnopqrstuvwxyz") == "c3fcd3d76192e4007dfb496cca67e13b");
    CHECK(md5Hex("12345678901234567890123456789012345678901234567890123456789012345678901234567890") ==
          "57edf4a22be3c955ac49da2e2107b67a");
    // Lengths around the 55 / 56 / 64 byte padding boundaries.
    CHECK(md5Hex(std::string(55, 'a')) == "ef1772b6dff9a122358552954ad0df65");
    CHECK(md5Hex(std::string(56, 'a')) == "3b0c8ac703f828b04c6c197006d17218");
    CHECK(md5Hex(std::string(64, 'a')) == "014842d480b571495a4a0363793f7367");
}

TEST_CASE("signature sorts by name, skips format and callback, appends the secret", "[lastfm]") {
    const Params p = {{"method", "auth.getSession"}, {"api_key", "KEY"}, {"token", "TOK"}, {"format", "json"}, {"callback", "x"}};
    CHECK(signature(p, "SECRET") == md5Hex("api_keyKEYmethodauth.getSessiontokenTOKSECRET"));
    // The order the caller listed them in does not matter.
    const Params q = {{"token", "TOK"}, {"method", "auth.getSession"}, {"api_key", "KEY"}};
    CHECK(signature(q, "SECRET") == signature(p, "SECRET"));
    // Values are signed as they are (UTF-8, not encoded).
    const Params u = {{"artist", "Björk"}, {"api_key", "K"}};
    CHECK(signature(u, "S") == md5Hex("api_keyKartistBjörkS"));
}

TEST_CASE("signedBody percent-encodes and carries api_sig and format", "[lastfm]") {
    const std::string body = signedBody({{"method", "track.scrobble"}, {"artist", "Simon & Garfunkel"}, {"track", "Mrs. Robinson"}}, "S");
    CHECK(body.find("artist=Simon%20%26%20Garfunkel") != std::string::npos);
    CHECK(body.find("track=Mrs.%20Robinson") != std::string::npos);
    CHECK(body.find("&format=json") != std::string::npos);
    CHECK(body.find("api_sig=" + signature({{"method", "track.scrobble"}, {"artist", "Simon & Garfunkel"}, {"track", "Mrs. Robinson"}}, "S")) !=
          std::string::npos);
    CHECK(urlEncode("Björk") == "Bj%C3%B6rk");
    CHECK(urlEncode("a-b_c.d~e") == "a-b_c.d~e");
}

TEST_CASE("auth url", "[lastfm]") {
    CHECK(authUrl("KEY", "TOK") == "https://www.last.fm/api/auth/?api_key=KEY&token=TOK");
}

TEST_CASE("scrobble parameters are indexed and leave out what is unknown", "[lastfm]") {
    Scrobble a{"Artist A", "Song A", "Album A", "Album Artist", 3, 1700000000, 245};
    Scrobble b{"Artist B", "Song B", "", "", 0, 1700000300, 0};
    const Params p = scrobbleParams("KEY", "SK", {a, b});
    auto get = [&](const std::string& k) -> std::string {
        for (const auto& kv : p) {
            if (kv.first == k) return kv.second;
        }
        return "<none>";
    };
    CHECK(get("method") == "track.scrobble");
    CHECK(get("sk") == "SK");
    CHECK(get("artist[0]") == "Artist A");
    CHECK(get("timestamp[0]") == "1700000000");
    CHECK(get("album[0]") == "Album A");
    CHECK(get("albumArtist[0]") == "Album Artist");
    CHECK(get("trackNumber[0]") == "3");
    CHECK(get("duration[0]") == "245");
    CHECK(get("artist[1]") == "Artist B");
    CHECK(get("album[1]") == "<none>");
    CHECK(get("albumArtist[1]") == "<none>");
    CHECK(get("duration[1]") == "<none>");
    // An album artist equal to the artist is not sent.
    Scrobble same{"X", "Y", "Z", "X", 0, 5, 0};
    const Params ps = scrobbleParams("KEY", "SK", {same});
    for (const auto& kv : ps) CHECK(kv.first != "albumArtist[0]");
}

TEST_CASE("a batch is cut at 50", "[lastfm]") {
    std::vector<Scrobble> many;
    for (int i = 0; i < 60; ++i) many.push_back({"A", "T" + std::to_string(i), "", "", 0, 1000 + i, 0});
    const Params p = scrobbleParams("K", "S", many);
    bool has49 = false, has50 = false;
    for (const auto& kv : p) {
        has49 |= kv.first == "artist[49]";
        has50 |= kv.first == "artist[50]";
    }
    CHECK(has49);
    CHECK_FALSE(has50);
}

TEST_CASE("now playing parameters", "[lastfm]") {
    const Params p = nowPlayingParams("KEY", "SK", {"A", "T", "Al", "", 0, 5, 200});
    bool method = false, duration = false, hasTimestamp = false;
    for (const auto& kv : p) {
        method |= kv.first == "method" && kv.second == "track.updateNowPlaying";
        duration |= kv.first == "duration" && kv.second == "200";
        hasTimestamp |= kv.first.rfind("timestamp", 0) == 0;
    }
    CHECK(method);
    CHECK(duration);
    CHECK_FALSE(hasTimestamp);
}

TEST_CASE("errors are classified", "[lastfm]") {
    CHECK(parseError(R"({"error": 9, "message": "Invalid session key - Please re-authenticate"})").failure == Failure::Auth);
    CHECK(parseError(R"({"error": 9, "message": "Invalid session key - Please re-authenticate"})").message.find("re-authenticate") != std::string::npos);
    CHECK(parseError(R"({"error": "14", "message": "Unauthorized Token"})").failure == Failure::Auth);
    CHECK(parseError(R"({"error": 13, "message": "Invalid method signature supplied"})").failure == Failure::Auth);
    CHECK(parseError(R"({"error": 10, "message": "Invalid API key"})").failure == Failure::Auth);
    CHECK(parseError(R"({"error": 6, "message": "Invalid parameters"})").failure == Failure::Permanent);
    CHECK(parseError(R"({"error": 11, "message": "Service Offline"})").failure == Failure::Retry);
    CHECK(parseError(R"({"error": 16, "message": "temporarily unavailable"})").failure == Failure::Retry);
    CHECK(parseError(R"({"error": 29, "message": "Rate limit exceeded"})").failure == Failure::Retry);
    CHECK(parseError(R"({"error": 999, "message": "?"})").failure == Failure::Retry);
    CHECK(parseError(R"({"scrobbles": {}})").failure == Failure::None);
    CHECK(parseError("not json").code == 0);
    CHECK(parseError("").code == 0);
    CHECK(parseError("[1,2]").code == 0);
}

TEST_CASE("HTTP failures", "[lastfm]") {
    CHECK(failureForStatus(200) == Failure::None);
    CHECK(failureForStatus(0) == Failure::Retry);
    CHECK(failureForStatus(429) == Failure::Retry);
    CHECK(failureForStatus(503) == Failure::Retry);
    CHECK(failureForStatus(403) == Failure::Auth);
    CHECK(failureForStatus(400) == Failure::Permanent);
}

TEST_CASE("token and session answers", "[lastfm]") {
    REQUIRE(parseToken(R"({"token": "abc123"})"));
    CHECK(parseToken(R"({"token": "abc123"})")->token == "abc123");
    CHECK_FALSE(parseToken(R"({"error": 10, "message": "Invalid API key"})"));
    CHECK_FALSE(parseToken("<html>"));

    const auto s = parseSession(R"({"session": {"name": "SomeUser", "key": "d580d57f32848f5dcf574d1ce18d78b2", "subscriber": 0}})");
    REQUIRE(s);
    CHECK(s->name == "SomeUser");
    CHECK(s->key == "d580d57f32848f5dcf574d1ce18d78b2");
    CHECK_FALSE(parseSession(R"({"session": {"name": "x"}})"));
    CHECK_FALSE(parseSession(R"({"error": 4, "message": "Invalid authentication token supplied"})"));
}

TEST_CASE("scrobble answers", "[lastfm]") {
    const auto r = parseScrobbleResult(R"({"scrobbles": {"scrobble": [{"track": {"corrected": "0", "#text": "T"}}],
        "@attr": {"accepted": 2, "ignored": 1}}})");
    REQUIRE(r);
    CHECK(r->accepted == 2);
    CHECK(r->ignored == 1);
    // Numbers as strings.
    const auto r2 = parseScrobbleResult(R"({"scrobbles": {"@attr": {"accepted": "1", "ignored": "0"}}})");
    REQUIRE(r2);
    CHECK(r2->accepted == 1);
    CHECK_FALSE(parseScrobbleResult(R"({"error": 9, "message": "x"})"));
    CHECK_FALSE(parseScrobbleResult(R"({"scrobbles": {}})"));
    CHECK_FALSE(parseScrobbleResult("oops"));
}

TEST_CASE("when a play is scrobbled", "[lastfm]") {
    // 30 s or shorter never counts.
    CHECK_FALSE(shouldScrobble(30'000, 30'000));
    CHECK_FALSE(shouldScrobble(20'000, 20'000));
    CHECK_FALSE(shouldScrobble(0, 500'000));
    CHECK_FALSE(shouldScrobble(-1, 500'000));
    // Half the track...
    CHECK(shouldScrobble(60'000, 30'000));
    CHECK_FALSE(shouldScrobble(60'000, 29'999));
    CHECK(shouldScrobble(31'000, 15'500));
    // ...or 4 minutes, whichever comes first.
    CHECK(shouldScrobble(600'000, 240'000));
    CHECK_FALSE(shouldScrobble(600'000, 239'999));
    CHECK(shouldScrobble(400'000, 200'000));
    CHECK_FALSE(shouldScrobble(400'000, 199'999));
}

TEST_CASE("the schema has the scrobble queue columns", "[lastfm][queue]") {
    TempDb t;
    CHECK(t.db->userVersion() == Database::latestVersion());
    CHECK(Database::latestVersion() >= 12);
    CHECK(t.db->scalarInt("SELECT COUNT(*) FROM pragma_table_info('scrobble_queue') WHERE name IN ('album_artist','track_no')") == 2);
}

TEST_CASE("queue: add, keep once, peek oldest first, remove", "[lastfm][queue]") {
    TempDb t;
    ScrobbleQueue q(*t.db);
    CHECK(q.size() == 0);
    CHECK(q.add({"A", "T2", "Al", "AA", 2, 2000, 180}) > 0);
    CHECK(q.add({"A", "T1", "", "", 0, 1000, 0}) > 0);
    CHECK(q.add({"A", "T1", "other album", "", 0, 1000, 99}) == 0);  // same artist + track + start time
    CHECK(q.add({"A", "T1", "", "", 0, 1500, 0}) > 0);               // played again later: a new scrobble
    CHECK(q.size() == 3);

    auto all = q.peek();
    REQUIRE(all.size() == 3);
    CHECK(all[0].scrobble.startedAt == 1000);
    CHECK(all[1].scrobble.startedAt == 1500);
    CHECK(all[2].scrobble.track == "T2");
    CHECK(all[2].scrobble.album == "Al");
    CHECK(all[2].scrobble.albumArtist == "AA");
    CHECK(all[2].scrobble.trackNumber == 2);
    CHECK(all[2].scrobble.durationS == 180);
    CHECK(q.peek(2).size() == 2);

    q.countAttempt({all[0].id, all[1].id});
    q.countAttempt({all[0].id});
    auto again = q.peek();
    CHECK(again[0].attempts == 2);
    CHECK(again[1].attempts == 1);
    CHECK(again[2].attempts == 0);

    q.remove({all[0].id, all[2].id});
    CHECK(q.size() == 1);
    CHECK(q.peek()[0].scrobble.startedAt == 1500);
    q.clear();
    CHECK(q.size() == 0);
}

TEST_CASE("queue: old entries are dropped, text with quotes and unicode survives", "[lastfm][queue]") {
    TempDb t;
    ScrobbleQueue q(*t.db);
    q.add({"Björk", "It's \"Oh So Quiet\"; DROP TABLE tracks;--", "Post", "", 0, 100, 0});
    q.add({"B", "New", "", "", 0, 5000, 0});
    CHECK(q.dropOlderThan(1000) == 1);
    auto left = q.peek();
    REQUIRE(left.size() == 1);
    CHECK(left[0].scrobble.track == "New");
    q.add({"Björk", "It's \"Oh So Quiet\"; DROP TABLE tracks;--", "Post", "", 0, 6000, 0});
    CHECK(q.peek()[1].scrobble.artist == "Björk");
    CHECK(q.peek()[1].scrobble.track == "It's \"Oh So Quiet\"; DROP TABLE tracks;--");
}

TEST_CASE("queue: forTrack uses the effective tags", "[lastfm][queue]") {
    TempDb t;
    // A track row with the minimum the NOT NULL columns want; a correction on top.
    auto cols = t.db->prepare("SELECT name FROM pragma_table_info('tracks') WHERE \"notnull\" = 1 AND dflt_value IS NULL AND pk = 0");
    std::string names, qs;
    int n = 0;
    std::vector<std::string> required;
    while (cols.step()) required.push_back(cols.getText(0));
    for (const auto& c : required) {
        names += (n ? "," : "") + c;
        qs += n ? ",'x'" : "'x'";
        ++n;
    }
    t.db->exec("INSERT INTO tracks(" + names + ") VALUES (" + qs + ")");
    const std::int64_t id = t.db->lastInsertRowId();
    t.db->exec("UPDATE tracks SET artist='Raw Artist', title='Raw Title', album='Raw Album', track_no=4, duration_ms=200400 WHERE id=" + std::to_string(id));
    ScrobbleQueue q(*t.db);
    auto s = q.forTrack(id, 12345);
    REQUIRE(s);
    CHECK(s->artist == "Raw Artist");
    CHECK(s->track == "Raw Title");
    CHECK(s->trackNumber == 4);
    CHECK(s->durationS == 200);
    CHECK(s->startedAt == 12345);

    t.db->exec("INSERT INTO tag_overrides(track_id, field, value, source, updated_at) VALUES (" + std::to_string(id) +
               ", 'title', 'Corrected Title', 'manual', 1)");
    CHECK(q.forTrack(id, 1)->track == "Corrected Title");
    CHECK_FALSE(q.forTrack(id + 100, 1));
}
