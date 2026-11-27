#include <catch2/catch_test_macros.hpp>

#include <string>

#include "core/library/database.hpp"
#include "core/library/playlist_io.hpp"
#include "core/library/playlists.hpp"
#include "library_fixtures.hpp"

using namespace mp::core::library;
using mp::test::TempDir;

namespace {

void addTrack(Database& db, int id, const std::string& path, const std::string& title = "", const std::string& artist = "",
              int durationMs = 0, bool missing = false) {
    Statement s = db.prepare(
        "INSERT INTO tracks(id, path, mtime, size, added_at, title, artist, duration_ms, missing_since) "
        "VALUES (?1, ?2, 1, 1, 1, ?3, ?4, ?5, ?6)");
    s.bind(1, id).bind(2, path).bind(3, title).bind(4, artist).bind(5, durationMs);
    if (missing) {
        s.bind(6, 50);
    } else {
        s.bind(6, nullptr);
    }
    s.run();
}

std::vector<std::int64_t> trackIds(Playlists& p, std::int64_t id) {
    std::vector<std::int64_t> v;
    for (const auto& item : p.items(id)) {
        v.push_back(item.trackId);
    }
    return v;
}

using Ids = std::vector<std::int64_t>;

}  // namespace

// ---- decoding ---------------------------------------------------------------------------------------------------------

TEST_CASE("Playlist text: UTF-8 stays, a byte-order mark is dropped", "[playlist_io]") {
    CHECK(decodePlaylistText("D:/Mus\xC3\xAD" "c/a.flac") == "D:/Mus\xC3\xAD" "c/a.flac");
    CHECK(decodePlaylistText("\xEF\xBB\xBF#EXTM3U\n") == "#EXTM3U\n");
    CHECK(decodePlaylistText("") == "");
}

TEST_CASE("Playlist text: UTF-16 with a byte-order mark is converted", "[playlist_io]") {
    // "A\xE9" then a character outside the BMP (U+1D11E, a surrogate pair)
    const std::string le("\xFF\xFE" "A\0" "\xE9\0" "\x34\xD8" "\x1E\xDD", 10);
    CHECK(decodePlaylistText(le) == "A\xC3\xA9\xF0\x9D\x84\x9E");
    const std::string be("\xFE\xFF" "\0A" "\0\xE9" "\xD8\x34" "\xDD\x1E", 10);
    CHECK(decodePlaylistText(be) == "A\xC3\xA9\xF0\x9D\x84\x9E");
    // a lone surrogate becomes U+FFFD instead of garbage
    const std::string lone("\xFF\xFE" "\x34\xD8", 4);
    CHECK(decodePlaylistText(lone) == "\xEF\xBF\xBD");
}

TEST_CASE("Playlist text: anything that is not valid UTF-8 is read as Windows-1252", "[playlist_io]") {
    CHECK(decodePlaylistText("Caf\xE9") == "Caf\xC3\xA9");                    // 0xE9 alone is not UTF-8
    CHECK(decodePlaylistText("\x80 \x92 \x99") == "\xE2\x82\xAC \xE2\x80\x99 \xE2\x84\xA2");  // euro, right quote, TM
    CHECK(decodePlaylistText("a\xC3") == "a\xC3\x83");                        // cut-off sequence: not UTF-8
    CHECK(decodePlaylistText("\xC0\xAF") == "\xC3\x80\xC2\xAF");              // overlong form is rejected
    CHECK(decodePlaylistText("\xED\xA0\x80") == "\xC3\xAD\xC2\xA0\xE2\x82\xAC");  // UTF-8-encoded surrogate is rejected
}

// ---- parsing ----------------------------------------------------------------------------------------------------------

TEST_CASE("Parse: comments and blanks are skipped, every line ending works", "[playlist_io]") {
    const auto f = parseM3u("#EXTM3U\r\n#EXTINF:123,Artist - Title\r\nD:\\a.flac\r\n\r\n   \r\n  b.flac  \rc.flac\nd.flac");
    REQUIRE(f.entries.size() == 4);
    CHECK(f.entries[0].path == "D:\\a.flac");
    CHECK(f.entries[1].path == "b.flac");  // trimmed
    CHECK(f.entries[2].path == "c.flac");
    CHECK(f.entries[3].path == "d.flac");
    CHECK(f.name.empty());
    CHECK(parseM3u("").entries.empty());
    CHECK(parseM3u("#EXTM3U\n# nothing else\n").entries.empty());
}

TEST_CASE("Parse: #PLAYLIST gives the name, the first one wins", "[playlist_io]") {
    const auto f = parseM3u("#EXTM3U\n#PLAYLIST:  Road trip \na.flac\n#PLAYLIST:Other\n");
    CHECK(f.name == "Road trip");
    CHECK(f.entries.size() == 1);
}

TEST_CASE("Parse: URLs", "[playlist_io]") {
    const auto f = parseM3u(
        "http://example.com/a.mp3\n"
        "rtsp://host/stream\n"
        "file:///D:/My%20Music/a%C3%A9.flac\n"
        "FILE:///home/me/b.flac\n"
        "file://localhost/home/me/c.flac\n"
        "file://server/share/d.flac\n"
        "D://odd/e.flac\n");
    REQUIRE(f.entries.size() == 7);
    CHECK(f.entries[0].remote);
    CHECK(f.entries[0].path == "http://example.com/a.mp3");
    CHECK(f.entries[1].remote);
    CHECK_FALSE(f.entries[2].remote);
    CHECK(f.entries[2].path == "D:/My Music/a\xC3\xA9.flac");
    CHECK(f.entries[3].path == "/home/me/b.flac");
    CHECK(f.entries[4].path == "/home/me/c.flac");
    CHECK(f.entries[5].path == "//server/share/d.flac");
    CHECK_FALSE(f.entries[6].remote);  // "D://" is a drive, not a URL scheme
    CHECK(f.entries[6].path == "D://odd/e.flac");
}

TEST_CASE("Parse: a bad percent escape is kept as it is", "[playlist_io]") {
    const auto f = parseM3u("file:///D:/100%/a%zz.flac\nfile:///D:/end%2");
    REQUIRE(f.entries.size() == 2);
    CHECK(f.entries[0].path == "D:/100%/a%zz.flac");
    CHECK(f.entries[1].path == "D:/end%2");
}

// ---- resolving --------------------------------------------------------------------------------------------------------

TEST_CASE("Resolve: absolute paths", "[playlist_io]") {
    CHECK(resolvePlaylistPath("D:\\Music\\a.flac", "C:/Lists") == "D:/Music/a.flac");
    CHECK(resolvePlaylistPath("D:/Music//Rock/./x/../a.flac", "C:/Lists") == "D:/Music/Rock/a.flac");
    CHECK(resolvePlaylistPath("D:a.flac", "C:/Lists") == "D:/a.flac");
    CHECK(resolvePlaylistPath("D:/../../a.flac", "C:/Lists") == "D:/a.flac");  // never above the root
    CHECK(resolvePlaylistPath("\\\\server\\share\\a.flac", "C:/Lists") == "//server/share/a.flac");
    CHECK(resolvePlaylistPath("/home/me/a.flac", "/home/me/lists") == "/home/me/a.flac");
    CHECK(resolvePlaylistPath("  D:/a.flac  ", "C:/Lists") == "D:/a.flac");
    CHECK(resolvePlaylistPath("", "C:/Lists") == "");
    CHECK(resolvePlaylistPath("   ", "C:/Lists") == "");
}

TEST_CASE("Resolve: relative to the playlist's folder", "[playlist_io]") {
    CHECK(resolvePlaylistPath("a.flac", "D:/Music/Lists") == "D:/Music/Lists/a.flac");
    CHECK(resolvePlaylistPath("..\\Rock\\a.flac", "D:/Music/Lists") == "D:/Music/Rock/a.flac");
    CHECK(resolvePlaylistPath("./a.flac", "D:/Music/Lists/") == "D:/Music/Lists/a.flac");
    CHECK(resolvePlaylistPath("../../../a.flac", "D:/Music") == "D:/a.flac");
    CHECK(resolvePlaylistPath("a.flac", "/home/me/lists") == "/home/me/lists/a.flac");
    CHECK(resolvePlaylistPath("a.flac", "//server/share/lists") == "//server/share/lists/a.flac");
    CHECK(resolvePlaylistPath("a.flac", "D:/") == "D:/a.flac");
}

TEST_CASE("Resolve: a rooted path without a drive takes the playlist's drive", "[playlist_io]") {
    CHECK(resolvePlaylistPath("\\Music\\a.flac", "D:/Lists") == "D:/Music/a.flac");
    CHECK(resolvePlaylistPath("/Music/a.flac", "D:/Lists") == "D:/Music/a.flac");
    CHECK(resolvePlaylistPath("\\Music\\a.flac", "/home/me") == "/Music/a.flac");  // no drive to take: stays a POSIX path
}

// ---- import -----------------------------------------------------------------------------------------------------------

TEST_CASE("Import: matches paths in file order, keeps duplicates", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music/a.flac");
    addTrack(db, 2, "D:/Music/b.flac");
    addTrack(db, 3, "D:/Music/Sub/c.flac");

    const std::string file =
        "#EXTM3U\n#PLAYLIST:Mix\nD:\\Music\\b.flac\nD:\\Music\\a.flac\nSub\\c.flac\nD:\\Music\\b.flac\n";
    const auto r = importM3u(db, p, file, "D:/Music", "fallback", 1000, true);

    CHECK(r.total == 4);
    CHECK(r.added == 4);
    CHECK(r.notFound == 0);
    CHECK(r.remote == 0);
    CHECK(r.name == "Mix");
    REQUIRE(r.playlistId > 0);
    CHECK(trackIds(p, r.playlistId) == Ids{2, 1, 3, 2});
    CHECK(p.get(r.playlistId)->name == "Mix");
    CHECK(p.get(r.playlistId)->createdAt == 1000);
}

TEST_CASE("Import: skips what it cannot match and says what", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music/a.flac");

    std::string file = "http://example.com/x.mp3\nD:/Music/a.flac\n";
    for (int i = 1; i <= 7; ++i) {
        file += "D:/Elsewhere/" + std::to_string(i) + ".flac\n";
    }
    const auto r = importM3u(db, p, file, "D:/Music", "List", 5, true);
    CHECK(r.total == 9);
    CHECK(r.added == 1);
    CHECK(r.remote == 1);
    CHECK(r.notFound == 7);
    REQUIRE(r.examples.size() == 5);  // capped
    CHECK(r.examples[0] == "D:/Elsewhere/1.flac");
    CHECK(trackIds(p, r.playlistId) == Ids{1});
}

TEST_CASE("Import: no match, no playlist", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music/a.flac");

    const auto none = importM3u(db, p, "D:/Other/x.flac\n", "D:/", "List", 5, true);
    CHECK(none.playlistId == 0);
    CHECK(none.added == 0);
    CHECK(none.notFound == 1);
    const auto empty = importM3u(db, p, "#EXTM3U\n", "D:/", "List", 5, true);
    CHECK(empty.playlistId == 0);
    CHECK(empty.total == 0);
    const auto blank = importM3u(db, p, "", "D:/", "List", 5, true);
    CHECK(blank.playlistId == 0);
    CHECK(p.all().empty());
}

TEST_CASE("Import: tracks marked missing still match", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music/a.flac", "", "", 0, true);
    const auto r = importM3u(db, p, "D:/Music/a.flac\n", "D:/", "List", 5, true);
    CHECK(r.added == 1);
    CHECK(trackIds(p, r.playlistId) == Ids{1});
}

TEST_CASE("Import: a second try ignores case, only on request and only when it is unambiguous", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music/Caf\xC3\xA9/Song.flac");
    addTrack(db, 2, "D:/Music/two/X.flac");
    addTrack(db, 3, "D:/Music/two/x.flac");  // two files that differ only by case (possible on Linux)

    const std::string file = "d:\\music\\CAF\xC3\x89\\song.FLAC\nd:/music/two/x.flac\nD:/Music/two/x.flac\n";
    const auto windows = importM3u(db, p, file, "D:/", "W", 5, true);
    CHECK(windows.added == 2);     // the Café song, and the exact "x.flac" match
    CHECK(windows.notFound == 1);  // "d:/music/two/x.flac": two candidates, so none
    CHECK(trackIds(p, windows.playlistId) == Ids{1, 3});

    const auto exactOnly = importM3u(db, p, file, "D:/", "E", 5, false);
    CHECK(exactOnly.added == 1);  // only the exact "D:/Music/two/x.flac"
    CHECK(trackIds(p, exactOnly.playlistId) == Ids{3});
}

TEST_CASE("Import: the name comes from the file, then the caller, then a default", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/a.flac");

    CHECK(importM3u(db, p, "#PLAYLIST:From file\nD:/a.flac\n", "D:/", "Caller", 1, true).name == "From file");
    CHECK(importM3u(db, p, "D:/a.flac\n", "D:/", "  Caller  ", 1, true).name == "Caller");
    CHECK(importM3u(db, p, "D:/a.flac\n", "D:/", "", 1, true).name == "Imported playlist");
    CHECK(importM3u(db, p, "D:/a.flac\n", "D:/", "   ", 1, true).name == "Imported playlist");
    CHECK(p.all().size() == 4);  // a name that is already taken is fine: names need not be unique
}

TEST_CASE("Import: a Windows-1252 file with a relative path", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music/Lists/Beyonc\xC3\xA9/a.flac");
    const auto r = importM3u(db, p, "Beyonc\xE9\\a.flac\n", "D:/Music/Lists", "x", 1, true);
    CHECK(r.added == 1);
}

// ---- export -----------------------------------------------------------------------------------------------------------

TEST_CASE("Export: header, EXTINF lines and relative or absolute paths", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music/a.flac", "Song A", "Artist A", 183400);
    addTrack(db, 2, "D:/Music/Sub/b.flac", "Song B", "", 0);
    addTrack(db, 3, "E:/Other/c.flac", "", "", 1000);
    const auto id = p.create("My list", 1);
    p.add(id, {1, 2, 3, 1}, 1);

    const std::string out = exportM3u8(db, p, id, "D:/Music", false);
    CHECK(out ==
          "#EXTM3U\n#PLAYLIST:My list\n"
          "#EXTINF:183,Artist A - Song A\na.flac\n"
          "#EXTINF:-1,Song B\nSub/b.flac\n"
          "E:/Other/c.flac\n"
          "#EXTINF:183,Artist A - Song A\na.flac\n");

    const std::string win = exportM3u8(db, p, id, "D:/Music", true);
    CHECK(win.find("Sub\\b.flac\n") != std::string::npos);
    CHECK(win.find("E:\\Other\\c.flac\n") != std::string::npos);

    const std::string abs = exportM3u8(db, p, id, "", false);  // no folder known: everything absolute
    CHECK(abs.find("\nD:/Music/a.flac\n") != std::string::npos);
}

TEST_CASE("Export: a folder name is a whole path part, not a prefix", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music2/a.flac", "A", "", 1000);
    const auto id = p.create("L", 1);
    p.add(id, {1}, 1);
    CHECK(exportM3u8(db, p, id, "D:/Music", false).find("\nD:/Music2/a.flac\n") != std::string::npos);
    CHECK(exportM3u8(db, p, id, "D:/Music2", false).find("\na.flac\n") != std::string::npos);
    CHECK(exportM3u8(db, p, id, "D:/Music2/", false).find("\na.flac\n") != std::string::npos);  // trailing slash
}

TEST_CASE("Export: rows whose file is missing are still written", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music/a.flac", "A", "X", 1000, true);
    const auto id = p.create("L", 1);
    p.add(id, {1}, 1);
    CHECK(exportM3u8(db, p, id, "D:/Music", false) == "#EXTM3U\n#PLAYLIST:L\n#EXTINF:1,X - A\na.flac\n");
}

TEST_CASE("Export: odd text is made safe", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    addTrack(db, 1, "D:/Music/#1/a.flac", "Two\nLines", "A\r\nB", 1000);
    const auto id = p.create("Name\nwith break", 1);
    p.add(id, {1}, 1);
    const std::string out = exportM3u8(db, p, id, "D:/Music", false);
    CHECK(out ==
          "#EXTM3U\n#PLAYLIST:Name with break\n#EXTINF:1,A  B - Two Lines\n./#1/a.flac\n");  // "./" keeps '#' from being a comment
    // and the file reads back to the same track
    const auto back = importM3u(db, p, out, "D:/Music", "x", 2, true);
    CHECK(back.name == "Name with break");
    CHECK(trackIds(p, back.playlistId) == Ids{1});
}

TEST_CASE("Export: an unknown playlist gives nothing; an empty one gives a header", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    CHECK(exportM3u8(db, p, 99, "D:/", false).empty());
    const auto id = p.create("Empty", 1);
    CHECK(exportM3u8(db, p, id, "D:/", false) == "#EXTM3U\n#PLAYLIST:Empty\n");
}

TEST_CASE("Export then import gives the same tracks in the same order", "[playlist_io]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);
    for (int i = 1; i <= 6; ++i) {
        addTrack(db, i, (i % 2 ? "D:/Music/Rock/" : "E:/Jazz/") + std::string("t") + std::to_string(i) + ".flac",
                 "T" + std::to_string(i), "A", 1000 * i);
    }
    const auto id = p.create("Round trip", 1);
    p.add(id, {5, 1, 6, 2, 2, 4}, 1);

    for (const bool backslashes : {false, true}) {
        const std::string text = exportM3u8(db, p, id, "D:/Music", backslashes);
        const auto back = importM3u(db, p, text, "D:/Music", "x", 2, true);
        CHECK(back.added == 6);
        CHECK(trackIds(p, back.playlistId) == Ids{5, 1, 6, 2, 2, 4});
    }
}
