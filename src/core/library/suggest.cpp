#include "core/library/suggest.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "core/lastfm/history_import.hpp"
#include "core/lastfm/lastfm.hpp"
#include "core/text.hpp"

namespace mp::core::library::suggest {

using lastfm::artistKey;
using lastfm::matchKey;

namespace {

bool isVarious(std::string_view artist) { return normalizeText(artist) == "various artists"; }

std::string songKey(std::string_view artist, std::string_view title) {
    return artistKey(artist) + '\x1F' + matchKey(title);
}

std::string lastfmArtistUrl(std::string_view name) {
    std::string encoded = lastfm::urlEncode(name);
    std::string out;
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (encoded.compare(i, 3, "%20") == 0) {
            out += '+';
            i += 2;
        } else {
            out += encoded[i];
        }
    }
    return "https://www.last.fm/music/" + out;
}

struct LibraryAlbum {
    std::int64_t id = 0;
    std::string title;
    std::string artist;
    std::string key;
    int year = 0;
    std::string artHash;
    std::int64_t lastPlay = 0;  // 0 = never played
};

std::vector<LibraryAlbum> loadAlbums(Database& db) {
    std::vector<LibraryAlbum> out;
    Statement s = db.prepare(
        "SELECT al.id, al.title, "
        "COALESCE(NULLIF(al.album_artist, ''), (SELECT t2.artist FROM v_tracks t2 WHERE t2.album_id = al.id AND t2.missing_since IS NULL LIMIT 1), ''), "
        "al.year, COALESCE(al.art_hash, ''), "
        "COALESCE((SELECT MAX(p.started_at) FROM plays p JOIN tracks pt ON pt.id = p.track_id WHERE pt.album_id = al.id), 0) "
        "FROM albums al WHERE EXISTS (SELECT 1 FROM tracks t WHERE t.album_id = al.id AND t.missing_since IS NULL) ORDER BY al.id");
    while (s.step()) {
        LibraryAlbum a;
        a.id = s.getInt(0);
        a.title = s.getText(1);
        a.artist = s.getText(2);
        a.year = static_cast<int>(s.getInt(3));
        a.artHash = s.getText(4);
        a.lastPlay = s.getInt(5);
        a.key = artistKey(a.artist);
        out.push_back(std::move(a));
    }
    return out;
}

bool playedRecently(std::int64_t lastPlay, std::int64_t now, std::int64_t window) { return lastPlay > 0 && now - lastPlay < window; }

std::int64_t lastPlayOfTracks(Database& db, const std::vector<std::int64_t>& ids) {
    std::int64_t last = 0;
    Statement s = db.prepare("SELECT COALESCE(MAX(started_at), 0) FROM plays WHERE track_id = ?1");
    for (const std::int64_t id : ids) {
        s.reset();
        s.bind(1, id);
        if (s.step()) {
            last = std::max(last, s.getInt(0));
        }
    }
    return last;
}

struct TrackRow {
    std::int64_t id = 0;
    std::string title;
    std::string artist;
    std::int64_t albumId = 0;
    std::int64_t workId = 0;
};

std::optional<TrackRow> trackRow(Database& db, std::int64_t id) {
    Statement s = db.prepare("SELECT id, title, artist, COALESCE(album_id, 0), COALESCE(work_id, 0) FROM v_tracks WHERE id = ?1");
    s.bind(1, id);
    if (!s.step()) {
        return std::nullopt;
    }
    return TrackRow{s.getInt(0), s.getText(1), s.getText(2), s.getInt(3), s.getInt(4)};
}

}  // namespace

// ---- seeds ---------------------------------------------------------------------------------------------------------------

Seeds loadSeeds(Database& db, std::int64_t now) {
    struct A {
        std::string name;
        int plays = 0;
        int likedTracks = 0;
        int likedAlbums = 0;
        bool likedArtist = false;
        bool fromLibrary = false;
    };
    std::map<std::string, A> artists;  // by artistKey
    auto touch = [&](const std::string& name, bool library) -> A* {
        if (name.empty() || isVarious(name)) {
            return nullptr;
        }
        A& a = artists[artistKey(name)];
        if (a.name.empty() || (library && !a.fromLibrary)) {
            a.name = name;
            a.fromLibrary = a.fromLibrary || library;
        }
        return &a;
    };
    const std::int64_t since = now - static_cast<std::int64_t>(kSeedDays) * 24 * 3600;

    struct T {
        std::string artist;
        std::string title;
        int plays = 0;
        bool liked = false;
    };
    std::map<std::string, T> tracks;  // by songKey
    auto touchTrack = [&](const std::string& artist, const std::string& title) -> T* {
        if (artist.empty() || title.empty()) {
            return nullptr;
        }
        T& t = tracks[songKey(artist, title)];
        if (t.artist.empty()) {
            t.artist = artist;
            t.title = title;
        }
        return &t;
    };

    {
        Statement s = db.prepare(
            "SELECT t.artist, t.title, COUNT(*) FROM plays p JOIN v_tracks t ON t.id = p.track_id "
            "WHERE p.started_at >= ?1 AND t.artist <> '' GROUP BY t.id");
        s.bind(1, since);
        while (s.step()) {
            const int n = static_cast<int>(s.getInt(2));
            if (A* a = touch(s.getText(0), true)) a->plays += n;
            if (T* t = touchTrack(s.getText(0), s.getText(1))) t->plays += n;
        }
    }
    {
        Statement s = db.prepare("SELECT artist, title, COUNT(*) FROM external_plays WHERE played_at >= ?1 GROUP BY artist_key, title_key");
        s.bind(1, since);
        while (s.step()) {
            const int n = static_cast<int>(s.getInt(2));
            if (A* a = touch(s.getText(0), false)) a->plays += n;
            if (T* t = touchTrack(s.getText(0), s.getText(1))) t->plays += n;
        }
    }
    {
        Statement s = db.prepare(
            "SELECT t.artist, t.title FROM likes l JOIN v_tracks t ON t.id = l.ref_id WHERE l.kind = 'track' AND t.missing_since IS NULL");
        while (s.step()) {
            if (A* a = touch(s.getText(0), true)) ++a->likedTracks;
            if (T* t = touchTrack(s.getText(0), s.getText(1))) t->liked = true;
        }
    }
    {
        Statement s = db.prepare("SELECT ar.name FROM likes l JOIN artists ar ON ar.id = l.ref_id WHERE l.kind = 'artist'");
        while (s.step()) {
            if (A* a = touch(s.getText(0), true)) a->likedArtist = true;
        }
    }
    {
        Statement s = db.prepare(
            "SELECT COALESCE(NULLIF(al.album_artist, ''), (SELECT t2.artist FROM v_tracks t2 WHERE t2.album_id = al.id LIMIT 1), '') "
            "FROM likes l JOIN albums al ON al.id = l.ref_id WHERE l.kind = 'album'");
        while (s.step()) {
            if (A* a = touch(s.getText(0), true)) ++a->likedAlbums;
        }
    }

    Seeds seeds;
    int maxPlays = 0;
    for (const auto& [key, a] : artists) maxPlays = std::max(maxPlays, a.plays);
    for (const auto& [key, a] : artists) {
        SeedArtist s;
        s.name = a.name;
        s.key = key;
        s.plays = a.plays;
        s.likes = a.likedTracks + a.likedAlbums + (a.likedArtist ? 1 : 0);
        s.weight = (maxPlays > 0 ? static_cast<double>(a.plays) / maxPlays : 0.0) + (a.likedArtist ? kLikedArtistBoost : 0.0) +
                   std::min(kLikedTrackBoostCap, kLikedTrackBoost * a.likedTracks) + kLikedAlbumBoost * a.likedAlbums;
        if (s.weight > 0) seeds.artists.push_back(std::move(s));
    }
    std::stable_sort(seeds.artists.begin(), seeds.artists.end(), [](const SeedArtist& x, const SeedArtist& y) {
        if (x.weight != y.weight) return x.weight > y.weight;
        if (x.plays != y.plays) return x.plays > y.plays;
        return x.name < y.name;
    });
    if (seeds.artists.size() > static_cast<std::size_t>(kSeedArtists)) seeds.artists.resize(kSeedArtists);

    int maxTrackPlays = 0;
    for (const auto& [key, t] : tracks) maxTrackPlays = std::max(maxTrackPlays, t.plays);
    for (const auto& [key, t] : tracks) {
        SeedTrack s;
        s.artist = t.artist;
        s.title = t.title;
        s.weight = (maxTrackPlays > 0 ? static_cast<double>(t.plays) / maxTrackPlays : 0.0) + (t.liked ? kLikedSeedTrackBoost : 0.0);
        if (s.weight > 0) seeds.tracks.push_back(std::move(s));
    }
    std::stable_sort(seeds.tracks.begin(), seeds.tracks.end(), [](const SeedTrack& x, const SeedTrack& y) {
        if (x.weight != y.weight) return x.weight > y.weight;
        if (x.artist != y.artist) return x.artist < y.artist;
        return x.title < y.title;
    });
    if (seeds.tracks.size() > static_cast<std::size_t>(kSeedTracks)) seeds.tracks.resize(kSeedTracks);
    return seeds;
}

// ---- scoring -----------------------------------------------------------------------------------------------------------------

std::vector<ArtistCandidate> scoreArtists(const std::vector<ArtistSimilarity>& sets, const Seeds& seeds) {
    std::unordered_set<std::string> seedKeys;
    for (const auto& s : seeds.artists) seedKeys.insert(s.key);
    struct Acc {
        ArtistCandidate c;
        double best = 0;
    };
    std::map<std::string, Acc> acc;
    for (const auto& set : sets) {
        seedKeys.insert(artistKey(set.seed));
    }
    for (const auto& set : sets) {
        for (const auto& sim : set.similar) {
            const std::string key = artistKey(sim.name);
            if (key.empty() || seedKeys.count(key) != 0) continue;
            Acc& a = acc[key];
            if (a.c.name.empty()) {
                a.c.name = sim.name;
                a.c.key = key;
            }
            const double part = set.seedWeight * sim.match;
            a.c.score += part;
            if (part > a.best) {
                a.best = part;
                a.c.because = set.seed;
            }
        }
    }
    std::vector<ArtistCandidate> out;
    for (auto& [key, a] : acc) out.push_back(std::move(a.c));
    std::stable_sort(out.begin(), out.end(), [](const ArtistCandidate& x, const ArtistCandidate& y) {
        if (x.score != y.score) return x.score > y.score;
        return x.name < y.name;
    });
    return out;
}

std::vector<TrackCandidate> scoreTracks(const std::vector<TrackSimilarity>& sets, const Seeds& seeds) {
    std::unordered_set<std::string> seedSongs;
    for (const auto& t : seeds.tracks) seedSongs.insert(songKey(t.artist, t.title));
    for (const auto& set : sets) seedSongs.insert(songKey(set.seedArtist, set.seedTitle));
    struct Acc {
        TrackCandidate c;
        double best = 0;
    };
    std::map<std::string, Acc> acc;
    for (const auto& set : sets) {
        for (const auto& sim : set.similar) {
            const std::string key = songKey(sim.artist, sim.title);
            if (seedSongs.count(key) != 0) continue;
            Acc& a = acc[key];
            if (a.c.title.empty()) {
                a.c.artist = sim.artist;
                a.c.title = sim.title;
            }
            const double part = set.seedWeight * sim.match;
            a.c.score += part;
            if (part > a.best) {
                a.best = part;
                a.c.because = set.seedArtist;
            }
        }
    }
    std::vector<TrackCandidate> out;
    for (auto& [key, a] : acc) out.push_back(std::move(a.c));
    std::stable_sort(out.begin(), out.end(), [](const TrackCandidate& x, const TrackCandidate& y) {
        if (x.score != y.score) return x.score > y.score;
        return x.title < y.title;
    });
    return out;
}

// ---- the page --------------------------------------------------------------------------------------------------------------

namespace {

// Picks up to `limits.albumsPerArtist` albums of one artist that were not played for 30+ days: never played first, then the one
// left alone the longest.
void addAlbumsOf(const std::vector<const LibraryAlbum*>& albums, double score, const std::string& because, std::int64_t now,
                 const ForYouLimits& limits, std::vector<AlbumPick>& out) {
    std::vector<const LibraryAlbum*> eligible;
    for (const LibraryAlbum* a : albums) {
        if (!playedRecently(a->lastPlay, now, kNotPlayedForS)) eligible.push_back(a);
    }
    std::stable_sort(eligible.begin(), eligible.end(), [](const LibraryAlbum* x, const LibraryAlbum* y) {
        if (x->lastPlay != y->lastPlay) return x->lastPlay < y->lastPlay;  // 0 (never) first, then the oldest
        return x->id < y->id;
    });
    int taken = 0;
    for (const LibraryAlbum* a : eligible) {
        if (taken++ >= limits.albumsPerArtist) break;
        out.push_back({a->id, a->title, a->artist, a->year, a->artHash, score, because});
    }
}

void addTrackPick(Database& db, const TrackRow& row, double score, const std::string& because, std::unordered_set<std::int64_t>& seenWorks,
                  std::unordered_set<std::int64_t>& seenTracks, std::vector<TrackPick>& out) {
    if (row.workId != 0) {
        if (!seenWorks.insert(row.workId).second) return;
        // The whole work is one pick: its first movement stands for it.
        Statement s = db.prepare(
            "SELECT id FROM v_tracks WHERE work_id = ?1 AND missing_since IS NULL ORDER BY movement_no, disc_no, track_no, id LIMIT 1");
        s.bind(1, row.workId);
        const std::int64_t first = s.step() ? s.getInt(0) : row.id;
        out.push_back({first, row.workId, row.title, row.artist, row.albumId, score, because});
        return;
    }
    if (!seenTracks.insert(row.id).second) return;
    out.push_back({row.id, 0, row.title, row.artist, row.albumId, score, because});
}

}  // namespace

ForYou buildForYou(Database& db, const Seeds& seeds, const std::vector<ArtistCandidate>& artists, const std::vector<TrackCandidate>& tracks,
                   std::int64_t now, const ForYouLimits& limits) {
    ForYou page;
    page.noSeeds = seeds.empty();
    const std::vector<LibraryAlbum> albums = loadAlbums(db);
    std::unordered_map<std::string, std::vector<const LibraryAlbum*>> byArtist;
    for (const auto& a : albums) {
        if (!a.key.empty() && !isVarious(a.artist)) byArtist[a.key].push_back(&a);
    }
    std::unordered_set<std::string> owned;
    for (const auto& [key, list] : byArtist) owned.insert(key);
    {
        Statement s = db.prepare("SELECT DISTINCT artist FROM v_tracks WHERE missing_since IS NULL AND artist <> ''");
        while (s.step()) owned.insert(artistKey(s.getText(0)));
    }

    for (const ArtistCandidate& c : artists) {
        if (static_cast<int>(page.albums.size()) >= limits.albums && static_cast<int>(page.discover.size()) >= limits.discover) break;
        if (owned.count(c.key) != 0) {
            const auto it = byArtist.find(c.key);
            if (it != byArtist.end() && static_cast<int>(page.albums.size()) < limits.albums) {
                addAlbumsOf(it->second, c.score, "Similar to " + c.because, now, limits, page.albums);
            }
        } else if (static_cast<int>(page.discover.size()) < limits.discover) {
            page.discover.push_back({c.name, c.score, "Because you play " + c.because, lastfmArtistUrl(c.name)});
        }
    }
    if (static_cast<int>(page.albums.size()) > limits.albums) page.albums.resize(static_cast<std::size_t>(limits.albums));

    if (!tracks.empty()) {
        const lastfm::TrackMatcher matcher(db);
        std::unordered_set<std::int64_t> seenWorks;
        std::unordered_set<std::int64_t> seenTracks;
        for (const TrackCandidate& c : tracks) {
            if (static_cast<int>(page.tracks.size()) >= limits.tracks) break;
            const auto m = matcher.find(c.artist, c.title, "");
            if (!m) continue;
            std::vector<std::int64_t> same = m->sameSong;
            same.push_back(m->trackId);
            if (playedRecently(lastPlayOfTracks(db, same), now, kNotPlayedForS)) continue;
            const auto row = trackRow(db, m->trackId);
            if (!row) continue;
            addTrackPick(db, *row, c.score, "Similar to " + c.because, seenWorks, seenTracks, page.tracks);
        }
    }
    return page;
}

ForYou buildOfflineForYou(Database& db, const Seeds& seeds, std::int64_t now, const ForYouLimits& limits) {
    ForYou page;
    page.offline = true;
    page.noSeeds = seeds.empty();
    if (seeds.empty()) return page;
    const std::vector<LibraryAlbum> albums = loadAlbums(db);

    // The genres of the seeds' own tracks (the two they have most of), and the genres of every album.
    struct SeedInfo {
        const SeedArtist* seed;
        std::vector<std::string> genres;  // normalized
        std::map<std::string, std::string> genreLabel;
    };
    std::vector<SeedInfo> infos;
    for (const SeedArtist& s : seeds.artists) {
        SeedInfo info{&s, {}, {}};
        std::map<std::string, int> count;
        Statement st = db.prepare("SELECT genre FROM v_tracks WHERE artist = ?1 AND genre <> '' AND missing_since IS NULL");
        st.bind(1, s.name);
        while (st.step()) {
            const std::string g = st.getText(0);
            const std::string k = normalizeText(g);
            ++count[k];
            info.genreLabel.emplace(k, g);
        }
        std::vector<std::pair<int, std::string>> order;
        for (const auto& [k, n] : count) order.emplace_back(-n, k);
        std::sort(order.begin(), order.end());
        for (std::size_t i = 0; i < order.size() && i < 2; ++i) info.genres.push_back(order[i].second);
        infos.push_back(std::move(info));
    }
    std::unordered_map<std::int64_t, std::set<std::string>> albumGenres;
    {
        Statement st = db.prepare("SELECT DISTINCT album_id, genre FROM v_tracks WHERE missing_since IS NULL AND genre <> '' AND album_id IS NOT NULL");
        while (st.step()) albumGenres[st.getInt(0)].insert(normalizeText(st.getText(1)));
    }

    std::vector<AlbumPick> picks;
    for (const LibraryAlbum& a : albums) {
        if (playedRecently(a.lastPlay, now, kNotPlayedForS) || isVarious(a.artist)) continue;
        double score = 0;
        std::string because;
        double best = 0;
        for (const SeedInfo& info : infos) {
            double part = 0;
            std::string why;
            if (a.key == info.seed->key) {
                part += 0.4 * info.seed->weight;
                why = "More from " + info.seed->name;
            } else {
                const auto g = albumGenres.find(a.id);
                if (g != albumGenres.end()) {
                    for (const std::string& genre : info.genres) {
                        if (g->second.count(genre) != 0) {
                            part += 0.5 * info.seed->weight;
                            why = "Same genre as " + info.seed->name + " (" + info.genreLabel.at(genre) + ")";
                            break;
                        }
                    }
                }
            }
            score += part;
            if (part > best) {
                best = part;
                because = why;
            }
        }
        if (score > 0) picks.push_back({a.id, a.title, a.artist, a.year, a.artHash, score, because});
    }
    std::stable_sort(picks.begin(), picks.end(), [](const AlbumPick& x, const AlbumPick& y) {
        if (x.score != y.score) return x.score > y.score;
        return x.albumId < y.albumId;
    });
    // At most albumsPerArtist per artist, as online.
    std::map<std::string, int> perArtist;
    for (const AlbumPick& p : picks) {
        if (static_cast<int>(page.albums.size()) >= limits.albums) break;
        if (perArtist[artistKey(p.artist)]++ >= limits.albumsPerArtist) continue;
        page.albums.push_back(p);
    }

    // Songs you used to play or liked and have left alone for 30+ days.
    const lastfm::TrackMatcher matcher(db);
    std::unordered_set<std::int64_t> seenWorks;
    std::unordered_set<std::int64_t> seenTracks;
    for (const SeedTrack& t : seeds.tracks) {
        if (static_cast<int>(page.tracks.size()) >= limits.tracks) break;
        const auto m = matcher.find(t.artist, t.title, "");
        if (!m) continue;
        std::vector<std::int64_t> same = m->sameSong;
        same.push_back(m->trackId);
        if (playedRecently(lastPlayOfTracks(db, same), now, kNotPlayedForS)) continue;
        const auto row = trackRow(db, m->trackId);
        if (!row) continue;
        addTrackPick(db, *row, t.weight, "You have not played this for a while", seenWorks, seenTracks, page.tracks);
    }
    return page;
}

// ---- autoplay ---------------------------------------------------------------------------------------------------------------

std::vector<std::pair<std::string, double>> autoplaySeedArtists(Database& db, const std::vector<std::int64_t>& recent) {
    std::vector<std::pair<std::string, double>> out;
    std::unordered_map<std::string, std::size_t> at;
    double weight = 1.0;
    for (const std::int64_t id : recent) {
        const auto names = lastfm::trackNames(db, id);
        const double w = weight;
        weight *= 0.75;
        if (!names || names->first.empty() || isVarious(names->first)) continue;
        const std::string key = artistKey(names->first);
        const auto it = at.find(key);
        if (it != at.end()) {
            out[it->second].second += w;
        } else {
            at[key] = out.size();
            out.emplace_back(names->first, w);
        }
    }
    return out;
}

std::vector<AutoplayPick> pickAutoplay(Database& db, const AutoplayContext& ctx, const std::vector<ArtistSimilarity>& similar) {
    std::vector<AutoplayPick> picks;
    if (ctx.recentTrackIds.empty() || ctx.wanted <= 0) return picks;

    // What the recent tracks are like (for the offline part) and who played last.
    struct Recent {
        std::string artistKey;
        std::string artist;
        std::string composerKey;
        std::string genreKey;
        int year = 0;
        double weight = 0;
    };
    std::vector<Recent> recent;
    std::string lastArtistKey;
    {
        Statement s = db.prepare("SELECT artist, composer, genre, year FROM v_tracks WHERE id = ?1");
        double w = 1.0;
        for (std::size_t i = 0; i < ctx.recentTrackIds.size(); ++i, w *= 0.75) {
            s.reset();
            s.bind(1, ctx.recentTrackIds[i]);
            if (!s.step()) continue;
            Recent r;
            r.artist = s.getText(0);
            r.artistKey = artistKey(r.artist);
            r.composerKey = normalizeText(s.getText(1));
            r.genreKey = normalizeText(s.getText(2));
            r.year = static_cast<int>(s.getInt(3));
            r.weight = w;
            if (i == 0 || lastArtistKey.empty()) lastArtistKey = r.artistKey;
            recent.push_back(std::move(r));
        }
    }
    if (recent.empty()) return picks;

    // Online similarity by artist key.
    struct Sim {
        double score = 0;
        double best = 0;
        std::string because;
    };
    std::unordered_map<std::string, Sim> sim;
    for (const auto& set : similar) {
        for (const auto& a : set.similar) {
            Sim& s = sim[artistKey(a.name)];
            const double part = set.seedWeight * a.match;
            s.score += part;
            if (part > s.best) {
                s.best = part;
                s.because = set.seed;
            }
        }
    }

    struct Cand {
        std::int64_t id = 0;
        std::int64_t workId = 0;
        std::int64_t movement = 0;
        std::string artistKey;
        double score = 0;
        std::string because;
    };
    std::unordered_map<std::int64_t, std::int64_t> workLastPlay;
    std::vector<Cand> cands;
    std::unordered_set<std::int64_t> recentIds(ctx.recentTrackIds.begin(), ctx.recentTrackIds.end());
    {
        Statement s = db.prepare(
            "SELECT t.id, t.artist, t.composer, t.genre, t.year, COALESCE(t.work_id, 0), t.movement_no, COALESCE(lp.last, 0) "
            "FROM v_tracks t LEFT JOIN (SELECT track_id, MAX(started_at) AS last FROM plays GROUP BY track_id) lp ON lp.track_id = t.id "
            "WHERE t.missing_since IS NULL AND t.title <> ''");
        while (s.step()) {
            const std::int64_t id = s.getInt(0);
            const std::int64_t workId = s.getInt(5);
            const std::int64_t last = s.getInt(7);
            if (workId != 0) {
                auto& w = workLastPlay[workId];
                w = std::max(w, last);
            }
            if (recentIds.count(id) != 0 || playedRecently(last, ctx.now, kAutoplayCooldownS)) {
                if (workId == 0) continue;
            }
            Cand c;
            c.id = id;
            c.workId = workId;
            c.movement = s.getInt(6);
            const std::string artist = s.getText(1);
            c.artistKey = artistKey(artist);
            if (c.artistKey.empty()) continue;
            double online = 0;
            std::string because;
            if (const auto it = sim.find(c.artistKey); it != sim.end()) {
                online = it->second.score;
                because = it->second.because;
            }
            const std::string composerKey = normalizeText(s.getText(2));
            const std::string genreKey = normalizeText(s.getText(3));
            const int year = static_cast<int>(s.getInt(4));
            double offline = 0;
            double bestPart = 0;
            for (const Recent& r : recent) {
                double part = 0;
                const bool composer = !composerKey.empty() && composerKey == r.composerKey;
                const bool genre = !genreKey.empty() && genreKey == r.genreKey;
                if (composer) part += 0.6;
                if (genre) part += 0.4;
                if (c.artistKey == r.artistKey) part += 0.3;
                if ((composer || genre) && year > 0 && r.year > 0) {
                    part += 0.3 * (1.0 - std::min(std::abs(year - r.year), 20) / 20.0);
                }
                part *= r.weight;
                offline += part;
                if (part > bestPart) {
                    bestPart = part;
                    if (because.empty()) because = r.artist;
                }
            }
            c.score = online + 0.5 * offline;
            c.because = because;
            if (c.score > 0) cands.push_back(std::move(c));
        }
    }

    // One unit per work (its first movement stands for it), one per single track.
    std::unordered_map<std::int64_t, std::size_t> unitOfWork;
    std::vector<Cand> units;
    for (Cand& c : cands) {
        if (c.workId != 0) {
            // A work any of whose movements was played in the last 24 hours (or is one of the recent tracks) is out.
            if (playedRecently(workLastPlay[c.workId], ctx.now, kAutoplayCooldownS)) continue;
            const auto it = unitOfWork.find(c.workId);
            if (it == unitOfWork.end()) {
                unitOfWork[c.workId] = units.size();
                units.push_back(c);
            } else {
                Cand& u = units[it->second];
                if (c.score > u.score) {
                    u.score = c.score;
                    u.because = c.because;
                }
                if (c.movement < u.movement || (c.movement == u.movement && c.id < u.id)) {
                    u.id = c.id;
                    u.movement = c.movement;
                }
            }
        } else {
            if (recentIds.count(c.id) != 0) continue;
            units.push_back(std::move(c));
        }
    }
    // A work's unit is dropped if a recent track belongs to it.
    if (!recentIds.empty()) {
        std::unordered_set<std::int64_t> recentWorks;
        Statement s = db.prepare("SELECT COALESCE(work_id, 0) FROM v_tracks WHERE id = ?1");
        for (const std::int64_t id : recentIds) {
            s.reset();
            s.bind(1, id);
            if (s.step() && s.getInt(0) != 0) recentWorks.insert(s.getInt(0));
        }
        units.erase(std::remove_if(units.begin(), units.end(), [&](const Cand& u) { return u.workId != 0 && recentWorks.count(u.workId) != 0; }),
                    units.end());
    }
    if (units.empty()) return picks;

    // Best scores first, then a weighted shuffle of the best 40 so the same album does not come up every time.
    std::stable_sort(units.begin(), units.end(), [](const Cand& x, const Cand& y) {
        if (x.score != y.score) return x.score > y.score;
        return x.id < y.id;
    });
    if (units.size() > 40) units.resize(40);
    std::mt19937_64 rng(ctx.seed != 0 ? ctx.seed : std::random_device{}());
    std::uniform_real_distribution<double> unit(1e-9, 1.0);
    std::vector<std::pair<double, std::size_t>> keyed;
    for (std::size_t i = 0; i < units.size(); ++i) {
        keyed.emplace_back(std::pow(unit(rng), 1.0 / units[i].score), i);  // Efraimidis-Spirakis: higher score, earlier on average
    }
    std::sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

    auto labelOf = [](const Cand& c) { return c.because.empty() ? std::string("Autoplay") : "Autoplay · similar to " + c.because; };
    std::string previous = lastArtistKey;
    std::vector<bool> used(keyed.size(), false);
    while (static_cast<int>(picks.size()) < ctx.wanted) {
        bool found = false;
        for (std::size_t k = 0; k < keyed.size(); ++k) {
            if (used[k]) continue;
            const Cand& c = units[keyed[k].second];
            if (c.artistKey == previous) continue;  // never the same artist twice in a row
            used[k] = true;
            picks.push_back({c.id, c.workId, labelOf(c)});
            previous = c.artistKey;
            found = true;
            break;
        }
        if (!found) break;
    }
    // Everything left is by the artist that just played (a library of one artist): better the rule bent than the music stopped.
    if (picks.empty()) {
        const Cand& c = units[keyed.front().second];
        picks.push_back({c.id, c.workId, labelOf(c)});
    }
    return picks;
}

}  // namespace mp::core::library::suggest
