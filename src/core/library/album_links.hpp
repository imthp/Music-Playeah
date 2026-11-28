#pragma once

#include <cstdint>
#include <string>

namespace mp::core::library {

class Database;

// The MusicBrainz release an album was matched to with "Fix metadata" (M7a stores it as `tag_overrides.source_id` with
// source 'musicbrainz'). Empty when the album was never matched. Used for a public cover URL (Discord status, D103).
std::string releaseMbidForAlbum(Database& db, std::int64_t albumId);

// https://coverartarchive.org/release/<mbid>/front-250, or empty for an empty / malformed id (36-character UUID).
std::string coverArtArchiveUrl(const std::string& releaseMbid);

}  // namespace mp::core::library
