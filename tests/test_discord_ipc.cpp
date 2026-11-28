#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include "core/discord/discord_ipc.hpp"
#include "core/library/album_links.hpp"
#include "core/library/database.hpp"
#include "library_fixtures.hpp"

using namespace mp::core::discord;
using nlohmann::json;

TEST_CASE("Discord frames: little-endian header, then the JSON", "[discord]") {
    const std::string f = encodeFrame(Op::Handshake, "{}");
    REQUIRE(f.size() == 10);
    CHECK(f.substr(0, 8) == std::string("\0\0\0\0\2\0\0\0", 8));
    CHECK(f.substr(8) == "{}");
    const std::string big = encodeFrame(Op::Frame, std::string(300, 'x'));
    CHECK(static_cast<unsigned char>(big[4]) == 0x2C);  // 300 = 0x012C
    CHECK(static_cast<unsigned char>(big[5]) == 0x01);
}

TEST_CASE("Discord frames are read back whatever the chunking", "[discord]") {
    const std::string stream = encodeFrame(Op::Frame, R"({"a":1})") + encodeFrame(Op::Ping, "{}") + encodeFrame(Op::Close, R"({"code":4000})");
    for (std::size_t chunk : {std::size_t{1}, std::size_t{3}, std::size_t{7}, stream.size()}) {
        FrameReader r;
        std::vector<Frame> got;
        for (std::size_t at = 0; at < stream.size(); at += chunk) {
            r.feed(stream.data() + at, std::min(chunk, stream.size() - at));
            while (auto f = r.next()) got.push_back(*f);
        }
        REQUIRE(got.size() == 3);
        CHECK(got[0].op == Op::Frame);
        CHECK(got[0].json == R"({"a":1})");
        CHECK(got[1].op == Op::Ping);
        CHECK(got[2].op == Op::Close);
        CHECK_FALSE(r.broken());
    }
}

TEST_CASE("A frame that is too large or has an unknown opcode breaks the stream", "[discord]") {
    FrameReader big;
    std::string header = encodeFrame(Op::Frame, "");
    header[6] = 0x10;  // length 0x100000 = 1 MiB
    big.feed(header.data(), header.size());
    CHECK_FALSE(big.next().has_value());
    CHECK(big.broken());

    FrameReader odd;
    std::string f = encodeFrame(Op::Frame, "{}");
    f[0] = 9;
    odd.feed(f.data(), f.size());
    CHECK_FALSE(odd.next().has_value());
    CHECK(odd.broken());
    odd.clear();
    CHECK_FALSE(odd.broken());
}

TEST_CASE("Client ids are 17 to 20 digits", "[discord]") {
    CHECK(validClientId("1234567890123456789"));
    CHECK(validClientId("12345678901234567"));
    CHECK_FALSE(validClientId("1234567890123456"));
    CHECK_FALSE(validClientId("123456789012345678901"));
    CHECK_FALSE(validClientId("12345678901234567a"));
    CHECK_FALSE(validClientId(""));
    CHECK(json::parse(handshakeJson("1234567890123456789")) == json{{"v", 1}, {"client_id", "1234567890123456789"}});
}

TEST_CASE("Status text is fitted to Discord's 2..128 characters", "[discord]") {
    CHECK(fitText("Hello") == "Hello");
    CHECK(fitText("  padded  ") == "padded");
    CHECK(fitText("A") == "A\xE2\xA0\x80");
    CHECK(fitText("") == "\xE2\xA0\x80\xE2\xA0\x80");
    // 200 "é" (2 bytes each) -> 127 of them + "…", never cut inside a character.
    std::string accents;
    for (int i = 0; i < 200; ++i) accents += "\xC3\xA9";
    const std::string cut = fitText(accents);
    CHECK(cut.size() == 127 * 2 + 3);
    CHECK(cut.substr(cut.size() - 3) == "\xE2\x80\xA6");
    CHECK(json::parse(json(cut).dump()).get<std::string>() == cut);  // still valid UTF-8 for the JSON
}

TEST_CASE("SET_ACTIVITY: listening status with times and cover, or cleared", "[discord]") {
    NowPlaying np;
    np.title = "Cello Suite No. 1 in G major, BWV 1007: I. Prélude";
    np.artist = "Yo-Yo Ma";
    np.album = "Six Evolutions";
    np.imageUrl = "https://coverartarchive.org/release/x/front-250";
    np.startMs = 1'700'000'000'000;
    np.endMs = 1'700'000'150'000;
    const json j = json::parse(setActivityJson(4242, np, "n1"));
    CHECK(j["cmd"] == "SET_ACTIVITY");
    CHECK(j["nonce"] == "n1");
    CHECK(j["args"]["pid"] == 4242);
    const json& a = j["args"]["activity"];
    CHECK(a["type"] == 2);
    CHECK(a["details"] == np.title);
    CHECK(a["state"] == "by Yo-Yo Ma");
    CHECK(a["timestamps"]["start"] == np.startMs);
    CHECK(a["timestamps"]["end"] == np.endMs);
    CHECK(a["assets"]["large_image"] == np.imageUrl);
    CHECK(a["assets"]["large_text"] == "Six Evolutions");

    // No cover URL: the application's own asset; no length: no end; no artist: no state.
    NowPlaying bare;
    bare.title = "X";
    bare.startMs = 5;
    const json b = json::parse(setActivityJson(1, bare, "n2"))["args"]["activity"];
    CHECK(b["assets"]["large_image"] == "app_icon");
    CHECK_FALSE(b["timestamps"].contains("end"));
    CHECK_FALSE(b.contains("state"));
    CHECK(b["details"] == "X\xE2\xA0\x80");

    const json cleared = json::parse(setActivityJson(1, std::nullopt, "n3"));
    CHECK(cleared["args"]["activity"].is_null());
}

TEST_CASE("Discord replies: READY, errors, close, acks", "[discord]") {
    auto ready = parseReply({Op::Frame, R"({"cmd":"DISPATCH","evt":"READY","data":{"v":1,"user":{"username":"imhotep","global_name":"Imhotep"}}})"});
    CHECK(ready.kind == Reply::Kind::Ready);
    CHECK(ready.user == "Imhotep");
    auto err = parseReply({Op::Frame, R"({"cmd":"SET_ACTIVITY","evt":"ERROR","data":{"code":4002,"message":"child \"activity\" fails"},"nonce":"n9"})"});
    CHECK(err.kind == Reply::Kind::Error);
    CHECK(err.code == 4002);
    CHECK(err.nonce == "n9");
    auto ack = parseReply({Op::Frame, R"({"cmd":"SET_ACTIVITY","data":{},"evt":null,"nonce":"n1"})"});
    CHECK(ack.kind == Reply::Kind::Ack);
    auto closed = parseReply({Op::Close, R"({"code":4000,"message":"Invalid Client ID"})"});
    CHECK(closed.kind == Reply::Kind::Closed);
    CHECK(closed.code == 4000);
    CHECK(closed.message == "Invalid Client ID");
    CHECK(parseReply({Op::Frame, "not json"}).kind == Reply::Kind::Other);
}

TEST_CASE("Album release id and Cover Art Archive URL", "[discord][database]") {
    using namespace mp::core::library;
    mp::test::TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    db.exec("INSERT INTO albums(id, title, album_artist, sort_key) VALUES (1, 'A', 'x', 'a'), (2, 'B', 'x', 'b')");
    db.exec("INSERT INTO tracks(id, path, mtime, size, added_at, album_id) VALUES "
            "(1, '/a1', 1, 1, 0, 1), (2, '/a2', 1, 1, 0, 1), (3, '/a3', 1, 1, 0, 1), (4, '/b1', 1, 1, 0, 2)");
    const char* r1 = "11111111-2222-3333-4444-555555555555";
    const char* r2 = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
    db.exec(std::string("INSERT INTO tag_overrides(track_id, field, value, source, source_id, updated_at) VALUES ") +
            "(1, 'title', 'x', 'musicbrainz', '" + r1 + "', 0), (2, 'title', 'x', 'musicbrainz', '" + r1 + "', 0), " +
            "(2, 'album', 'x', 'musicbrainz', '" + r1 + "', 0), (3, 'title', 'x', 'musicbrainz', '" + r2 + "', 0), " +
            "(4, 'title', 'x', 'manual', NULL, 0)");
    CHECK(releaseMbidForAlbum(db, 1) == r1);
    CHECK(releaseMbidForAlbum(db, 2).empty());
    CHECK(releaseMbidForAlbum(db, 0).empty());
    CHECK(coverArtArchiveUrl(r1) == std::string("https://coverartarchive.org/release/") + r1 + "/front-250");
    CHECK(coverArtArchiveUrl("").empty());
    CHECK(coverArtArchiveUrl("not-a-uuid").empty());
    CHECK(coverArtArchiveUrl("11111111-2222-3333-4444-55555555555g").empty());
}
