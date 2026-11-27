#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "core/library/database.hpp"
#include "core/library/playlists.hpp"

namespace mp::core::library {

// ---- Playlist files: M3U / M3U8 import and export (M5 follow-up, D57) ---------------------------------------------
//
// Playlists live in the database (D56); a file is only a way in and out. Import never touches the library: a line that
// does not match a track we already know is skipped and counted. Export writes every row of the playlist, files that
// are missing right now included, so the list is whole again when the drive comes back (D28).
//
// Everything here is plain text and strings: no filesystem calls, so it behaves the same on every OS and is easy to test.

// ---- Reading --------------------------------------------------------------------------------------------------------

// One non-comment line of the file.
struct M3uEntry {
    std::string path;     // as written (a file:// URL is already turned into a path); not yet resolved
    bool remote = false;  // http://, rtsp://, ...: cannot be matched to a file, import skips it
};

struct M3uFile {
    std::string name;  // from "#PLAYLIST:<name>", "" if absent
    std::vector<M3uEntry> entries;
};

// Bytes of a playlist file -> UTF-8. A UTF-8 byte-order mark is dropped; UTF-16 (with BOM) is converted; text that is
// valid UTF-8 is kept; anything else is read as Windows-1252 (what an old ".m3u" written by Windows usually is).
std::string decodePlaylistText(std::string_view bytes);

// Splits UTF-8 text into lines (\n, \r\n or \r), skips blanks and "#..." lines except "#PLAYLIST:". Entry text is
// trimmed. "file:///D:/a%20b.flac" becomes "D:/a b.flac".
M3uFile parseM3u(std::string_view utf8Text);

// Turns an entry into the form the library stores (UTF-8, '/' separators, "." and ".." resolved, no trailing slash):
//   - '\' counts as a separator on every OS (a Windows playlist opened elsewhere still works);
//   - a relative path is taken from `playlistDir` (the folder the playlist file is in, stored form);
//   - "\Music\a.flac" (rooted, no drive) gets the drive of `playlistDir`;
//   - "D:a.flac" (drive-relative) is treated as "D:/a.flac".
// "" for an empty entry.
std::string resolvePlaylistPath(std::string_view entry, std::string_view playlistDir);

// ---- Import ---------------------------------------------------------------------------------------------------------

struct ImportReport {
    std::int64_t playlistId = 0;  // 0 when nothing matched: then no playlist was created
    std::string name;             // the name it got
    int total = 0;                // entries in the file
    int added = 0;                // matched a track
    int remote = 0;               // skipped because they are URLs
    int notFound = 0;             // skipped because the path is not a track in the library (remote ones not counted)
    std::vector<std::string> examples;  // up to 5 resolved paths that were not found, for the message
};

// Reads `bytes` (a whole file), matches every path against `tracks.path` and creates one playlist with the matches in file
// order (duplicates kept). Tracks that are marked missing still match. A path is matched exactly first; with
// `caseInsensitive` (Windows) a second try ignores case, but only when that finds exactly one track. `name` is used when
// the file has no "#PLAYLIST:" line (the caller passes the file name without extension); an empty one becomes
// "Imported playlist". No playlist is created if nothing matched.
ImportReport importM3u(Database& db, Playlists& playlists, std::string_view bytes, std::string_view playlistDir,
                       std::string_view name, std::int64_t nowSeconds, bool caseInsensitive);

// ---- Export ---------------------------------------------------------------------------------------------------------

// The playlist as M3U8 text (UTF-8, no byte-order mark, '\n' line ends): "#EXTM3U", "#PLAYLIST:<name>", then per row an
// "#EXTINF:<seconds>,<artist> - <title>" line (when the title is known) and the path. A path inside `fileDir` (the folder
// the file will be saved in) is written relative to it, so the folder can move; any other path is absolute.
// `backslashes` writes '\' instead of '/' (Windows). "" for an unknown playlist.
std::string exportM3u8(Database& db, Playlists& playlists, std::int64_t id, std::string_view fileDir, bool backslashes);

}  // namespace mp::core::library
