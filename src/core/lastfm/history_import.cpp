#include "core/lastfm/history_import.hpp"

#include <algorithm>
#include <cctype>

#include <nlohmann/json.hpp>

#include "core/text.hpp"

namespace mp::core::lastfm {

using library::Statement;
using library::Transaction;
using nlohmann::json;

namespace {

constexpr char kSep = '\x1f';

std::string lowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool containsAny(const std::string& hay, std::initializer_list<const char*> words) {
    return std::any_of(words.begin(), words.end(), [&](const char* w) { return hay.find(w) != std::string::npos; });
}

// Last.fm sends numbers as numbers or as strings.
std::int64_t intOf(const json& v) {
    if (v.is_number_integer()) {
        return v.get<std::int64_t>();
    }
    if (v.is_string()) {
        try {
            return std::stoll(v.get<std::string>());
        } catch (...) {
            return 0;
        }
    }
    return 0;
}

// "artist": {"#text": "Name", "mbid": "…"} (the plain form) or {"name": "Name", …} (extended) or just "Name".
std::string nameOf(const json& v) {
    if (v.is_string()) {
        return v.get<std::string>();
    }
    if (v.is_object()) {
        for (const char* key : {"#text", "name"}) {
            const auto it = v.find(key);
            if (it != v.end() && it->is_string()) {
                return it->get<std::string>();
            }
        }
    }
    return {};
}

std::string mbidOf(const json& v) {
    if (v.is_object()) {
        const auto it = v.find("mbid");
        if (it != v.end() && it->is_string()) {
            return it->get<std::string>();
        }
    }
    return {};
}

// Last.fm's grey "no cover" star.
bool isPlaceholderImage(const std::string& url) { return url.find("2a96cbd8b46e442fc41c2b86b821562f") != std::string::npos; }

std::string bestImage(const json& v) {
    std::string best;
    if (v.is_array()) {
        for (const auto& image : v) {  // sizes come small -> extralarge
            const auto it = image.is_object() ? image.find("#text") : image.end();
            if (it != image.end() && it->is_string() && !it->get<std::string>().empty()) {
                best = it->get<std::string>();
            }
        }
    }
    return isPlaceholderImage(best) ? std::string() : best;
}

std::string key2(const std::string& a, const std::string& b) { return a + kSep + b; }

}  // namespace

// ---- keys --------------------------------------------------------------------------------------------------------------------

std::string matchKey(std::string_view text) {
    const std::string folded = normalizeText(text);
    std::string out;
    out.reserve(folded.size() + 4);
    bool space = true;  // no leading space
    auto put = [&](char c) {
        out += c;
        space = false;
    };
    auto gap = [&] {
        if (!space) {
            out += ' ';
            space = true;
        }
    };
    for (const char ch : folded) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 0x80 || std::isalnum(c)) {
            put(ch);
        } else if (c == '&') {
            gap();
            for (const char w : std::string_view("and")) {
                put(w);
            }
            gap();
        } else {
            gap();  // spaces and every other ASCII mark
        }
    }
    if (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

std::string artistKey(std::string_view artist) { return matchKey(sortName(artist)); }

std::string looseTitleKey(std::string_view title) {
    std::string kept;
    int depth = 0;
    for (const char c : title) {
        if (c == '(' || c == '[') {
            ++depth;
        } else if ((c == ')' || c == ']') && depth > 0) {
            --depth;
        } else if (depth == 0) {
            kept += c;
        }
    }
    // "Title - 2011 Remaster", "Title - Live at …", "Title - Radio Edit"
    const std::size_t dash = kept.find(" - ");
    if (dash != std::string::npos) {
        const std::string tail = lowerAscii(kept.substr(dash + 3));
        if (containsAny(tail, {"remaster", "live", "mono", "stereo", "version", "edit", "mix", "deluxe", "bonus", "demo",
                               "single", "radio", "anniversary"})) {
            kept.erase(dash);
        }
    }
    std::string key = matchKey(kept);
    return key.empty() ? matchKey(title) : key;
}

// ---- request and answer ------------------------------------------------------------------------------------------------------

Params recentTracksParams(std::string_view apiKey, std::string_view user, int page, std::int64_t from, std::int64_t to, int limit) {
    Params p = {{"method", "user.getRecentTracks"},
                {"user", std::string(user)},
                {"api_key", std::string(apiKey)},
                {"limit", std::to_string(std::clamp(limit, 1, kRecentPageSize))},
                {"page", std::to_string(std::max(page, 1))}};
    if (from > 0) {
        p.emplace_back("from", std::to_string(from));
    }
    if (to > 0) {
        p.emplace_back("to", std::to_string(to));
    }
    return p;
}

std::string getUrl(const Params& params) {
    std::string url = kEndpoint;
    url += '?';
    for (const auto& [name, value] : params) {
        url += urlEncode(name) + '=' + urlEncode(value) + '&';
    }
    url += "format=json";
    return url;
}

std::optional<RecentPage> parseRecentTracks(std::string_view text) {
    const json root = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) {
        return std::nullopt;
    }
    const auto recent = root.find("recenttracks");
    if (recent == root.end() || !recent->is_object()) {
        return std::nullopt;
    }
    RecentPage page;
    if (const auto attr = recent->find("@attr"); attr != recent->end() && attr->is_object()) {
        page.page = static_cast<int>(std::max<std::int64_t>(1, intOf(attr->value("page", json()))));
        page.totalPages = static_cast<int>(std::max<std::int64_t>(1, intOf(attr->value("totalPages", json()))));
        page.total = static_cast<int>(intOf(attr->value("total", json())));
    }
    const auto tracks = recent->find("track");
    if (tracks == recent->end()) {
        return page;  // a user with no scrobbles in the range: Last.fm sends an empty list or none
    }
    auto read = [&](const json& t) {
        if (!t.is_object()) {
            return;
        }
        // "Now playing" has no date and is not a scrobble yet.
        const auto date = t.find("date");
        if (date == t.end() || !date->is_object()) {
            return;
        }
        ScrobbleEntry e;
        e.playedAt = intOf(date->value("uts", json()));
        e.title = t.value("name", std::string());
        if (const auto a = t.find("artist"); a != t.end()) {
            e.artist = nameOf(*a);
            e.artistMbid = mbidOf(*a);
        }
        if (const auto a = t.find("album"); a != t.end()) {
            e.album = nameOf(*a);
            e.albumMbid = mbidOf(*a);
        }
        e.trackMbid = t.value("mbid", std::string());
        if (const auto i = t.find("image"); i != t.end()) {
            e.imageUrl = bestImage(*i);
        }
        if (e.playedAt > 0) {
            page.entries.push_back(std::move(e));
        }
    };
    if (tracks->is_array()) {
        for (const auto& t : *tracks) {
            read(t);
        }
    } else {
        read(*tracks);  // a single scrobble comes as an object, not a list
    }
    return page;
}

// ---- matching -----------------------------------------------------------------------------------------------------------------

TrackMatcher::TrackMatcher(library::Database& db) {
    Statement s = db.prepare(
        "SELECT t.id, t.artist, t.title, t.album, COALESCE(al.album_artist, ''), t.duration_ms, t.missing_since IS NOT NULL "
        "FROM v_tracks t LEFT JOIN albums al ON al.id = t.album_id ORDER BY t.id");
    while (s.step()) {
        const std::int64_t id = s.getInt(0);
        const std::string artist = s.getText(1);
        const std::string title = s.getText(2);
        const std::string album = s.getText(3);
        const std::string albumArtist = s.getText(4);
        if (title.empty()) {
            continue;
        }
        ++tracks_;
        Candidate c{id, s.getInt(5), matchKey(album), s.getInt(6) != 0};
        const std::string strictTitle = matchKey(title);
        const std::string looseTitle = looseTitleKey(title);
        std::vector<std::string> artists;
        for (const std::string* a : {&artist, &albumArtist}) {
            const std::string k = artistKey(*a);
            if (!k.empty() && std::find(artists.begin(), artists.end(), k) == artists.end()) {
                artists.push_back(k);
            }
        }
        for (const std::string& a : artists) {
            strict_[key2(a, strictTitle)].push_back(c);
            if (looseTitle != strictTitle) {
                loose_[key2(a, looseTitle)].push_back(c);
            }
        }
    }
}

std::optional<TrackMatcher::Match> TrackMatcher::pick(const Index& index, const std::string& key, const std::string& albumKey) const {
    const auto it = index.find(key);
    if (it == index.end() || it->second.empty()) {
        return std::nullopt;
    }
    const Candidate* best = nullptr;
    auto better = [&](const Candidate& a, const Candidate& b) {  // is a better than b?
        const bool aAlbum = !albumKey.empty() && a.albumKey == albumKey;
        const bool bAlbum = !albumKey.empty() && b.albumKey == albumKey;
        if (aAlbum != bAlbum) return aAlbum;
        if (a.missing != b.missing) return !a.missing;
        return a.id < b.id;
    };
    Match m;
    for (const Candidate& c : it->second) {
        if (std::find(m.sameSong.begin(), m.sameSong.end(), c.id) == m.sameSong.end()) {
            m.sameSong.push_back(c.id);
        }
        if (!best || better(c, *best)) {
            best = &c;
        }
    }
    m.trackId = best->id;
    m.durationMs = best->durationMs;
    return m;
}

std::optional<TrackMatcher::Match> TrackMatcher::find(std::string_view artist, std::string_view title, std::string_view album) const {
    const std::string a = artistKey(artist);
    if (a.empty() || title.empty()) {
        return std::nullopt;
    }
    const std::string albumKey = matchKey(album);
    const std::string st = matchKey(title);
    const std::string lt = looseTitleKey(title);
    // Exact title first, then the other spellings (a remaster note on either side).
    if (auto m = pick(strict_, key2(a, st), albumKey)) return m;
    if (lt != st) {
        if (auto m = pick(strict_, key2(a, lt), albumKey)) return m;
    }
    if (auto m = pick(loose_, key2(a, st), albumKey)) return m;
    if (lt != st) {
        if (auto m = pick(loose_, key2(a, lt), albumKey)) return m;
    }
    return std::nullopt;
}

// ---- storing -------------------------------------------------------------------------------------------------------------------

namespace {

// True when this app logged a play of one of these tracks within the same-listen window of `at`.
bool appAlreadyHas(Statement& exists, const std::vector<std::int64_t>& tracks, std::int64_t at) {
    for (const std::int64_t id : tracks) {
        exists.bind(1, id).bind(2, at - kSameListenWindowS).bind(3, at + kSameListenWindowS);
        const bool found = exists.step();
        exists.reset();
        if (found) {
            return true;
        }
    }
    return false;
}

constexpr const char* kExistsSql =
    "SELECT 1 FROM plays WHERE source = 'app' AND track_id = ?1 AND started_at BETWEEN ?2 AND ?3 LIMIT 1";
constexpr const char* kInsertPlaySql =
    "INSERT OR IGNORE INTO plays(track_id, started_at, played_ms, completed, source) VALUES (?1, ?2, ?3, 1, 'lastfm')";

}  // namespace

HistoryImport::HistoryImport(library::Database& db, std::string username) : db_(db), user_(lowerAscii(std::move(username))) {}

void HistoryImport::ensureRow() {
    Statement s = db_.prepare("INSERT OR IGNORE INTO lastfm_import(username) VALUES (?1)");
    s.bind(1, user_);
    s.run();
}

ImportState HistoryImport::state() {
    ensureRow();
    ImportState st;
    st.username = user_;
    Statement s = db_.prepare("SELECT newest_ts, cursor_to, complete, last_run FROM lastfm_import WHERE username = ?1");
    s.bind(1, user_);
    if (s.step()) {
        st.newestTs = s.getInt(0);
        st.cursorTo = s.getInt(1);
        st.complete = s.getInt(2) != 0;
        st.lastRun = s.getInt(3);
    }
    st.matched = db_.scalarInt("SELECT COUNT(*) FROM plays WHERE source = 'lastfm'");
    st.external = db_.scalarInt("SELECT COUNT(*) FROM external_plays");
    st.imported = st.matched + st.external;
    return st;
}

Window HistoryImport::window(std::int64_t now) {
    const ImportState st = state();
    if (st.complete) {
        return {std::max<std::int64_t>(0, st.newestTs - kPullOverlapS), 0};
    }
    return {0, st.cursorTo > 0 ? st.cursorTo : now};
}

ImportCounts HistoryImport::apply(const std::vector<ScrobbleEntry>& page, const TrackMatcher& matcher) {
    ensureRow();
    ImportCounts counts;
    std::int64_t newest = 0;
    std::int64_t oldest = 0;
    Transaction tx(db_);
    Statement exists = db_.prepare(kExistsSql);
    Statement insertPlay = db_.prepare(kInsertPlaySql);
    Statement insertExternal = db_.prepare(
        "INSERT OR IGNORE INTO external_plays(artist, title, album, artist_key, title_key, album_key, artist_mbid, album_mbid, "
        "track_mbid, played_at, image_url) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)");
    for (const ScrobbleEntry& e : page) {
        if (e.playedAt <= 0) {
            continue;
        }
        newest = std::max(newest, e.playedAt);
        oldest = oldest == 0 ? e.playedAt : std::min(oldest, e.playedAt);
        if (e.artist.empty() || e.title.empty()) {
            ++counts.skipped;
            continue;
        }
        if (const auto match = matcher.find(e.artist, e.title, e.album)) {
            if (appAlreadyHas(exists, match->sameSong, e.playedAt)) {
                ++counts.skipped;
                continue;
            }
            insertPlay.bind(1, match->trackId).bind(2, e.playedAt).bind(3, match->durationMs > 0 ? match->durationMs : kUnknownDurationS * 1000);
            insertPlay.run();
            if (db_.changes() > 0) {
                ++counts.matched;
            } else {
                ++counts.skipped;
            }
            continue;
        }
        insertExternal.bind(1, e.artist).bind(2, e.title).bind(3, e.album);
        insertExternal.bind(4, artistKey(e.artist)).bind(5, matchKey(e.title)).bind(6, matchKey(e.album));
        insertExternal.bind(7, e.artistMbid).bind(8, e.albumMbid).bind(9, e.trackMbid).bind(10, e.playedAt).bind(11, e.imageUrl);
        insertExternal.run();
        if (db_.changes() > 0) {
            ++counts.external;
        } else {
            ++counts.skipped;
        }
    }
    {
        // The newest scrobble only ever moves forward; an unfinished full import also remembers how far back it got.
        Statement s = db_.prepare(
            "UPDATE lastfm_import SET newest_ts = MAX(newest_ts, ?2), "
            "cursor_to = CASE WHEN complete = 0 AND ?3 > 0 THEN ?3 ELSE cursor_to END WHERE username = ?1");
        s.bind(1, user_).bind(2, newest).bind(3, oldest);
        s.run();
    }
    tx.commit();
    return counts;
}

void HistoryImport::finishFull(std::int64_t now) {
    ensureRow();
    Statement s = db_.prepare("UPDATE lastfm_import SET complete = 1, cursor_to = 0, last_run = ?2 WHERE username = ?1");
    s.bind(1, user_).bind(2, now);
    s.run();
}

void HistoryImport::finishPull(std::int64_t now) {
    ensureRow();
    Statement s = db_.prepare("UPDATE lastfm_import SET last_run = ?2 WHERE username = ?1");
    s.bind(1, user_).bind(2, now);
    s.run();
}

void HistoryImport::restart() {
    ensureRow();
    Statement s = db_.prepare("UPDATE lastfm_import SET complete = 0, cursor_to = 0, newest_ts = 0 WHERE username = ?1");
    s.bind(1, user_);
    s.run();
}

int rematchExternal(library::Database& db, const TrackMatcher& matcher) {
    struct Row {
        std::int64_t id;
        std::string artist, title, album;
        std::int64_t at;
    };
    std::vector<Row> rows;
    {
        Statement s = db.prepare("SELECT id, artist, title, album, played_at FROM external_plays ORDER BY id");
        while (s.step()) {
            rows.push_back({s.getInt(0), s.getText(1), s.getText(2), s.getText(3), s.getInt(4)});
        }
    }
    int moved = 0;
    Transaction tx(db);
    Statement exists = db.prepare(kExistsSql);
    Statement insertPlay = db.prepare(kInsertPlaySql);
    Statement remove = db.prepare("DELETE FROM external_plays WHERE id = ?1");
    for (const Row& r : rows) {
        const auto match = matcher.find(r.artist, r.title, r.album);
        if (!match) {
            continue;
        }
        if (!appAlreadyHas(exists, match->sameSong, r.at)) {
            insertPlay.bind(1, match->trackId).bind(2, r.at).bind(3, match->durationMs > 0 ? match->durationMs : kUnknownDurationS * 1000);
            insertPlay.run();
        }
        remove.bind(1, r.id);
        remove.run();
        ++moved;
    }
    tx.commit();
    return moved;
}

std::int64_t externalPlayCount(library::Database& db) { return db.scalarInt("SELECT COUNT(*) FROM external_plays"); }

void forgetImported(library::Database& db) {
    Transaction tx(db);
    db.exec("DELETE FROM plays WHERE source = 'lastfm'; DELETE FROM external_plays; DELETE FROM lastfm_import;");
    tx.commit();
}

}  // namespace mp::core::lastfm
