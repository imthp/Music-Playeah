#include "core/lastfm/discovery.hpp"

#include <algorithm>
#include <cctype>

#include <nlohmann/json.hpp>

#include "core/text.hpp"

namespace mp::core::lastfm {

using library::Statement;
using library::Transaction;
using nlohmann::json;

namespace {

std::int64_t intOf(const json& v) {
    if (v.is_number_integer()) {
        return v.get<std::int64_t>();
    }
    if (v.is_number()) {
        return static_cast<std::int64_t>(v.get<double>());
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

double doubleOf(const json& v) {
    if (v.is_number()) {
        return v.get<double>();
    }
    if (v.is_string()) {
        try {
            return std::stod(v.get<std::string>());
        } catch (...) {
            return 0;
        }
    }
    return 0;
}

std::string nameOf(const json& v) {
    if (v.is_string()) {
        return v.get<std::string>();
    }
    if (v.is_object()) {
        for (const char* key : {"name", "#text"}) {
            const auto it = v.find(key);
            if (it != v.end() && it->is_string()) {
                return it->get<std::string>();
            }
        }
    }
    return {};
}

// Last.fm sends a list as an array, but a list of one as a bare object.
template <typename Fn>
void each(const json& node, Fn&& fn) {
    if (node.is_array()) {
        for (const auto& item : node) {
            fn(item);
        }
    } else if (node.is_object()) {
        fn(node);
    }
}

json parseObject(std::string_view text) {
    json root = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) {
        return json();
    }
    return root;
}

}  // namespace

// ---- requests ---------------------------------------------------------------------------------------------------------

Params similarArtistsParams(std::string_view apiKey, std::string_view artist, int limit) {
    return {{"method", "artist.getSimilar"},
            {"artist", std::string(artist)},
            {"api_key", std::string(apiKey)},
            {"autocorrect", "1"},
            {"limit", std::to_string(std::clamp(limit, 1, 100))}};
}

Params similarTracksParams(std::string_view apiKey, std::string_view artist, std::string_view track, int limit) {
    return {{"method", "track.getSimilar"},
            {"artist", std::string(artist)},
            {"track", std::string(track)},
            {"api_key", std::string(apiKey)},
            {"autocorrect", "1"},
            {"limit", std::to_string(std::clamp(limit, 1, 100))}};
}

Params artistInfoParams(std::string_view apiKey, std::string_view artist) {
    return {{"method", "artist.getInfo"},
            {"artist", std::string(artist)},
            {"api_key", std::string(apiKey)},
            {"autocorrect", "1"},
            {"lang", "en"}};
}

Params lovedTracksParams(std::string_view apiKey, std::string_view user, int page, int limit) {
    return {{"method", "user.getLovedTracks"},
            {"user", std::string(user)},
            {"api_key", std::string(apiKey)},
            {"limit", std::to_string(std::clamp(limit, 1, kLovedPageSize))},
            {"page", std::to_string(std::max(page, 1))}};
}

Params loveParams(std::string_view apiKey, std::string_view sessionKey, std::string_view artist, std::string_view track, bool love) {
    return {{"method", love ? "track.love" : "track.unlove"},
            {"artist", std::string(artist)},
            {"track", std::string(track)},
            {"api_key", std::string(apiKey)},
            {"sk", std::string(sessionKey)}};
}

// ---- answers ----------------------------------------------------------------------------------------------------------

std::optional<std::vector<SimilarArtist>> parseSimilarArtists(std::string_view text) {
    const json root = parseObject(text);
    const auto sim = root.find("similarartists");
    if (!root.is_object() || sim == root.end() || !sim->is_object()) {
        return std::nullopt;
    }
    std::vector<SimilarArtist> out;
    if (const auto list = sim->find("artist"); list != sim->end()) {
        each(*list, [&](const json& a) {
            SimilarArtist s;
            s.name = a.value("name", std::string());
            if (s.name.empty()) {
                return;
            }
            s.match = std::clamp(doubleOf(a.value("match", json())), 0.0, 1.0);
            s.mbid = a.value("mbid", std::string());
            out.push_back(std::move(s));
        });
    }
    return out;
}

std::optional<std::vector<SimilarTrack>> parseSimilarTracks(std::string_view text) {
    const json root = parseObject(text);
    const auto sim = root.find("similartracks");
    if (!root.is_object() || sim == root.end() || !sim->is_object()) {
        return std::nullopt;
    }
    std::vector<SimilarTrack> out;
    if (const auto list = sim->find("track"); list != sim->end()) {
        each(*list, [&](const json& t) {
            SimilarTrack s;
            s.title = t.value("name", std::string());
            if (const auto a = t.find("artist"); a != t.end()) {
                s.artist = nameOf(*a);
            }
            if (s.title.empty() || s.artist.empty()) {
                return;
            }
            s.match = std::clamp(doubleOf(t.value("match", json())), 0.0, 1.0);
            out.push_back(std::move(s));
        });
    }
    return out;
}

std::string plainBio(std::string_view text) {
    // Cut the "Read more on Last.fm" link and whatever follows it first, so a stray "<a" is not needed to find it.
    std::string s(text);
    for (const char* marker : {"<a href", "<a "}) {
        const auto at = s.find(marker);
        if (at != std::string::npos) {
            s.erase(at);
            break;
        }
    }
    std::string out;
    bool inTag = false;
    for (const char c : s) {
        if (c == '<') {
            inTag = true;
        } else if (c == '>' && inTag) {
            inTag = false;
        } else if (!inTag) {
            out += c;
        }
    }
    auto replaceAll = [&](const std::string& from, const std::string& to) {
        std::size_t at = 0;
        while ((at = out.find(from, at)) != std::string::npos) {
            out.replace(at, from.size(), to);
            at += to.size();
        }
    };
    replaceAll("&quot;", "\"");
    replaceAll("&#39;", "'");
    replaceAll("&apos;", "'");
    replaceAll("&lt;", "<");
    replaceAll("&gt;", ">");
    replaceAll("&nbsp;", " ");
    replaceAll("&amp;", "&");  // last, so "&amp;lt;" stays "&lt;"
    return trimText(out);
}

std::optional<ArtistBio> parseArtistInfo(std::string_view text) {
    const json root = parseObject(text);
    const auto artist = root.find("artist");
    if (!root.is_object() || artist == root.end() || !artist->is_object()) {
        return std::nullopt;
    }
    ArtistBio bio;
    bio.name = artist->value("name", std::string());
    bio.url = artist->value("url", std::string());
    if (const auto b = artist->find("bio"); b != artist->end() && b->is_object()) {
        bio.summary = plainBio(b->value("summary", std::string()));
    }
    if (const auto tags = artist->find("tags"); tags != artist->end() && tags->is_object()) {
        if (const auto list = tags->find("tag"); list != tags->end()) {
            each(*list, [&](const json& t) {
                const std::string name = t.value("name", std::string());
                if (!name.empty()) {
                    bio.tags.push_back(name);
                }
            });
        }
    }
    return bio;
}

std::optional<LovedPage> parseLovedTracks(std::string_view text) {
    const json root = parseObject(text);
    const auto loved = root.find("lovedtracks");
    if (!root.is_object() || loved == root.end() || !loved->is_object()) {
        return std::nullopt;
    }
    LovedPage page;
    if (const auto attr = loved->find("@attr"); attr != loved->end() && attr->is_object()) {
        page.page = static_cast<int>(std::max<std::int64_t>(1, intOf(attr->value("page", json()))));
        page.totalPages = static_cast<int>(std::max<std::int64_t>(1, intOf(attr->value("totalPages", json()))));
        page.total = static_cast<int>(intOf(attr->value("total", json())));
    }
    if (const auto list = loved->find("track"); list != loved->end()) {
        each(*list, [&](const json& t) {
            LovedEntry e;
            e.title = t.value("name", std::string());
            if (const auto a = t.find("artist"); a != t.end()) {
                e.artist = nameOf(*a);
            }
            if (const auto d = t.find("date"); d != t.end() && d->is_object()) {
                e.lovedAt = intOf(d->value("uts", json()));
            }
            if (!e.title.empty() && !e.artist.empty()) {
                page.entries.push_back(std::move(e));
            }
        });
    }
    return page;
}

// ---- loved tracks <-> likes -----------------------------------------------------------------------------------------

LovedCounts applyLoved(library::Database& db, const TrackMatcher& matcher, const std::vector<LovedEntry>& entries, std::int64_t now) {
    LovedCounts counts;
    Transaction tx(db);
    Statement exists = db.prepare("SELECT 1 FROM likes WHERE kind = 'track' AND ref_id = ?1");
    Statement insert = db.prepare("INSERT OR IGNORE INTO likes(kind, ref_id, liked_at) VALUES ('track', ?1, ?2)");
    for (const LovedEntry& e : entries) {
        const auto match = matcher.find(e.artist, e.title, "");
        if (!match) {
            ++counts.unmatched;
            continue;
        }
        exists.reset();
        exists.bind(1, match->trackId);
        if (exists.step()) {
            ++counts.already;
            ++counts.matched;
            continue;
        }
        insert.reset();
        insert.bind(1, match->trackId).bind(2, e.lovedAt > 0 ? e.lovedAt : now);
        insert.run();
        ++counts.matched;
    }
    tx.commit();
    return counts;
}

void enqueueLove(library::Database& db, std::string_view artist, std::string_view track, bool love, std::int64_t now) {
    Transaction tx(db);
    {
        // Only the newest wish for one song matters: a like and an unlike before sending cancel out, so drop the older one.
        Statement del = db.prepare("DELETE FROM love_outbox WHERE artist = ?1 AND track = ?2");
        del.bind(1, artist).bind(2, track);
        del.run();
    }
    {
        Statement ins = db.prepare("INSERT INTO love_outbox(artist, track, love, created_at) VALUES (?1, ?2, ?3, ?4)");
        ins.bind(1, artist).bind(2, track).bind(3, love ? 1 : 0).bind(4, now);
        ins.run();
    }
    tx.commit();
}

std::vector<PendingLove> pendingLoves(library::Database& db, int limit) {
    std::vector<PendingLove> out;
    Statement s = db.prepare("SELECT id, artist, track, love, attempts FROM love_outbox ORDER BY id LIMIT ?1");
    s.bind(1, limit);
    while (s.step()) {
        out.push_back({s.getInt(0), s.getText(1), s.getText(2), s.getInt(3) != 0, static_cast<int>(s.getInt(4))});
    }
    return out;
}

void removePendingLove(library::Database& db, std::int64_t id) {
    Statement s = db.prepare("DELETE FROM love_outbox WHERE id = ?1");
    s.bind(1, id);
    s.run();
}

void notePendingLoveFailed(library::Database& db, std::int64_t id) {
    Statement s = db.prepare("UPDATE love_outbox SET attempts = attempts + 1 WHERE id = ?1");
    s.bind(1, id);
    s.run();
}

std::int64_t pendingLoveCount(library::Database& db) { return db.scalarInt("SELECT COUNT(*) FROM love_outbox"); }

int enqueueAllLikedTracks(library::Database& db, std::int64_t now) {
    std::vector<std::pair<std::string, std::string>> songs;
    {
        Statement s = db.prepare(
            "SELECT t.artist, t.title FROM likes l JOIN v_tracks t ON t.id = l.ref_id "
            "WHERE l.kind = 'track' AND t.artist <> '' AND t.title <> '' ORDER BY l.liked_at");
        while (s.step()) {
            songs.emplace_back(s.getText(0), s.getText(1));
        }
    }
    for (const auto& [artist, title] : songs) {
        enqueueLove(db, artist, title, true, now);
    }
    return static_cast<int>(songs.size());
}

std::optional<std::pair<std::string, std::string>> trackNames(library::Database& db, std::int64_t trackId) {
    Statement s = db.prepare("SELECT artist, title FROM v_tracks WHERE id = ?1");
    s.bind(1, trackId);
    if (!s.step()) {
        return std::nullopt;
    }
    return std::make_pair(s.getText(0), s.getText(1));
}

}  // namespace mp::core::lastfm
