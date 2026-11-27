#include <catch2/catch_test_macros.hpp>

#include "core/library/database.hpp"
#include "core/library/playlists.hpp"
#include "library_fixtures.hpp"

using namespace mp::core::library;
using mp::test::TempDir;

namespace {

// A database with tracks 1..n (never deleted by a scan, D28, so a playlist can point at them).
void addTracks(Database& db, int n) {
    for (int i = 1; i <= n; ++i) {
        db.exec("INSERT INTO tracks(id, path, mtime, size, added_at) VALUES (" + std::to_string(i) + ", '/t" +
                std::to_string(i) + ".flac', 1, 1, 1)");
    }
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

TEST_CASE("Create, rename and delete a playlist", "[playlists]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    Playlists p(db);

    const auto a = p.create("  Night drive  ", 100);
    const auto b = p.create("", 101);
    REQUIRE(p.get(a).has_value());
    CHECK(p.get(a)->name == "Night drive");  // trimmed
    CHECK(p.get(b)->name == "New playlist");

    CHECK(p.rename(a, "Late night", 200));
    CHECK(p.get(a)->name == "Late night");
    CHECK(p.get(a)->updatedAt == 200);
    CHECK_FALSE(p.rename(a, "   ", 300));  // an empty name is refused
    CHECK(p.get(a)->name == "Late night");
    CHECK_FALSE(p.rename(999, "x", 300));

    CHECK(p.remove(b));
    CHECK_FALSE(p.remove(b));
    CHECK_FALSE(p.get(b).has_value());
}

TEST_CASE("Playlists list A-Z ignoring case, with their track counts", "[playlists]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    addTracks(db, 3);
    Playlists p(db);
    const auto z = p.create("zeta", 1);
    p.create("Alpha", 2);
    p.create("beta", 3);
    p.add(z, {1, 2, 3}, 4);

    const auto all = p.all();
    REQUIRE(all.size() == 3);
    CHECK(all[0].name == "Alpha");
    CHECK(all[1].name == "beta");
    CHECK(all[2].name == "zeta");
    CHECK(all[2].trackCount == 3);
    CHECK(all[0].trackCount == 0);
}

TEST_CASE("Tracks are added in order; the same track may be added twice; unknown tracks are skipped", "[playlists]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    addTracks(db, 3);
    Playlists p(db);
    const auto id = p.create("P", 1);

    CHECK(p.add(id, {3, 1}, 2) == 2);
    CHECK(p.add(id, {1, 999, 2}, 3) == 2);  // 999 does not exist
    CHECK(trackIds(p, id) == Ids{3, 1, 1, 2});
    const auto items = p.items(id);
    for (std::size_t i = 0; i < items.size(); ++i) {
        CHECK(items[i].position == static_cast<std::int64_t>(i));
    }
    CHECK(items[1].itemId != items[2].itemId);  // two rows for track 1
    CHECK(p.add(999, {1}, 4) == 0);             // unknown playlist
    CHECK(p.get(id)->trackCount == 4);
    CHECK(p.playlistsWithTrack(1) == 1);
}

TEST_CASE("Removing a row closes the gap and touches only that row", "[playlists]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    addTracks(db, 4);
    Playlists p(db);
    const auto id = p.create("P", 1);
    p.add(id, {1, 2, 1, 3}, 2);
    const auto items = p.items(id);

    CHECK(p.removeItem(id, items[2].itemId, 5));  // the second copy of track 1
    CHECK(trackIds(p, id) == Ids{1, 2, 3});
    CHECK(p.items(id)[2].position == 2);
    CHECK_FALSE(p.removeItem(id, items[2].itemId, 6));  // gone already
    CHECK_FALSE(p.removeItem(id + 1, items[0].itemId, 6));  // another playlist's id space
    CHECK(trackIds(p, id) == Ids{1, 2, 3});
}

TEST_CASE("Moving a row", "[playlists]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    addTracks(db, 4);
    Playlists p(db);
    const auto id = p.create("P", 1);
    p.add(id, {1, 2, 3, 4}, 2);
    auto rowOf = [&](std::int64_t track) {
        for (const auto& i : p.items(id)) {
            if (i.trackId == track) return i.itemId;
        }
        return std::int64_t{0};
    };

    CHECK(p.moveItem(id, rowOf(4), 0, 3));
    CHECK(trackIds(p, id) == Ids{4, 1, 2, 3});
    CHECK(p.moveItem(id, rowOf(4), 2, 3));
    CHECK(trackIds(p, id) == Ids{1, 2, 4, 3});
    CHECK(p.moveItem(id, rowOf(1), 99, 3));  // clamped to the end
    CHECK(trackIds(p, id) == Ids{2, 4, 3, 1});
    CHECK(p.moveItem(id, rowOf(1), -5, 3));  // clamped to the start
    CHECK(trackIds(p, id) == Ids{1, 2, 4, 3});
    CHECK_FALSE(p.moveItem(id, 12345, 0, 3));
    const auto items = p.items(id);
    for (std::size_t i = 0; i < items.size(); ++i) {
        CHECK(items[i].position == static_cast<std::int64_t>(i));
    }
}

TEST_CASE("Deleting a playlist removes its rows and no other playlist's", "[playlists]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    addTracks(db, 2);
    Playlists p(db);
    const auto a = p.create("A", 1);
    const auto b = p.create("B", 1);
    p.add(a, {1, 2}, 2);
    p.add(b, {2}, 2);
    CHECK(p.remove(a));
    CHECK(db.scalarInt("SELECT COUNT(*) FROM playlist_items") == 1);
    CHECK(trackIds(p, b) == Ids{2});
    CHECK(p.playlistsWithTrack(1) == 0);
    p.clear(b, 9);
    CHECK(p.items(b).empty());
}

TEST_CASE("A track whose file is missing stays in the playlist (D28)", "[playlists]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    addTracks(db, 2);
    Playlists p(db);
    const auto id = p.create("P", 1);
    p.add(id, {1, 2}, 2);
    db.exec("UPDATE tracks SET missing_since = 5 WHERE id = 1");  // what a scan does to a vanished file
    CHECK(trackIds(p, id) == Ids{1, 2});
}

TEST_CASE("The schema is at version 8 and v7 databases upgrade", "[playlists]") {
    TempDir dir;
    Database db(dir.path() / "lib.db");
    db.migrate();
    CHECK(Database::latestVersion() >= 8);
    CHECK(db.userVersion() == Database::latestVersion());
}
