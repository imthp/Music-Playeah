#include "core/library/playlist_io.hpp"

#include <cctype>
#include <cstdint>
#include <exception>
#include <unordered_map>

#include "core/text.hpp"

namespace mp::core::library {

namespace {

// ---- text decoding --------------------------------------------------------------------------------------------------

void appendUtf8(std::string& out, char32_t c) {
    if (c < 0x80) {
        out.push_back(static_cast<char>(c));
    } else if (c < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (c >> 6)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (c >> 12)));
        out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (c >> 18)));
        out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
}

// Strict: no overlong forms, no surrogates, nothing above U+10FFFF.
bool isValidUtf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto b = static_cast<unsigned char>(s[i]);
        std::size_t extra = 0;
        char32_t c = 0;
        if (b < 0x80) {
            ++i;
            continue;
        } else if (b >= 0xC2 && b <= 0xDF) {
            extra = 1;
            c = b & 0x1F;
        } else if (b >= 0xE0 && b <= 0xEF) {
            extra = 2;
            c = b & 0x0F;
        } else if (b >= 0xF0 && b <= 0xF4) {
            extra = 3;
            c = b & 0x07;
        } else {
            return false;
        }
        if (i + extra >= s.size()) {
            return false;  // cut off in the middle of a character
        }
        for (std::size_t k = 1; k <= extra; ++k) {
            const auto cb = static_cast<unsigned char>(s[i + k]);
            if ((cb & 0xC0) != 0x80) {
                return false;
            }
            c = (c << 6) | (cb & 0x3F);
        }
        if ((extra == 2 && c < 0x800) || (extra == 3 && c < 0x10000) || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
            return false;
        }
        i += extra + 1;
    }
    return true;
}

// Windows-1252 0x80..0x9F; the rest of 0xA0..0xFF is the same as Latin-1. The five undefined slots map to the C1 controls.
constexpr char32_t kCp1252[32] = {0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                  0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                  0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

std::string fromCp1252(std::string_view s) {
    std::string out;
    out.reserve(s.size() + s.size() / 4);
    for (const char ch : s) {
        const auto b = static_cast<unsigned char>(ch);
        appendUtf8(out, b >= 0x80 && b <= 0x9F ? kCp1252[b - 0x80] : static_cast<char32_t>(b));
    }
    return out;
}

std::string fromUtf16(std::string_view s, bool littleEndian) {
    std::string out;
    const std::size_t units = s.size() / 2;
    auto unit = [&](std::size_t i) -> char32_t {
        const auto a = static_cast<unsigned char>(s[2 * i]);
        const auto b = static_cast<unsigned char>(s[2 * i + 1]);
        return littleEndian ? static_cast<char32_t>(a | (b << 8)) : static_cast<char32_t>((a << 8) | b);
    };
    for (std::size_t i = 0; i < units; ++i) {
        char32_t c = unit(i);
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < units) {
            const char32_t low = unit(i + 1);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                ++i;
            }
        }
        if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;  // a lone surrogate
        }
        appendUtf8(out, c);
    }
    return out;
}

// ---- parsing helpers ------------------------------------------------------------------------------------------------

std::string trimAscii(std::string_view s) {
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) {
        ++a;
    }
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) {
        --b;
    }
    return std::string(s.substr(a, b - a));
}

bool startsWithNoCase(std::string_view s, std::string_view prefix) {
    if (s.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string percentDecode(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hexValue(s[i + 1]) >= 0 && hexValue(s[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hexValue(s[i + 1]) * 16 + hexValue(s[i + 2])));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

bool isDriveLetter(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; }

// "http://x" has a scheme (two or more letters, digits, + - . before "://"); "D://x" does not, it is a drive.
bool hasUrlScheme(std::string_view s, std::string_view& scheme) {
    const auto pos = s.find("://");
    if (pos == std::string_view::npos || pos < 2) {
        return false;
    }
    for (std::size_t i = 0; i < pos; ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (!(std::isalnum(c) || c == '+' || c == '-' || c == '.')) {
            return false;
        }
    }
    scheme = s.substr(0, pos);
    return true;
}

// "file:///D:/a%20b.flac" -> "D:/a b.flac"; "file:///home/x/a.flac" -> "/home/x/a.flac"; "file://server/share/a.flac" -> "//server/share/a.flac".
std::string pathFromFileUrl(std::string_view url) {
    std::string rest = percentDecode(url.substr(7));  // after "file://"
    if (rest.size() >= 3 && rest[0] == '/' && isDriveLetter(rest[1]) && (rest[2] == ':' || rest[2] == '|')) {
        rest.erase(0, 1);  // "/D:/..." -> "D:/..."
        if (rest.size() >= 2 && rest[1] == '|') {
            rest[1] = ':';
        }
        return rest;
    }
    if (!rest.empty() && rest[0] == '/') {
        return rest;  // empty host: an absolute path
    }
    if (startsWithNoCase(rest, "localhost/")) {
        return rest.substr(9);
    }
    return "//" + rest;  // a network share
}

// ---- path resolving -------------------------------------------------------------------------------------------------

std::vector<std::string> splitParts(std::string_view s) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= s.size()) {
        const auto end = s.find('/', start);
        const auto stop = end == std::string_view::npos ? s.size() : end;
        parts.emplace_back(s.substr(start, stop - start));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return parts;
}

// prefix: "" (rooted POSIX path, or a path with no root at all), "D:" (drive) or "//" (network share).
struct Root {
    std::string prefix;
    std::string rest;  // what follows the prefix, '/' separators
    bool rooted = false;
};

Root splitRoot(std::string_view p) {
    Root r;
    if (p.size() >= 2 && isDriveLetter(p[0]) && p[1] == ':') {
        r.prefix = std::string(p.substr(0, 2));
        r.rest = std::string(p.substr(2));
        r.rooted = true;
    } else if (p.size() >= 2 && p[0] == '/' && p[1] == '/') {
        r.prefix = "//";
        r.rest = std::string(p.substr(2));
        r.rooted = true;
    } else if (!p.empty() && p[0] == '/') {
        r.rest = std::string(p);
        r.rooted = true;
    } else {
        r.rest = std::string(p);
    }
    return r;
}

// Joins and cleans: drops empty parts and ".", folds "..", never climbs above the root.
std::string assemble(const std::string& prefix, bool rooted, const std::vector<std::string>& parts) {
    std::vector<std::string> kept;
    for (const auto& part : parts) {
        if (part.empty() || part == ".") {
            continue;
        }
        if (part == "..") {
            if (!kept.empty() && kept.back() != "..") {
                kept.pop_back();
            } else if (!rooted) {
                kept.push_back(part);
            }
            continue;
        }
        kept.push_back(part);
    }
    std::string out = prefix;
    if (prefix == "//") {
        // "//server/share/..." : the first part is the server, no extra slash
    } else if (rooted) {
        out += '/';
    }
    for (std::size_t i = 0; i < kept.size(); ++i) {
        if (i > 0) {
            out += '/';
        }
        out += kept[i];
    }
    if (prefix.empty() && rooted && kept.empty()) {
        return "/";
    }
    return out;
}

// ---- export helpers -------------------------------------------------------------------------------------------------

std::string oneLine(std::string s) {
    for (char& c : s) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return s;
}

std::string pathForExport(const std::string& stored, std::string_view fileDir, bool backslashes) {
    std::string out = stored;
    if (!fileDir.empty()) {
        std::string dir(fileDir);
        while (dir.size() > 1 && dir.back() == '/') {
            dir.pop_back();
        }
        if (stored.size() > dir.size() + 1 && stored.compare(0, dir.size(), dir) == 0 && stored[dir.size()] == '/') {
            out = stored.substr(dir.size() + 1);
            if (out[0] == '#') {
                out = "./" + out;  // a line that starts with '#' would be read as a comment
            }
        }
    }
    if (backslashes) {
        for (char& c : out) {
            if (c == '/') {
                c = '\\';
            }
        }
    }
    return out;
}

}  // namespace

// ---- public: reading ------------------------------------------------------------------------------------------------

std::string decodePlaylistText(std::string_view bytes) {
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF && static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        return std::string(bytes.substr(3));
    }
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE) {
        return fromUtf16(bytes.substr(2), true);
    }
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFE && static_cast<unsigned char>(bytes[1]) == 0xFF) {
        return fromUtf16(bytes.substr(2), false);
    }
    if (isValidUtf8(bytes)) {
        return std::string(bytes);
    }
    return fromCp1252(bytes);
}

M3uFile parseM3u(std::string_view text) {
    M3uFile file;
    std::size_t i = 0;
    while (i < text.size()) {
        std::size_t end = i;
        while (end < text.size() && text[end] != '\n' && text[end] != '\r') {
            ++end;
        }
        const std::string line = trimAscii(text.substr(i, end - i));
        i = end + 1;
        if (line.empty()) {
            continue;
        }
        if (line[0] == '#') {
            if (startsWithNoCase(line, "#PLAYLIST:") && file.name.empty()) {
                file.name = trimAscii(std::string_view(line).substr(10));
            }
            continue;
        }
        M3uEntry entry;
        std::string_view scheme;
        if (hasUrlScheme(line, scheme)) {
            if (startsWithNoCase(scheme, "file") && scheme.size() == 4) {
                entry.path = pathFromFileUrl(line);
            } else {
                entry.path = line;
                entry.remote = true;
            }
        } else {
            entry.path = line;
        }
        file.entries.push_back(std::move(entry));
    }
    return file;
}

std::string resolvePlaylistPath(std::string_view entry, std::string_view playlistDir) {
    std::string p(entry);
    for (char& c : p) {
        if (c == '\\') {
            c = '/';
        }
    }
    p = trimAscii(p);
    if (p.empty()) {
        return {};
    }
    Root root = splitRoot(p);
    const Root dirRoot = splitRoot(playlistDir);
    if (root.rooted && root.prefix.size() == 2 && root.prefix != "//" && !root.rest.empty() && root.rest[0] != '/') {
        root.rest.insert(root.rest.begin(), '/');  // "D:a.flac" -> "D:/a.flac"
    }
    if (root.rooted && root.prefix.empty() && dirRoot.prefix.size() == 2 && dirRoot.prefix != "//") {
        root.prefix = dirRoot.prefix;  // "/Music/a.flac" next to "D:/Lists" -> "D:/Music/a.flac"
    }
    if (root.rooted) {
        return assemble(root.prefix, true, splitParts(root.rest));
    }
    // Relative: start from the playlist's folder.
    std::vector<std::string> parts = splitParts(dirRoot.rest);
    for (auto& part : splitParts(root.rest)) {
        parts.push_back(std::move(part));
    }
    return assemble(dirRoot.prefix, dirRoot.rooted, parts);
}

// ---- public: import -------------------------------------------------------------------------------------------------

ImportReport importM3u(Database& db, Playlists& playlists, std::string_view bytes, std::string_view playlistDir,
                       std::string_view name, std::int64_t nowSeconds, bool caseInsensitive) {
    const M3uFile file = parseM3u(decodePlaylistText(bytes));

    ImportReport report;
    report.name = trimAscii(file.name.empty() ? name : std::string_view(file.name));
    if (report.name.empty()) {
        report.name = "Imported playlist";
    }
    report.total = static_cast<int>(file.entries.size());

    Statement exact = db.prepare("SELECT id FROM tracks WHERE path = ?1");
    // Built the first time an exact lookup fails: folded path -> track id, or -1 when two tracks fold to the same text.
    std::unordered_map<std::string, std::int64_t> folded;
    bool foldedBuilt = false;

    std::vector<std::int64_t> ids;
    for (const M3uEntry& entry : file.entries) {
        if (entry.remote) {
            ++report.remote;
            continue;
        }
        const std::string resolved = resolvePlaylistPath(entry.path, playlistDir);
        std::int64_t found = 0;
        if (!resolved.empty()) {
            exact.bind(1, resolved);
            if (exact.step()) {
                found = exact.getInt(0);
            }
            exact.reset();
        }
        if (found == 0 && caseInsensitive && !resolved.empty()) {
            if (!foldedBuilt) {
                Statement all = db.prepare("SELECT id, path FROM tracks");
                while (all.step()) {
                    const auto key = normalizeText(all.getText(1));
                    const auto [it, inserted] = folded.try_emplace(key, all.getInt(0));
                    if (!inserted) {
                        it->second = -1;
                    }
                }
                foldedBuilt = true;
            }
            const auto it = folded.find(normalizeText(resolved));
            if (it != folded.end() && it->second > 0) {
                found = it->second;
            }
        }
        if (found > 0) {
            ids.push_back(found);
        } else {
            ++report.notFound;
            if (report.examples.size() < 5) {
                report.examples.push_back(resolved.empty() ? entry.path : resolved);
            }
        }
    }
    report.added = static_cast<int>(ids.size());
    if (ids.empty()) {
        return report;
    }

    // create() and add() each run their own transaction, so there is none around both; undo the create if add fails.
    report.playlistId = playlists.create(report.name, nowSeconds);
    try {
        playlists.add(report.playlistId, ids, nowSeconds);
    } catch (...) {
        try {
            playlists.remove(report.playlistId);
        } catch (...) {
        }
        report.playlistId = 0;
        throw;
    }
    return report;
}

// ---- public: export -------------------------------------------------------------------------------------------------

std::string exportM3u8(Database& db, Playlists& playlists, std::int64_t id, std::string_view fileDir, bool backslashes) {
    const auto info = playlists.get(id);
    if (!info) {
        return {};
    }
    std::string out = "#EXTM3U\n#PLAYLIST:" + oneLine(info->name) + "\n";
    Statement track = db.prepare("SELECT path, title, artist, duration_ms FROM tracks WHERE id = ?1");
    for (const PlaylistItem& item : playlists.items(id)) {
        track.bind(1, item.trackId);
        if (track.step()) {
            const std::string path = track.getText(0);
            const std::string title = oneLine(track.getText(1));
            const std::string artist = oneLine(track.getText(2));
            const std::int64_t ms = track.getInt(3);
            if (!title.empty()) {
                const std::int64_t seconds = ms > 0 ? (ms + 500) / 1000 : -1;
                out += "#EXTINF:" + std::to_string(seconds) + "," + (artist.empty() ? title : artist + " - " + title) + "\n";
            }
            out += pathForExport(path, fileDir, backslashes) + "\n";
        }
        track.reset();
    }
    return out;
}

}  // namespace mp::core::library
