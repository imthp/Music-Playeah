#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/library/database.hpp"

namespace mp::core::library {

// ---- Playlists (SPEC §6, D56) ---------------------------------------------------------------------------------
//
// A playlist is a named, ordered list of tracks. The same track may appear twice, so every row has its own id
// (`itemId`) and is removed or moved by that id. Positions are 0..n-1 without gaps. Tracks are never deleted (D28):
// a track whose file is missing stays in the list and plays again when the drive is back.
// Player-only data: it lives in the database; files only through playlist_io (import / export, D57).

struct PlaylistInfo {
    std::int64_t id = 0;
    std::string name;
    std::int64_t createdAt = 0;   // Unix seconds
    std::int64_t updatedAt = 0;
    std::int64_t trackCount = 0;  // rows, missing files included
};

struct PlaylistItem {
    std::int64_t itemId = 0;
    std::int64_t position = 0;
    std::int64_t trackId = 0;
};

class Playlists {
public:
    explicit Playlists(Database& db) : db_(db) {}

    // The name is trimmed; an empty one becomes "New playlist". Names need not be unique. Returns the new id.
    std::int64_t create(const std::string& name, std::int64_t nowSeconds);
    // False if there is no such playlist or the trimmed name is empty.
    bool rename(std::int64_t id, const std::string& name, std::int64_t nowSeconds);
    bool remove(std::int64_t id);

    // Every playlist, A-Z (case-insensitive), then oldest first.
    std::vector<PlaylistInfo> all();
    std::optional<PlaylistInfo> get(std::int64_t id);
    std::vector<PlaylistItem> items(std::int64_t id);

    // Appends tracks (in the order given, duplicates allowed). Ids that are not in `tracks` are skipped.
    // Returns how many were added; 0 for an unknown playlist.
    int add(std::int64_t id, const std::vector<std::int64_t>& trackIds, std::int64_t nowSeconds);
    bool removeItem(std::int64_t id, std::int64_t itemId, std::int64_t nowSeconds);
    // Moves a row so that it ends up at `toPosition` (clamped to the list). False for an unknown row.
    bool moveItem(std::int64_t id, std::int64_t itemId, std::int64_t toPosition, std::int64_t nowSeconds);
    void clear(std::int64_t id, std::int64_t nowSeconds);

    // How many playlists contain this track (for "already in a playlist" hints and tests).
    std::int64_t playlistsWithTrack(std::int64_t trackId);

private:
    void writeOrder(std::int64_t id, const std::vector<std::int64_t>& itemIdsInOrder);
    void touch(std::int64_t id, std::int64_t nowSeconds);

    Database& db_;
};

}  // namespace mp::core::library
