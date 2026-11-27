#include "core/library/playlists.hpp"

#include <algorithm>

#include "core/text.hpp"

namespace mp::core::library {

namespace {

std::string trimmed(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

}  // namespace

std::int64_t Playlists::create(const std::string& name, std::int64_t nowSeconds) {
    std::string clean = trimmed(name);
    if (clean.empty()) {
        clean = "New playlist";
    }
    Statement s = db_.prepare("INSERT INTO playlists(name, created_at, updated_at) VALUES (?1, ?2, ?2)");
    s.bind(1, clean).bind(2, nowSeconds);
    s.run();
    return db_.lastInsertRowId();
}

bool Playlists::rename(std::int64_t id, const std::string& name, std::int64_t nowSeconds) {
    const std::string clean = trimmed(name);
    if (clean.empty()) {
        return false;
    }
    Statement s = db_.prepare("UPDATE playlists SET name = ?2, updated_at = ?3 WHERE id = ?1");
    s.bind(1, id).bind(2, clean).bind(3, nowSeconds);
    s.run();
    return db_.changes() > 0;
}

bool Playlists::remove(std::int64_t id) {
    Transaction tx(db_);
    {
        Statement items = db_.prepare("DELETE FROM playlist_items WHERE playlist_id = ?1");  // not relying on the cascade
        items.bind(1, id);
        items.run();
        Statement s = db_.prepare("DELETE FROM playlists WHERE id = ?1");
        s.bind(1, id);
        s.run();
    }
    const bool removed = db_.changes() > 0;
    tx.commit();
    return removed;
}

std::vector<PlaylistInfo> Playlists::all() {
    std::vector<PlaylistInfo> out;
    Statement s = db_.prepare(
        "SELECT p.id, p.name, p.created_at, p.updated_at, (SELECT COUNT(*) FROM playlist_items i WHERE i.playlist_id = p.id) "
        "FROM playlists p");
    while (s.step()) {
        out.push_back({s.getInt(0), s.getText(1), s.getInt(2), s.getInt(3), s.getInt(4)});
    }
    // normalizeText folds case and accents the way the rest of the app sorts names.
    std::stable_sort(out.begin(), out.end(), [](const PlaylistInfo& a, const PlaylistInfo& b) {
        const std::string ka = normalizeText(a.name);
        const std::string kb = normalizeText(b.name);
        if (ka != kb) {
            return ka < kb;
        }
        return a.createdAt < b.createdAt;
    });
    return out;
}

std::optional<PlaylistInfo> Playlists::get(std::int64_t id) {
    Statement s = db_.prepare(
        "SELECT p.id, p.name, p.created_at, p.updated_at, (SELECT COUNT(*) FROM playlist_items i WHERE i.playlist_id = p.id) "
        "FROM playlists p WHERE p.id = ?1");
    s.bind(1, id);
    if (!s.step()) {
        return std::nullopt;
    }
    return PlaylistInfo{s.getInt(0), s.getText(1), s.getInt(2), s.getInt(3), s.getInt(4)};
}

std::vector<PlaylistItem> Playlists::items(std::int64_t id) {
    std::vector<PlaylistItem> out;
    Statement s = db_.prepare("SELECT id, position, track_id FROM playlist_items WHERE playlist_id = ?1 ORDER BY position, id");
    s.bind(1, id);
    while (s.step()) {
        out.push_back({s.getInt(0), s.getInt(1), s.getInt(2)});
    }
    return out;
}

void Playlists::touch(std::int64_t id, std::int64_t nowSeconds) {
    Statement s = db_.prepare("UPDATE playlists SET updated_at = ?2 WHERE id = ?1");
    s.bind(1, id).bind(2, nowSeconds);
    s.run();
}

void Playlists::writeOrder(std::int64_t id, const std::vector<std::int64_t>& itemIdsInOrder) {
    Statement s = db_.prepare("UPDATE playlist_items SET position = ?3 WHERE playlist_id = ?1 AND id = ?2");
    std::int64_t position = 0;
    for (const std::int64_t itemId : itemIdsInOrder) {
        s.bind(1, id).bind(2, itemId).bind(3, position++);
        s.run();
    }
}

int Playlists::add(std::int64_t id, const std::vector<std::int64_t>& trackIds, std::int64_t nowSeconds) {
    if (!get(id)) {
        return 0;
    }
    Transaction tx(db_);
    std::int64_t position = 0;
    {
        Statement count = db_.prepare("SELECT COALESCE(MAX(position) + 1, 0) FROM playlist_items WHERE playlist_id = ?1");
        count.bind(1, id);
        if (count.step()) {
            position = count.getInt(0);
        }
    }
    int added = 0;
    Statement exists = db_.prepare("SELECT 1 FROM tracks WHERE id = ?1");
    Statement insert = db_.prepare("INSERT INTO playlist_items(playlist_id, position, track_id) VALUES (?1, ?2, ?3)");
    for (const std::int64_t trackId : trackIds) {
        exists.bind(1, trackId);
        const bool known = exists.step();
        exists.reset();
        if (!known) {
            continue;
        }
        insert.bind(1, id).bind(2, position++).bind(3, trackId);
        insert.run();
        ++added;
    }
    if (added > 0) {
        touch(id, nowSeconds);
    }
    tx.commit();
    return added;
}

bool Playlists::removeItem(std::int64_t id, std::int64_t itemId, std::int64_t nowSeconds) {
    Transaction tx(db_);
    {
        Statement s = db_.prepare("DELETE FROM playlist_items WHERE playlist_id = ?1 AND id = ?2");
        s.bind(1, id).bind(2, itemId);
        s.run();
    }
    if (db_.changes() == 0) {
        return false;
    }
    std::vector<std::int64_t> order;
    for (const PlaylistItem& item : items(id)) {
        order.push_back(item.itemId);
    }
    writeOrder(id, order);
    touch(id, nowSeconds);
    tx.commit();
    return true;
}

bool Playlists::moveItem(std::int64_t id, std::int64_t itemId, std::int64_t toPosition, std::int64_t nowSeconds) {
    std::vector<std::int64_t> order;
    for (const PlaylistItem& item : items(id)) {
        order.push_back(item.itemId);
    }
    const auto it = std::find(order.begin(), order.end(), itemId);
    if (it == order.end()) {
        return false;
    }
    order.erase(it);
    const auto target = static_cast<std::size_t>(std::clamp<std::int64_t>(toPosition, 0, static_cast<std::int64_t>(order.size())));
    order.insert(order.begin() + static_cast<std::ptrdiff_t>(target), itemId);
    Transaction tx(db_);
    writeOrder(id, order);
    touch(id, nowSeconds);
    tx.commit();
    return true;
}

void Playlists::clear(std::int64_t id, std::int64_t nowSeconds) {
    Transaction tx(db_);
    {
        Statement s = db_.prepare("DELETE FROM playlist_items WHERE playlist_id = ?1");
        s.bind(1, id);
        s.run();
    }
    touch(id, nowSeconds);
    tx.commit();
}

std::int64_t Playlists::playlistsWithTrack(std::int64_t trackId) {
    Statement s = db_.prepare("SELECT COUNT(DISTINCT playlist_id) FROM playlist_items WHERE track_id = ?1");
    s.bind(1, trackId);
    return s.step() ? s.getInt(0) : 0;
}

}  // namespace mp::core::library
