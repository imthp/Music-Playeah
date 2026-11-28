#include "core/library/artist_split.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "core/text.hpp"

namespace mp::core::library {

namespace {

std::string lowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// Splits `text` at every occurrence of any separator (matched without regard to ASCII case). Same byte positions in
// the lowered copy, so the parts keep their own spelling.
std::vector<std::string> splitAt(const std::string& text, const std::vector<std::string>& separators) {
    const std::string lower = lowerAscii(text);
    std::vector<std::string> out;
    std::size_t start = 0;
    std::size_t i = 0;
    while (i < lower.size()) {
        std::size_t hit = 0;
        for (const std::string& sep : separators) {
            if (lower.compare(i, sep.size(), sep) == 0) {
                hit = sep.size();
                break;
            }
        }
        if (hit > 0) {
            out.push_back(text.substr(start, i - start));
            i += hit;
            start = i;
        } else {
            ++i;
        }
    }
    out.push_back(text.substr(start));
    return out;
}

// "B)" from "A (feat. B)": a closing bracket that opens nowhere in the part goes.
std::string tidy(std::string part) {
    part = trimText(part);
    for (const auto& [open, close] : {std::pair{'(', ')'}, std::pair{'[', ']'}}) {
        if (!part.empty() && part.back() == close && part.find(open) == std::string::npos) {
            part.pop_back();
            part = trimText(part);
        }
    }
    return part;
}

std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> out;
    for (std::size_t start = 0; start <= text.size();) {
        const std::size_t nl = std::min(text.find('\n', start), text.size());
        const std::string line = trimText(text.substr(start, nl - start));
        if (!line.empty()) out.push_back(line);
        start = nl + 1;
    }
    return out;
}

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// ---- roles (D85) ----

std::size_t codepointLength(unsigned char lead) {
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    return 4;
}

// Words of a name, folded: "J.S. Bach" -> j s bach; "Rimsky-Korsakov" -> rimsky korsakov. "Bach, Johann Sebastian"
// (surname first, one word before the only comma) is turned round first. Generation and rank words at the end go
// ("Johann Strauss II" -> johann strauss).
std::vector<std::string> nameWords(std::string_view name) {
    std::string text = trimText(name);
    if (const std::size_t comma = text.find(','); comma != std::string::npos && text.find(',', comma + 1) == std::string::npos) {
        const std::string before = trimText(text.substr(0, comma));
        const std::string after = trimText(text.substr(comma + 1));
        if (!before.empty() && !after.empty() && before.find(' ') == std::string::npos) text = after + " " + before;
    }
    const std::string folded = normalizeText(text);
    std::vector<std::string> words;
    std::string word;
    for (const char c : folded) {
        const auto u = static_cast<unsigned char>(c);
        if (u >= 0x80 || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            word += c;
        } else if (!word.empty()) {
            words.push_back(std::move(word));
            word.clear();
        }
    }
    if (!word.empty()) words.push_back(std::move(word));
    static const std::unordered_set<std::string> kTrailing = {"jr", "sr", "i", "ii", "iii", "iv", "the", "elder", "younger"};
    while (words.size() > 1 && kTrailing.count(words.back()) > 0) words.pop_back();
    return words;
}

// "j" and "johann", or two equal words.
bool sameGivenName(const std::string& a, const std::string& b) {
    if (a == b) return true;
    const std::string& shortOne = a.size() < b.size() ? a : b;
    const std::string& longOne = a.size() < b.size() ? b : a;
    return shortOne.size() == codepointLength(static_cast<unsigned char>(shortOne[0])) &&
           longOne.compare(0, shortOne.size(), shortOne) == 0;
}

// Splits a composer tag into people: ";", " / " and " & " ("Lennon & McCartney"). Not ",": "Bach, Johann Sebastian".
void addComposers(const std::string& text, std::vector<std::string>& out) {
    for (const std::string& part : splitAt(text, {";", " / ", " & "})) {
        const std::string p = trimText(part);
        if (!p.empty() && std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
    }
}

// Each track's composers (tag, then its work's), and each album's (all of its tracks').
struct Composers {
    std::unordered_map<std::int64_t, std::vector<std::string>> byTrack;
    std::unordered_map<std::int64_t, std::vector<std::string>> byAlbum;

    explicit Composers(Database& db, std::int64_t onlyAlbum = 0) {
        Statement s = db.prepare(
            "SELECT v.id, v.album_id, v.composer, COALESCE(wa.name, '') FROM v_tags v "
            "LEFT JOIN works w ON w.id = v.work_id LEFT JOIN artists wa ON wa.id = w.composer_id "
            "WHERE (v.composer <> '' OR wa.name IS NOT NULL) AND (?1 = 0 OR v.album_id = ?1)");
        s.bind(1, onlyAlbum);
        while (s.step()) {
            auto& mine = byTrack[s.getInt(0)];
            addComposers(s.getText(2), mine);
            addComposers(s.getText(3), mine);
            if (!s.isNull(1)) {
                auto& album = byAlbum[s.getInt(1)];
                for (const std::string& c : mine) {
                    if (std::find(album.begin(), album.end(), c) == album.end()) album.push_back(c);
                }
            }
        }
    }
};

bool namesAny(const std::string& part, const std::vector<std::string>& composers) {
    return std::any_of(composers.begin(), composers.end(), [&](const std::string& c) { return namesComposer(part, c); });
}

// Everything rebuildArtistLinks and artistSplit need to split any text the library has.
struct SplitContext {
    std::unordered_set<std::string> known;                          // normalized names of artists on their own
    std::unordered_map<std::string, std::vector<std::string>> rules;  // normalized text -> parts
    std::unordered_map<std::string, std::string> ruleSource;
    std::unordered_map<std::string, std::vector<std::string>> tagRules;  // normalized text -> the file's ARTISTS values

    explicit SplitContext(Database& db) {
        Statement names = db.prepare(
            "SELECT artist FROM v_tags WHERE artist <> '' UNION SELECT album_artist FROM v_tags WHERE album_artist <> '' "
            "UNION SELECT a.name FROM credits c JOIN artists a ON a.id = c.artist_id WHERE c.source <> 'split'");
        while (names.step()) {
            known.insert(normalizeText(names.getText(0)));
        }
        Statement r = db.prepare("SELECT name_key, parts, source FROM artist_splits");
        while (r.step()) {
            rules[r.getText(0)] = lines(r.getText(1));
            ruleSource[r.getText(0)] = r.getText(2);
        }
        // The file's own list of names, for the text it came with; not once that text is corrected (the list would
        // describe the old one). The first file wins when two disagree.
        Statement tags = db.prepare(
            "SELECT t.artist, t.artists_raw FROM tracks t JOIN v_tags v ON v.id = t.id "
            "WHERE t.artists_raw <> '' AND t.artist = v.artist AND t.missing_since IS NULL "
            "UNION ALL SELECT t.album_artist, t.album_artists_raw FROM tracks t JOIN v_tags v ON v.id = t.id "
            "WHERE t.album_artists_raw <> '' AND t.album_artist = v.album_artist AND t.missing_since IS NULL");
        while (tags.step()) {
            tagRules.emplace(normalizeText(tags.getText(0)), lines(tags.getText(1)));
        }
    }

    // "manual", "musicbrainz", "discogs", "tag" or "" (the separators).
    std::string sourceOf(const std::string& text) const {
        const std::string key = normalizeText(trimText(text));
        if (const auto it = ruleSource.find(key); it != ruleSource.end()) return it->second;
        if (tagRules.count(key) > 0) return "tag";
        return {};
    }

    std::vector<std::string> split(const std::string& text) const {
        return splitArtistText(
            text, [this](const std::string& key) { return known.count(key) > 0; },
            [this](const std::string& key) {
                if (const auto it = rules.find(key); it != rules.end()) return it->second;
                if (const auto it = tagRules.find(key); it != tagRules.end()) return it->second;
                return std::vector<std::string>();
            });
    }
};

// The parts to link: all of them, less those that name one of `composers` (unless that leaves none, or the user
// split the text by hand).
std::vector<std::string> artistParts(const std::vector<std::string>& parts, const std::string& source,
                                     const std::vector<std::string>& composers) {
    if (source == "manual" || composers.empty()) return parts;
    std::vector<std::string> kept;
    for (const std::string& p : parts) {
        if (!namesAny(p, composers)) kept.push_back(p);
    }
    return kept.empty() ? parts : kept;
}

}  // namespace

std::vector<std::string> splitArtistText(std::string_view text, const std::function<bool(const std::string&)>& isKnown,
                                         const std::function<std::vector<std::string>(const std::string&)>& rule) {
    const std::string whole = trimText(text);
    if (whole.empty()) {
        return {};
    }
    const std::string key = normalizeText(whole);
    if (key == "various artists") {
        return {whole};
    }
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;
    auto push = [&](const std::string& part) {
        const std::string p = tidy(part);
        if (!p.empty() && seen.insert(normalizeText(p)).second) out.push_back(p);
    };

    if (rule) {
        const auto parts = rule(key);
        if (!parts.empty()) {
            for (const std::string& p : parts) push(p);
            return out.empty() ? std::vector<std::string>{whole} : out;
        }
    }

    static const std::vector<std::string> kStrong = {";", " / ", " (feat. ", " [feat. ", " (ft. ", " (featuring ", " feat. ",
                                                     " feat ", " ft. ", " ft ", " featuring "};
    static const std::vector<std::string> kWeak = {",", " & "};
    for (const std::string& part : splitAt(whole, kStrong)) {
        const std::string p = tidy(part);
        if (p.empty()) continue;
        std::vector<std::string> sub;
        for (const std::string& s : splitAt(p, kWeak)) {
            const std::string t = trimText(s);
            if (!t.empty()) sub.push_back(t);
        }
        const bool allKnown = sub.size() >= 2 && isKnown &&
                              std::all_of(sub.begin(), sub.end(), [&](const std::string& s) { return isKnown(normalizeText(s)); });
        if (allKnown) {
            for (const std::string& s : sub) push(s);
        } else {
            push(p);
        }
    }
    return out.empty() ? std::vector<std::string>{whole} : out;
}

bool namesComposer(std::string_view part, std::string_view composer) {
    if (normalizeText(trimText(part)) == normalizeText(trimText(composer))) return true;
    const std::vector<std::string> a = nameWords(part);
    const std::vector<std::string> b = nameWords(composer);
    if (a.empty() || b.empty() || a.back() != b.back()) return false;
    // Every given name or initial of the shorter name has its match in the longer one.
    const auto& fewer = a.size() <= b.size() ? a : b;
    const auto& more = a.size() <= b.size() ? b : a;
    for (std::size_t i = 0; i + 1 < fewer.size(); ++i) {
        bool found = false;
        for (std::size_t j = 0; j + 1 < more.size() && !found; ++j) found = sameGivenName(fewer[i], more[j]);
        if (!found) return false;
    }
    return true;
}

void rebuildArtistLinks(Database& db) {
    const SplitContext ctx(db);
    const Composers composers(db);
    static const std::vector<std::string> kNone;
    auto composersOf = [](const auto& map, std::int64_t id) -> const std::vector<std::string>& {
        const auto it = map.find(id);
        return it == map.end() ? kNone : it->second;
    };

    Statement findArtist = db.prepare("SELECT id FROM artists WHERE name_key = ?1");
    Statement insertArtist = db.prepare("INSERT INTO artists(name, name_key, sort_name) VALUES (?1, ?2, ?3)");
    std::unordered_map<std::string, std::int64_t> ids;
    auto artistId = [&](const std::string& name) {
        const std::string key = normalizeText(name);
        if (const auto it = ids.find(key); it != ids.end()) return it->second;
        findArtist.bind(1, key);
        std::int64_t id = findArtist.step() ? findArtist.getInt(0) : 0;
        findArtist.reset();
        if (id == 0) {
            insertArtist.bind(1, trimText(name)).bind(2, key).bind(3, sortName(name));
            insertArtist.run();
            id = db.lastInsertRowId();
        }
        ids.emplace(key, id);
        return id;
    };
    // text + composers -> part ids (empty: not split). One split per distinct text, one role check per distinct pair.
    std::unordered_map<std::string, std::pair<std::vector<std::string>, std::string>> splits;
    std::unordered_map<std::string, std::vector<std::int64_t>> cache;
    auto partsOf = [&](const std::string& text, const std::vector<std::string>& who) -> const std::vector<std::int64_t>& {
        std::string key = text;
        for (const std::string& c : who) key += '\x1F' + c;
        if (const auto it = cache.find(key); it != cache.end()) return it->second;
        auto found = splits.find(text);
        if (found == splits.end()) found = splits.emplace(text, std::pair{ctx.split(text), ctx.sourceOf(text)}).first;
        const auto& [parts, source] = found->second;
        std::vector<std::int64_t> out;
        if (parts.size() >= 2) {
            for (const std::string& p : artistParts(parts, source, who)) out.push_back(artistId(p));
        }
        return cache.emplace(std::move(key), std::move(out)).first->second;
    };

    db.exec("DELETE FROM credits WHERE source = 'split'");
    db.exec("DELETE FROM album_artists");
    {
        std::vector<std::pair<std::int64_t, std::string>> rows;
        Statement s = db.prepare("SELECT id, artist FROM v_tags WHERE artist <> ''");
        while (s.step()) rows.emplace_back(s.getInt(0), s.getText(1));
        Statement insert = db.prepare("INSERT INTO credits(track_id, artist_id, role, instrument, source) VALUES (?1, ?2, 'artist', NULL, 'split')");
        for (const auto& [trackId, text] : rows) {
            for (const std::int64_t who : partsOf(text, composersOf(composers.byTrack, trackId))) {
                insert.bind(1, trackId).bind(2, who);
                insert.run();
            }
        }
    }
    {
        std::vector<std::pair<std::int64_t, std::string>> rows;
        Statement s = db.prepare("SELECT id, album_artist FROM albums WHERE album_artist <> ''");
        while (s.step()) rows.emplace_back(s.getInt(0), s.getText(1));
        Statement insert = db.prepare("INSERT OR IGNORE INTO album_artists(album_id, artist_id, position) VALUES (?1, ?2, ?3)");
        for (const auto& [albumId, text] : rows) {
            int position = 0;
            for (const std::int64_t who : partsOf(text, composersOf(composers.byAlbum, albumId))) {
                insert.bind(1, albumId).bind(2, who).bind(3, position++);
                insert.run();
            }
        }
    }
    db.exec("INSERT OR REPLACE INTO meta(key, value) VALUES ('artist_links', '1')");
}

void setArtistSplit(Database& db, std::string_view text, const std::vector<std::string>& parts, std::string_view source) {
    const std::string whole = trimText(text);
    const std::string key = normalizeText(whole);
    if (key.empty()) {
        return;
    }
    Transaction tx(db);
    if (source != "manual") {
        Statement s = db.prepare("SELECT source FROM artist_splits WHERE name_key = ?1");
        s.bind(1, key);
        if (s.step() && s.getText(0) == "manual") {
            return;  // the user's own word stays (the transaction rolls back: nothing was written)
        }
    }
    std::string joined;
    for (const std::string& p : parts) {
        const std::string t = trimText(p);
        if (!t.empty()) joined += (joined.empty() ? "" : "\n") + t;
    }
    if (joined.empty()) {
        Statement drop = db.prepare("DELETE FROM artist_splits WHERE name_key = ?1");
        drop.bind(1, key);
        drop.run();
    } else {
        Statement put = db.prepare(
            "INSERT INTO artist_splits(name_key, name, parts, source, updated_at) VALUES (?1, ?2, ?3, ?4, ?5) "
            "ON CONFLICT(name_key) DO UPDATE SET name = excluded.name, parts = excluded.parts, source = excluded.source, "
            "updated_at = excluded.updated_at");
        put.bind(1, key).bind(2, whole).bind(3, joined).bind(4, source).bind(5, nowSeconds());
        put.run();
    }
    rebuildArtistLinks(db);
    tx.commit();
}

ArtistSplitState artistSplit(Database& db, std::string_view text, std::int64_t albumId) {
    ArtistSplitState out;
    out.text = trimText(text);
    const SplitContext ctx(db);
    out.parts = ctx.split(out.text);
    out.rule = ctx.sourceOf(out.text);
    if (albumId > 0 && out.parts.size() >= 2) {
        const Composers composers(db, albumId);
        const auto it = composers.byAlbum.find(albumId);
        if (it != composers.byAlbum.end()) {
            const auto kept = artistParts(out.parts, out.rule, it->second);
            for (const std::string& p : out.parts) {
                if (std::find(kept.begin(), kept.end(), p) == kept.end()) out.composerParts.push_back(p);
            }
        }
    }
    return out;
}

}  // namespace mp::core::library
