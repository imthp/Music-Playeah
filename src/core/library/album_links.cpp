#include "core/library/album_links.hpp"

#include <algorithm>
#include <cctype>

#include "core/library/database.hpp"

namespace mp::core::library {

std::string releaseMbidForAlbum(Database& db, std::int64_t albumId) {
    if (albumId <= 0) {
        return {};
    }
    // The most common release among the album's corrected tracks (a disc fixed from another release loses).
    auto s = db.prepare(
        "SELECT o.source_id, COUNT(*) AS n FROM tag_overrides o JOIN tracks t ON t.id = o.track_id "
        "WHERE t.album_id = ? AND o.source = 'musicbrainz' AND o.source_id IS NOT NULL AND o.source_id <> '' "
        "GROUP BY o.source_id ORDER BY n DESC, o.source_id LIMIT 1");
    s.bind(1, albumId);
    return s.step() ? s.getText(0) : std::string();
}

std::string coverArtArchiveUrl(const std::string& id) {
    const bool uuid = id.size() == 36 && std::all_of(id.begin(), id.end(), [](char c) {
                          return c == '-' || std::isxdigit(static_cast<unsigned char>(c)) != 0;
                      }) && id[8] == '-' && id[13] == '-' && id[18] == '-' && id[23] == '-';
    return uuid ? "https://coverartarchive.org/release/" + id + "/front-250" : std::string();
}

}  // namespace mp::core::library
