#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/library/release.hpp"

namespace mp::core::library::discogs {

// Discogs API (https://www.discogs.com/developers), M7b, D77. Qt-free like musicbrainz.*: this builds the requests and
// reads the answers into the same Release shape, so matching and the diff do not care which source it was. The app sends
// them with the user's personal token in an "Authorization: Discogs token=…" header (never in the URL, so it is not in
// the cache keys), one a second.
//
// NOT TESTED AGAINST THE REAL SERVICE: the parser follows the API documentation and hand-written answers only. The app
// says so where Discogs is offered.

inline constexpr const char* kService = "discogs";
inline constexpr const char* kHost = "https://api.discogs.com";

// Path and query after kHost: a release search by title and artist ("Various Artists" and "" leave the artist out),
// and one release.
std::string searchPath(std::string_view album, std::string_view albumArtist, int limit = 15);
std::string releasePath(std::string_view id);
// A Discogs release id is a plain number; anything else must not be put into a URL.
bool isReleaseId(std::string_view text);

// Search answer -> releases without tracks (id, title, artist from "Artist - Title", year, country, label, format).
std::vector<Release> parseSearch(std::string_view json);
// Release answer -> the release with its tracks (headings dropped; the movements of an "index" track get the work's
// title in front, "Work: I. Allegro", as MusicBrainz writes classical titles), composers ("Composed By") and performers
// from the credits (instrument roles, "Conductor", "Orchestra"…), a credit's "tracks" range honoured. nullopt for
// anything that is not a release.
std::optional<Release> parseRelease(std::string_view json);

// Helpers, public for the tests.
std::string cleanName(std::string_view name);         // "Glenn Gould (2)" -> "Glenn Gould", "Bach*" -> "Bach"
int parseDuration(std::string_view text);             // "4:05" -> 245000, "1:02:03" -> 3723000, "" -> 0
// What a credit's role means: {"composer", ""}, {"performer", "violin"}, {"conductor", ""}, {"ensemble", ""}, or
// {"", ""} for roles that are not about the music (producer, engineer, liner notes...).
std::pair<std::string, std::string> roleOf(std::string_view role);

}  // namespace mp::core::library::discogs
