#include "core/library/history.hpp"

#include <algorithm>
#include <unordered_map>

#include <set>

#include "core/lastfm/history_import.hpp"
#include "core/text.hpp"

namespace mp::core::library {

namespace {

using lastfm::artistKey;
using lastfm::matchKey;
using lastfm::kUnknownDurationS;

// The cover of an external play: Last.fm's picture, else the Cover Art Archive's front cover of the release Last.fm named
// (Last.fm has no picture for many releases, notably classical ones, but often knows their MusicBrainz id). A release
// without a cover there simply shows the blank tile.
const std::string kExternalCover =
    "CASE WHEN image_url <> '' THEN image_url WHEN album_mbid <> '' THEN "
    "'https://coverartarchive.org/release/' || album_mbid || '/front-250' ELSE '' END";
// What a period query sees of the external plays (M8b), under the same names as `plays` so {P} fits both.
// An external play with no known length counts as 3.5 minutes.
const std::string kExternal =
    "(SELECT id, played_at AS started_at, COALESCE(duration_s, " + std::to_string(kUnknownDurationS) +
    ") * 1000 AS played_ms, artist, artist_key, title, title_key, album, album_key, " + kExternalCover +
    " AS image_url FROM external_plays)";
// Plays and external plays together, for the queries that only look at when and for how long.
const std::string kEvents =
    "(SELECT started_at, played_ms, completed FROM plays UNION ALL SELECT played_at, COALESCE(duration_s, " +
    std::to_string(kUnknownDurationS) + ") * 1000, 1 FROM external_plays)";

// Candidates fetched per side when two lists are merged by name: every artist, however many.
constexpr int kMergeLimit = 100000;
constexpr char kKeySep = '\x1f';

// Plays in the period joined to their (effective) track. {P} is the period condition (see prepareFor).
constexpr const char* kInPeriod = " FROM plays p JOIN v_tracks t ON t.id = p.track_id WHERE {P} ";

}  // namespace

std::string History::events() const { return includeExternal_ ? kEvents : std::string("plays"); }

Statement History::prepareFor(const Period& p, std::string sql) {
    // ?1 / ?2 = the period; with an hour range also ?8 (day modifier), ?9, ?10 (first and last hour, inclusive).
    const auto at = sql.find("{P}");
    const bool filtered = at != std::string::npos && p.hasHours();
    if (at != std::string::npos) {
        // ?9 > ?10 wraps past midnight (22 .. 1): either side of it.
        sql.replace(at, 3, filtered ? "p.started_at >= ?1 AND p.started_at < ?2 AND "
                                      "(CASE WHEN ?9 <= ?10 THEN CAST(strftime('%H', p.started_at, 'unixepoch', ?8) AS INTEGER) BETWEEN ?9 AND ?10 "
                                      "ELSE CAST(strftime('%H', p.started_at, 'unixepoch', ?8) AS INTEGER) NOT BETWEEN ?10 + 1 AND ?9 - 1 END)"
                                    : "p.started_at >= ?1 AND p.started_at < ?2");
    }
    Statement s = db_.prepare(sql);
    s.bind(1, p.from).bind(2, p.to);
    if (filtered) {
        s.bind(8, dayModifier_).bind(9, p.hourFrom).bind(10, p.hourTo);
    }
    return s;
}

std::int64_t History::log(const playback::FinishedPlay& play) {
    Statement s = db_.prepare("INSERT INTO plays(track_id, started_at, played_ms, completed) VALUES (?1, ?2, ?3, ?4)");
    s.bind(1, play.trackId).bind(2, play.startedAt).bind(3, play.playedMs).bind(4, play.completed ? 1 : 0);
    s.run();
    return db_.lastInsertRowId();
}

bool History::remove(std::int64_t playId) {
    const bool external = playId >= kExternalPlayIdBase;
    Statement s = db_.prepare(external ? "DELETE FROM external_plays WHERE id = ?1" : "DELETE FROM plays WHERE id = ?1");
    s.bind(1, external ? playId - kExternalPlayIdBase : playId);
    s.run();
    return db_.changes() > 0;
}

std::vector<HistoryRow> History::recent(int limit, std::optional<std::pair<std::int64_t, std::int64_t>> before) {
    std::vector<HistoryRow> out;
    if (limit <= 0) {
        return out;
    }
    std::string sql =
        "SELECT * FROM (SELECT p.id AS id, p.track_id AS track_id, p.started_at AS started_at, p.played_ms AS played_ms, "
        "p.completed AS completed, t.title AS title, t.artist AS artist, COALESCE(al.title, t.album) AS album, "
        "COALESCE(t.album_id, 0) AS album_id, COALESCE(o.image_hash, al.art_hash, '') AS art, t.duration_ms AS duration_ms, "
        "COALESCE(t.work_id, 0) AS work_id, t.missing_since IS NOT NULL AS missing, 0 AS external, '' AS image_url "
        "FROM plays p JOIN v_tracks t ON t.id = p.track_id LEFT JOIN albums al ON al.id = t.album_id "
        "LEFT JOIN image_overrides o ON o.kind = 'album' AND o.ref_id = t.album_id ";
    if (includeExternal_) {
        sql += "UNION ALL SELECT e.id + " + std::to_string(kExternalPlayIdBase) +
               ", 0, e.played_at, COALESCE(e.duration_s, " + std::to_string(kUnknownDurationS) +
               ") * 1000, 1, e.title, e.artist, e.album, 0, '', COALESCE(e.duration_s, " + std::to_string(kUnknownDurationS) +
               ") * 1000, 0, 0, 1, " + kExternalCover + " FROM external_plays e ";
    }
    sql += ") ";
    if (before) {
        sql += "WHERE (started_at, id) < (?2, ?3) ";
    }
    sql += "ORDER BY started_at DESC, id DESC LIMIT ?1";
    Statement s = db_.prepare(sql);
    s.bind(1, limit);
    if (before) {
        s.bind(2, before->first).bind(3, before->second);
    }
    while (s.step()) {
        HistoryRow r;
        r.playId = s.getInt(0);
        r.trackId = s.getInt(1);
        r.startedAt = s.getInt(2);
        r.playedMs = s.getInt(3);
        r.completed = s.getInt(4) != 0;
        r.title = s.getText(5);
        r.artist = s.getText(6);
        r.album = s.getText(7);
        r.albumId = s.getInt(8);
        r.artHash = s.getText(9);
        r.durationMs = s.getInt(10);
        r.workId = s.getInt(11);
        r.missing = s.getInt(12) != 0;
        r.external = s.getInt(13) != 0;
        r.imageUrl = s.getText(14);
        out.push_back(std::move(r));
    }
    return out;
}

std::int64_t History::playCount() {
    return db_.scalarInt("SELECT COUNT(*) FROM plays") + (includeExternal_ ? db_.scalarInt("SELECT COUNT(*) FROM external_plays") : 0);
}

std::int64_t History::firstPlayAt() {
    const std::int64_t own = db_.scalarInt("SELECT COALESCE(MIN(started_at), 0) FROM plays");
    const std::int64_t other = includeExternal_ ? db_.scalarInt("SELECT COALESCE(MIN(played_at), 0) FROM external_plays") : 0;
    return own == 0 ? other : (other == 0 ? own : std::min(own, other));
}

HistoryTotals History::totals(const Period& p) {
    HistoryTotals out;
    {
        Statement s = prepareFor(p, 
            "SELECT COALESCE(SUM(p.played_ms), 0), COUNT(*), COALESCE(SUM(p.completed), 0), COUNT(DISTINCT t.artist_id), "
            "COUNT(DISTINCT date(p.started_at, 'unixepoch', ?3))" + std::string(kInPeriod));
        s.bind(3, dayModifier_);
        if (s.step()) {
            out.listeningMs = s.getInt(0);
            out.plays = s.getInt(1);
            out.completed = s.getInt(2);
            out.artists = s.getInt(3);
            out.days = s.getInt(4);
        }
    }
    if (includeExternal_) {
        // Listening outside the app: its plays and time, and the days and artists it adds.
        {
            Statement s = prepareFor(p, "SELECT COUNT(*), COALESCE(SUM(p.played_ms), 0) FROM " + kExternal + " p WHERE {P}");
            if (s.step()) {
                out.externalPlays = s.getInt(0);
                out.externalMs = s.getInt(1);
            }
        }
        out.plays += out.externalPlays;
        out.completed += out.externalPlays;
        out.listeningMs += out.externalMs;
        if (out.externalPlays > 0) {
            Statement days = prepareFor(p, "SELECT COUNT(DISTINCT date(p.started_at, 'unixepoch', ?3)) FROM " + kEvents + " p WHERE {P}");
            days.bind(3, dayModifier_);
            if (days.step()) {
                out.days = days.getInt(0);
            }
            // Artists heard: the library's and the outside ones, one when they are the same name.
            std::set<std::string> heard;
            Statement own = prepareFor(p,
                "SELECT DISTINCT a.name FROM plays p JOIN v_tracks t ON t.id = p.track_id JOIN artists a ON a.id = t.artist_id WHERE {P}");
            while (own.step()) {
                heard.insert(artistKey(own.getText(0)));
            }
            Statement ext = prepareFor(p, "SELECT DISTINCT p.artist_key FROM " + kExternal + " p WHERE {P}");
            while (ext.step()) {
                heard.insert(ext.getText(0));
            }
            out.artists = static_cast<std::int64_t>(heard.size());
        }
    }
    if (!p.hasHours()) {
        // Artists whose first play ever falls in the period.
        Statement s = prepareFor(p,
            "SELECT COUNT(*) FROM (SELECT t.artist_id, MIN(p.started_at) AS first FROM plays p JOIN v_tracks t ON t.id = p.track_id "
            "WHERE t.artist_id IS NOT NULL GROUP BY t.artist_id) WHERE first >= ?1 AND first < ?2");
        if (s.step()) {
            out.newArtists = s.getInt(0);
        }
        if (includeExternal_ && out.externalPlays > 0) {
            // First ever, over both: by name, the earliest play of either kind.
            std::unordered_map<std::string, std::int64_t> first;
            auto note = [&](const std::string& key, std::int64_t at) {
                const auto it = first.find(key);
                if (it == first.end() || at < it->second) {
                    first[key] = at;
                }
            };
            Statement own = db_.prepare(
                "SELECT a.name, MIN(p.started_at) FROM plays p JOIN v_tracks t ON t.id = p.track_id JOIN artists a ON a.id = t.artist_id "
                "GROUP BY a.id");
            while (own.step()) {
                note(artistKey(own.getText(0)), own.getInt(1));
            }
            Statement ext = db_.prepare("SELECT artist_key, MIN(played_at) FROM external_plays GROUP BY artist_key");
            while (ext.step()) {
                note(ext.getText(0), ext.getInt(1));
            }
            out.newArtists = static_cast<std::int64_t>(
                std::count_if(first.begin(), first.end(), [&](const auto& kv) { return kv.second >= p.from && kv.second < p.to; }));
        }
    }
    return out;
}

Streak History::longestStreak(const Period& p) {
    // One row per day with a play. julianday() of a date is n.5, so the cast gives consecutive whole numbers.
    Statement s = prepareFor(p, 
        "SELECT d, CAST(julianday(d) AS INTEGER) FROM (SELECT DISTINCT date(p.started_at, 'unixepoch', ?3) AS d"
        " FROM " + events() + " p WHERE {P}) ORDER BY d");
    s.bind(3, dayModifier_);
    Streak best;
    Streak run;
    std::int64_t previousDay = 0;
    while (s.step()) {
        const std::string day = s.getText(0);
        const std::int64_t n = s.getInt(1);
        if (run.days > 0 && n == previousDay + 1) {
            ++run.days;
            run.last = day;
        } else {
            run = Streak{1, day, day};
        }
        if (run.days >= best.days) {  // >=: the latest run wins a tie
            best = run;
        }
        previousDay = n;
    }
    return best;
}

std::vector<DayListening> History::listeningByDay(const Period& p) {
    std::vector<DayListening> out;
    Statement s = prepareFor(p, "SELECT date(p.started_at, 'unixepoch', ?3), SUM(p.played_ms) FROM " + events() + " p WHERE {P} GROUP BY 1 ORDER BY 1");
    s.bind(3, dayModifier_);
    while (s.step()) {
        out.push_back({s.getText(0), s.getInt(1)});
    }
    return out;
}

std::array<std::int64_t, 24> History::listeningByHour(const Period& p) {
    std::array<std::int64_t, 24> out{};
    Statement s = prepareFor(p, 
        "SELECT CAST(strftime('%H', p.started_at, 'unixepoch', ?3) AS INTEGER), SUM(p.played_ms) FROM " + events() + " p "
        "WHERE {P} GROUP BY 1");
    s.bind(3, dayModifier_);
    while (s.step()) {
        const std::int64_t hour = s.getInt(0);
        if (hour >= 0 && hour < 24) {
            out[static_cast<std::size_t>(hour)] = s.getInt(1);
        }
    }
    return out;
}

std::array<std::int64_t, 7> History::listeningByWeekday(const Period& p) {
    std::array<std::int64_t, 7> out{};
    // %w: 0 = Sunday; moved so the week starts on Monday.
    Statement s = prepareFor(p,
        "SELECT (CAST(strftime('%w', p.started_at, 'unixepoch', ?3) AS INTEGER) + 6) % 7, SUM(p.played_ms) FROM " + events() + " p "
        "WHERE {P} GROUP BY 1");
    s.bind(3, dayModifier_);
    while (s.step()) {
        const std::int64_t day = s.getInt(0);
        if (day >= 0 && day < 7) {
            out[static_cast<std::size_t>(day)] = s.getInt(1);
        }
    }
    return out;
}

std::vector<RankedArtist> History::topArtists(const Period& p, int limit) {
    std::vector<RankedArtist> out;
    Statement s = prepareFor(p, 
        "SELECT a.id, a.name, COUNT(*) AS n, SUM(p.played_ms) AS ms FROM plays p JOIN v_tracks t ON t.id = p.track_id "
        "JOIN artists a ON a.id = t.artist_id WHERE {P} "
        "GROUP BY a.id ORDER BY n DESC, ms DESC, a.sort_name LIMIT ?3");
    s.bind(3, includeExternal_ ? kMergeLimit : limit);
    while (s.step()) {
        out.push_back({s.getInt(0), s.getText(1), s.getInt(2), s.getInt(3), false});
    }
    if (!includeExternal_) {
        return out;
    }
    // Artists you only hear elsewhere, grouped by name; one you also own is the same artist, with both counts.
    std::unordered_map<std::string, std::size_t> byKey;
    for (std::size_t i = 0; i < out.size(); ++i) {
        byKey.emplace(artistKey(out[i].name), i);
    }
    Statement ext = prepareFor(p,
        "SELECT p.artist_key, MAX(p.artist), COUNT(*), SUM(p.played_ms) FROM " + kExternal + " p WHERE {P} GROUP BY p.artist_key");
    while (ext.step()) {
        const std::string key = ext.getText(0);
        const auto it = byKey.find(key);
        if (it != byKey.end()) {
            out[it->second].plays += ext.getInt(2);
            out[it->second].listeningMs += ext.getInt(3);
        } else {
            byKey.emplace(key, out.size());
            out.push_back({0, ext.getText(1), ext.getInt(2), ext.getInt(3), true});
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const RankedArtist& a, const RankedArtist& b) {
        if (a.plays != b.plays) return a.plays > b.plays;
        if (a.listeningMs != b.listeningMs) return a.listeningMs > b.listeningMs;
        return sortName(a.name) < sortName(b.name);
    });
    if (limit >= 0 && out.size() > static_cast<std::size_t>(limit)) {
        out.resize(static_cast<std::size_t>(limit));
    }
    return out;
}

std::vector<RankedAlbum> History::topAlbums(const Period& p, int limit) {
    std::vector<RankedAlbum> out;
    Statement s = prepareFor(p, 
        "SELECT al.id, al.title, al.album_artist, COALESCE(o.image_hash, al.art_hash, ''), COUNT(*) AS n, SUM(p.played_ms) AS ms "
        "FROM plays p JOIN v_tracks t ON t.id = p.track_id JOIN albums al ON al.id = t.album_id "
        "LEFT JOIN image_overrides o ON o.kind = 'album' AND o.ref_id = al.id "
        "WHERE {P} GROUP BY al.id ORDER BY n DESC, ms DESC, al.sort_key LIMIT ?3");
    s.bind(3, includeExternal_ ? kMergeLimit : limit);
    while (s.step()) {
        out.push_back({s.getInt(0), s.getText(1), s.getText(2), s.getText(3), s.getInt(4), s.getInt(5), false, {}});
    }
    if (!includeExternal_) {
        return out;
    }
    // Albums heard elsewhere (the scrobble names an album): the same album when its artist and title match one you own.
    std::unordered_map<std::string, std::size_t> byKey;
    for (std::size_t i = 0; i < out.size(); ++i) {
        byKey.emplace(artistKey(out[i].artist) + kKeySep + matchKey(out[i].title), i);
    }
    Statement ext = prepareFor(p,
        "SELECT p.artist_key, p.album_key, MAX(p.album), MAX(p.artist), COUNT(*), SUM(p.played_ms), MAX(p.image_url) FROM " + kExternal +
        " p WHERE {P} AND p.album_key <> '' GROUP BY p.artist_key, p.album_key");
    while (ext.step()) {
        const std::string key = ext.getText(0) + kKeySep + ext.getText(1);
        const auto it = byKey.find(key);
        if (it != byKey.end()) {
            out[it->second].plays += ext.getInt(4);
            out[it->second].listeningMs += ext.getInt(5);
        } else {
            byKey.emplace(key, out.size());
            out.push_back({0, ext.getText(2), ext.getText(3), {}, ext.getInt(4), ext.getInt(5), true, ext.getText(6)});
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const RankedAlbum& a, const RankedAlbum& b) {
        if (a.plays != b.plays) return a.plays > b.plays;
        if (a.listeningMs != b.listeningMs) return a.listeningMs > b.listeningMs;
        return matchKey(a.title) < matchKey(b.title);
    });
    if (limit >= 0 && out.size() > static_cast<std::size_t>(limit)) {
        out.resize(static_cast<std::size_t>(limit));
    }
    return out;
}

std::vector<RankedTrack> History::topTracks(const Period& p, int limit) {
    std::vector<RankedTrack> out;
    Statement s = prepareFor(p,
        "SELECT p.track_id, COUNT(*) AS n, SUM(p.played_ms) AS ms, MAX(p.started_at) FROM plays p WHERE {P} "
        "GROUP BY p.track_id ORDER BY n DESC, ms DESC, MAX(p.started_at) DESC LIMIT " + std::to_string(limit));
    while (s.step()) {
        RankedTrack t;
        t.id = s.getInt(0);
        t.plays = s.getInt(1);
        t.listeningMs = s.getInt(2);
        t.lastAt = s.getInt(3);
        out.push_back(std::move(t));
    }
    if (!includeExternal_) {
        return out;
    }
    // Songs heard elsewhere are different songs from the library's (a match would have been stored as a play), so the
    // best `limit` of each side hold the best `limit` of both.
    Statement ext = prepareFor(p,
        "SELECT MAX(p.title), MAX(p.artist), MAX(p.album), MAX(p.image_url), COUNT(*) AS n, SUM(p.played_ms) AS ms, MAX(p.started_at) "
        "FROM " + kExternal + " p WHERE {P} GROUP BY p.artist_key, p.title_key ORDER BY n DESC, ms DESC, MAX(p.started_at) DESC LIMIT " +
        std::to_string(limit));
    while (ext.step()) {
        RankedTrack t;
        t.external = true;
        t.title = ext.getText(0);
        t.artist = ext.getText(1);
        t.album = ext.getText(2);
        t.imageUrl = ext.getText(3);
        t.plays = ext.getInt(4);
        t.listeningMs = ext.getInt(5);
        t.lastAt = ext.getInt(6);
        out.push_back(std::move(t));
    }
    std::stable_sort(out.begin(), out.end(), [](const RankedTrack& a, const RankedTrack& b) {
        if (a.plays != b.plays) return a.plays > b.plays;
        if (a.listeningMs != b.listeningMs) return a.listeningMs > b.listeningMs;
        return a.lastAt > b.lastAt;
    });
    if (limit >= 0 && out.size() > static_cast<std::size_t>(limit)) {
        out.resize(static_cast<std::size_t>(limit));
    }
    return out;
}

std::vector<std::string> splitGenres(const std::string& tag) {
    std::vector<std::string> out;
    std::vector<std::string> parts;
    std::string current;
    for (std::size_t i = 0; i < tag.size(); ++i) {
        if (tag[i] == ';') {
            parts.push_back(current);
            current.clear();
        } else if (tag.compare(i, 3, " / ") == 0) {
            parts.push_back(current);
            current.clear();
            i += 2;
        } else {
            current += tag[i];
        }
    }
    parts.push_back(current);
    for (const std::string& part : parts) {
        const std::string name = trimText(part);
        if (name.empty()) {
            continue;
        }
        const std::string key = normalizeText(name);
        const bool seen = std::any_of(out.begin(), out.end(), [&](const std::string& o) { return normalizeText(o) == key; });
        if (!seen) {
            out.push_back(name);
        }
    }
    return out;
}

std::vector<RankedGenre> History::topGenres(const Period& p, int limit) {
    // One row per distinct tag value (a few hundred at most), biggest first so the first spelling met is the one heard most.
    Statement s = prepareFor(p, 
        "SELECT t.genre, COUNT(*), SUM(p.played_ms) FROM plays p JOIN v_tracks t ON t.id = p.track_id "
        "WHERE {P} GROUP BY t.genre ORDER BY SUM(p.played_ms) DESC");
    std::vector<RankedGenre> genres;
    std::unordered_map<std::string, std::size_t> byKey;  // normalized name -> index in `genres`
    auto add = [&](const std::string& name, std::int64_t plays, std::int64_t ms) {
        const std::string key = normalizeText(name);
        const auto it = byKey.find(key);
        if (it == byKey.end()) {
            byKey.emplace(key, genres.size());
            genres.push_back({name, plays, ms});
        } else {
            genres[it->second].plays += plays;
            genres[it->second].listeningMs += ms;
        }
    };
    while (s.step()) {
        const std::vector<std::string> names = splitGenres(s.getText(0));
        const std::int64_t plays = s.getInt(1);
        const std::int64_t ms = s.getInt(2);
        if (names.empty()) {
            add("", plays, ms);
            continue;
        }
        const auto n = static_cast<std::int64_t>(names.size());
        for (std::size_t i = 0; i < names.size(); ++i) {
            // Equal shares; the first genres take the remainder, so nothing is lost to rounding.
            const std::int64_t share = ms / n + (static_cast<std::int64_t>(i) < ms % n ? 1 : 0);
            add(names[i], plays, share);
        }
    }
    std::stable_sort(genres.begin(), genres.end(), [](const RankedGenre& a, const RankedGenre& b) {
        if (a.listeningMs != b.listeningMs) return a.listeningMs > b.listeningMs;
        if (a.plays != b.plays) return a.plays > b.plays;
        return a.name < b.name;
    });
    if (limit >= 0 && genres.size() > static_cast<std::size_t>(limit)) {
        genres.resize(static_cast<std::size_t>(limit));
    }
    return genres;
}

std::vector<RankedWork> History::topWorks(const Period& p, int limit) {
    std::vector<RankedWork> out;
    // Each play is compared with the play just before it in the whole history of the period (whatever it was): the same
    // work from the same album, started no more than 10 minutes after that one ended, continues the listen.
    Statement s = prepareFor(p, 
        "WITH seq AS ("
        "  SELECT p.started_at, p.played_ms, t.work_id, t.album_id,"
        "    LAG(t.work_id)  OVER w AS prev_work,"
        "    LAG(t.album_id) OVER w AS prev_album,"
        "    LAG(p.started_at + p.played_ms / 1000) OVER w AS prev_end"
        "  FROM plays p JOIN v_tracks t ON t.id = p.track_id"
        "  WHERE {P}"
        "  WINDOW w AS (ORDER BY p.started_at, p.id)"
        "), counted AS ("
        "  SELECT work_id, played_ms,"
        "    CASE WHEN prev_work IS work_id AND prev_album IS album_id AND started_at - prev_end <= 600 THEN 0 ELSE 1 END AS opens"
        "  FROM seq WHERE work_id IS NOT NULL"
        ")"
        "SELECT w.id, w.title, COALESCE(w.catalog_no, ''), COALESCE(c.name, ''), SUM(opens) AS listens, COUNT(*), SUM(played_ms) AS ms "
        "FROM counted JOIN works w ON w.id = counted.work_id LEFT JOIN artists c ON c.id = w.composer_id "
        "GROUP BY w.id ORDER BY listens DESC, ms DESC, w.sort_key LIMIT ?3");
    s.bind(3, limit);
    while (s.step()) {
        out.push_back({s.getInt(0), s.getText(1), s.getText(2), s.getText(3), s.getInt(4), s.getInt(5), s.getInt(6)});
    }
    // Each work's most heard recording in the period (a handful of works: one small query each).
    for (auto& w : out) {
        Statement a = prepareFor(p,
            "SELECT al.id, COALESCE(o.image_hash, al.art_hash, '') FROM plays p JOIN v_tracks t ON t.id = p.track_id "
            "JOIN albums al ON al.id = t.album_id LEFT JOIN image_overrides o ON o.kind = 'album' AND o.ref_id = al.id "
            "WHERE {P} AND t.work_id = ?4 GROUP BY al.id ORDER BY COUNT(*) DESC, SUM(p.played_ms) DESC, al.id LIMIT 1");
        a.bind(4, w.id);
        if (a.step()) {
            w.albumId = a.getInt(0);
            w.artHash = a.getText(1);
        }
    }
    return out;
}

}  // namespace mp::core::library
