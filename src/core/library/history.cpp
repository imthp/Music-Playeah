#include "core/library/history.hpp"

#include <algorithm>
#include <unordered_map>

#include "core/text.hpp"

namespace mp::core::library {

namespace {

// Plays in the period joined to their (effective) track. {P} is the period condition (see prepareFor).
constexpr const char* kInPeriod = " FROM plays p JOIN v_tracks t ON t.id = p.track_id WHERE {P} ";

}  // namespace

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
    Statement s = db_.prepare("DELETE FROM plays WHERE id = ?1");
    s.bind(1, playId);
    s.run();
    return db_.changes() > 0;
}

std::vector<HistoryRow> History::recent(int limit, std::optional<std::pair<std::int64_t, std::int64_t>> before) {
    std::vector<HistoryRow> out;
    if (limit <= 0) {
        return out;
    }
    std::string sql =
        "SELECT p.id, p.track_id, p.started_at, p.played_ms, p.completed, t.title, t.artist, COALESCE(al.title, t.album), "
        "COALESCE(t.album_id, 0), COALESCE(o.image_hash, al.art_hash, ''), t.duration_ms, COALESCE(t.work_id, 0), "
        "t.missing_since IS NOT NULL "
        "FROM plays p JOIN v_tracks t ON t.id = p.track_id LEFT JOIN albums al ON al.id = t.album_id "
        "LEFT JOIN image_overrides o ON o.kind = 'album' AND o.ref_id = t.album_id ";
    if (before) {
        sql += "WHERE (p.started_at, p.id) < (?2, ?3) ";
    }
    sql += "ORDER BY p.started_at DESC, p.id DESC LIMIT ?1";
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
        out.push_back(std::move(r));
    }
    return out;
}

std::int64_t History::playCount() { return db_.scalarInt("SELECT COUNT(*) FROM plays"); }

std::int64_t History::firstPlayAt() { return db_.scalarInt("SELECT COALESCE(MIN(started_at), 0) FROM plays"); }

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
    if (!p.hasHours()) {
        // Artists whose first play ever falls in the period.
        Statement s = prepareFor(p,
            "SELECT COUNT(*) FROM (SELECT t.artist_id, MIN(p.started_at) AS first FROM plays p JOIN v_tracks t ON t.id = p.track_id "
            "WHERE t.artist_id IS NOT NULL GROUP BY t.artist_id) WHERE first >= ?1 AND first < ?2");
        if (s.step()) {
            out.newArtists = s.getInt(0);
        }
    }
    return out;
}

Streak History::longestStreak(const Period& p) {
    // One row per day with a play. julianday() of a date is n.5, so the cast gives consecutive whole numbers.
    Statement s = prepareFor(p, 
        "SELECT d, CAST(julianday(d) AS INTEGER) FROM (SELECT DISTINCT date(p.started_at, 'unixepoch', ?3) AS d"
        " FROM plays p WHERE {P}) ORDER BY d");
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
    Statement s = prepareFor(p, "SELECT date(p.started_at, 'unixepoch', ?3), SUM(p.played_ms) FROM plays p WHERE {P} GROUP BY 1 ORDER BY 1");
    s.bind(3, dayModifier_);
    while (s.step()) {
        out.push_back({s.getText(0), s.getInt(1)});
    }
    return out;
}

std::array<std::int64_t, 24> History::listeningByHour(const Period& p) {
    std::array<std::int64_t, 24> out{};
    Statement s = prepareFor(p, 
        "SELECT CAST(strftime('%H', p.started_at, 'unixepoch', ?3) AS INTEGER), SUM(p.played_ms) FROM plays p "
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

std::vector<RankedArtist> History::topArtists(const Period& p, int limit) {
    std::vector<RankedArtist> out;
    Statement s = prepareFor(p, 
        "SELECT a.id, a.name, COUNT(*) AS n, SUM(p.played_ms) AS ms FROM plays p JOIN v_tracks t ON t.id = p.track_id "
        "JOIN artists a ON a.id = t.artist_id WHERE {P} "
        "GROUP BY a.id ORDER BY n DESC, ms DESC, a.sort_name LIMIT ?3");
    s.bind(3, limit);
    while (s.step()) {
        out.push_back({s.getInt(0), s.getText(1), s.getInt(2), s.getInt(3)});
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
    s.bind(3, limit);
    while (s.step()) {
        out.push_back({s.getInt(0), s.getText(1), s.getText(2), s.getText(3), s.getInt(4), s.getInt(5)});
    }
    return out;
}

std::vector<RankedTrack> History::topTracks(const Period& p, int limit) {
    std::vector<RankedTrack> out;
    Statement s = prepareFor(p,
        "SELECT p.track_id, COUNT(*) AS n, SUM(p.played_ms) AS ms FROM plays p WHERE {P} "
        "GROUP BY p.track_id ORDER BY n DESC, ms DESC, MAX(p.started_at) DESC LIMIT " + std::to_string(limit));
    while (s.step()) {
        out.push_back({s.getInt(0), s.getInt(1), s.getInt(2)});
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
    return out;
}

}  // namespace mp::core::library
