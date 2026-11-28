#include "core/library/release_match.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>

#include "core/text.hpp"

namespace mp::core::library {

namespace {

std::set<std::string> words(const std::string& title) {
    const std::string folded = normalizeText(title);
    std::set<std::string> out;
    std::string word;
    auto flush = [&] {
        if (!word.empty()) {
            out.insert(word);
            word.clear();
        }
    };
    for (const char c : folded) {
        const auto u = static_cast<unsigned char>(c);
        // Letters, digits and every byte of a multi-byte character (accented letters, kana...) stay in a word.
        if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u >= 0x80) {
            word += c;
        } else {
            flush();
        }
    }
    flush();
    return out;
}

double durationSimilarity(int a, int b) {
    if (a <= 0 || b <= 0) {
        return -1;  // unknown
    }
    const double d = std::abs(a - b);
    if (d <= 2000) {
        return 1.0;
    }
    if (d >= 15000) {
        return 0.0;
    }
    return 1.0 - (d - 2000) / 13000.0;
}

double pairScore(const LibraryTrack& l, const ReleaseTrack& r) {
    const double title = titleSimilarity(l.title, r.title);
    const double dur = durationSimilarity(l.durationMs, r.lengthMs);
    double score = dur < 0 ? title : 0.65 * title + 0.35 * dur;
    // The same place on the disc: a hint (a file without a disc tag is on disc 1). Alone it is worth 0.2.
    if (l.number > 0 && std::max(l.disc, 1) == r.disc && l.number == r.number) {
        score += 0.2;
    }
    return std::min(1.0, score);
}

bool sameApartFromCase(const std::string& a, const std::string& b) { return normalizeText(a) == normalizeText(b); }

std::string number(int n) { return n > 0 ? std::to_string(n) : std::string(); }

}  // namespace

double titleSimilarity(const std::string& a, const std::string& b) {
    const auto wa = words(a);
    const auto wb = words(b);
    if (wa.empty() && wb.empty()) {
        return 1.0;
    }
    if (wa.empty() || wb.empty()) {
        return 0.0;
    }
    std::size_t shared = 0;
    for (const auto& w : wa) {
        shared += wb.count(w);
    }
    return static_cast<double>(shared) / static_cast<double>(wa.size() + wb.size() - shared);
}

LibraryAlbum loadAlbum(Database& db, std::int64_t albumId) {
    LibraryAlbum album;
    album.id = albumId;
    {
        Statement s = db.prepare("SELECT title, album_artist, year FROM albums WHERE id = ?1");
        s.bind(1, albumId);
        if (!s.step()) {
            return album;
        }
        album.title = s.getText(0);
        album.albumArtist = s.getText(1);
        album.year = static_cast<int>(s.getInt(2));
    }
    Statement s = db.prepare(
        "SELECT id, title, artist, composer, disc_no, track_no, year, duration_ms FROM v_tracks "
        "WHERE album_id = ?1 AND missing_since IS NULL ORDER BY disc_no, track_no, path");
    s.bind(1, albumId);
    while (s.step()) {
        LibraryTrack t;
        t.id = s.getInt(0);
        t.title = s.getText(1);
        t.artist = s.getText(2);
        t.composer = s.getText(3);
        t.disc = static_cast<int>(s.getInt(4));
        t.number = static_cast<int>(s.getInt(5));
        t.year = static_cast<int>(s.getInt(6));
        t.durationMs = static_cast<int>(s.getInt(7));
        album.tracks.push_back(std::move(t));
    }
    return album;
}

double rankRelease(const LibraryAlbum& album, const Release& release) {
    double score = 0.40 * titleSimilarity(album.title, release.title);
    const bool variousAlbum = normalizeText(album.albumArtist) == "various artists" || album.albumArtist.empty();
    score += 0.25 * (variousAlbum ? 0.5 : titleSimilarity(album.albumArtist, release.artist));
    const int have = static_cast<int>(album.tracks.size());
    if (release.trackCount > 0 && have > 0) {
        const int diff = std::abs(have - release.trackCount);
        score += 0.25 * (diff == 0 ? 1.0 : (diff == 1 ? 0.5 : 0.0));
    }
    if (album.year > 0 && release.year > 0) {
        const int d = std::abs(album.year - release.year);
        score += 0.10 * (d == 0 ? 1.0 : (d <= 2 ? 0.5 : 0.0));
    }
    return std::min(1.0, score) + release.score / 10000.0;  // the source's score only breaks ties
}

Alignment alignTracks(const LibraryAlbum& album, const Release& release) {
    const std::size_t n = album.tracks.size();
    const std::size_t m = release.tracks.size();
    Alignment out;
    out.releaseIndex.assign(n, -1);
    if (n == 0 || m == 0) {
        return out;
    }

    // Release tracks in disc, position order (parseRelease already gives that; do not rely on it).
    std::vector<int> order(m);
    for (std::size_t i = 0; i < m; ++i) {
        order[i] = static_cast<int>(i);
    }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const auto& ta = release.tracks[static_cast<std::size_t>(a)];
        const auto& tb = release.tracks[static_cast<std::size_t>(b)];
        return std::tie(ta.disc, ta.number) < std::tie(tb.disc, tb.number);
    });

    auto finish = [&](double total) {
        out.matched = static_cast<int>(std::count_if(out.releaseIndex.begin(), out.releaseIndex.end(), [](int v) { return v >= 0; }));
        out.confidence = total / static_cast<double>(std::max(n, m));
    };

    // Same number of tracks: the i-th with the i-th, if that fits at all (titles, lengths or places agree a little on
    // average: tracks named "Track 01" with the right numbers still pair up, with a low confidence the user sees).
    if (n == m) {
        double total = 0;
        for (std::size_t i = 0; i < n; ++i) {
            total += pairScore(album.tracks[i], release.tracks[static_cast<std::size_t>(order[i])]);
        }
        if (total / static_cast<double>(n) >= 0.15) {
            for (std::size_t i = 0; i < n; ++i) {
                out.releaseIndex[i] = order[i];
            }
            finish(total);
            return out;
        }
    }

    // Otherwise the best pairs first, each track used once.
    struct Pair {
        double score;
        std::size_t lib;
        int rel;
    };
    std::vector<Pair> pairs;
    for (std::size_t i = 0; i < n; ++i) {
        for (const int j : order) {
            const double s = pairScore(album.tracks[i], release.tracks[static_cast<std::size_t>(j)]);
            if (s >= 0.3) {
                pairs.push_back({s, i, j});
            }
        }
    }
    std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.score > b.score; });
    std::vector<bool> releaseUsed(m, false);
    double total = 0;
    for (const Pair& p : pairs) {
        if (out.releaseIndex[p.lib] >= 0 || releaseUsed[static_cast<std::size_t>(p.rel)]) {
            continue;
        }
        out.releaseIndex[p.lib] = p.rel;
        releaseUsed[static_cast<std::size_t>(p.rel)] = true;
        total += p.score;
    }
    finish(total);
    return out;
}

Diff buildDiff(const LibraryAlbum& album, const Release& release, const Alignment& alignment) {
    Diff diff;
    diff.confidence = alignment.confidence;

    auto add = [&](DiffRow::Scope scope, std::int64_t trackId, const char* field, const std::string& current, const std::string& proposed) {
        if (proposed.empty() || proposed == current) {
            return;
        }
        DiffRow row;
        row.scope = scope;
        row.trackId = trackId;
        row.field = field;
        row.current = current;
        row.proposed = proposed;
        row.selected = trimText(current).empty() || current == "0" || sameApartFromCase(current, proposed);
        diff.rows.push_back(std::move(row));
    };

    // MusicBrainz credits classical releases and tracks to the composer (its classical style guide); the performers are
    // in relationships. Proposing "Johann Sebastian Bach" as the artist would replace the performer the files name, so
    // an artist credit that is one of the release's composers is not proposed as artist (the composer row covers it).
    std::set<std::string> composers;
    for (const ReleaseTrack& t : release.tracks) {
        if (!trimText(t.composer).empty()) composers.insert(normalizeText(t.composer));
    }
    for (const LibraryTrack& t : album.tracks) {
        if (!trimText(t.composer).empty()) composers.insert(normalizeText(t.composer));
    }
    auto isComposer = [&](const std::string& name) { return !trimText(name).empty() && composers.count(normalizeText(name)) > 0; };

    add(DiffRow::Scope::Album, 0, "album", album.title, trimText(release.title));
    if (!isComposer(release.artist)) {
        add(DiffRow::Scope::Album, 0, "album_artist", album.albumArtist, trimText(release.artist));
    }
    add(DiffRow::Scope::Album, 0, "year", number(album.year), number(release.year));

    std::vector<bool> releaseUsed(release.tracks.size(), false);
    for (std::size_t i = 0; i < album.tracks.size(); ++i) {
        const int j = i < alignment.releaseIndex.size() ? alignment.releaseIndex[i] : -1;
        const LibraryTrack& l = album.tracks[i];
        if (j < 0) {
            diff.unmatchedTracks.push_back(l.id);
            continue;
        }
        releaseUsed[static_cast<std::size_t>(j)] = true;
        const ReleaseTrack& r = release.tracks[static_cast<std::size_t>(j)];
        add(DiffRow::Scope::Track, l.id, "title", l.title, trimText(r.title));
        if (!isComposer(r.artist)) {
            add(DiffRow::Scope::Track, l.id, "artist", l.artist, trimText(r.artist));
        }
        add(DiffRow::Scope::Track, l.id, "composer", l.composer, trimText(r.composer));
        add(DiffRow::Scope::Track, l.id, "disc_no", number(l.disc), number(r.disc));
        add(DiffRow::Scope::Track, l.id, "track_no", number(l.number), number(r.number));
    }
    diff.unmatchedReleaseTracks = static_cast<int>(std::count(releaseUsed.begin(), releaseUsed.end(), false));
    return diff;
}

std::vector<OverrideChange> toChanges(const LibraryAlbum& album, const Diff& diff, const std::vector<int>& selectedRows) {
    std::vector<OverrideChange> out;
    std::set<int> seen;
    for (const int index : selectedRows) {
        if (index < 0 || index >= static_cast<int>(diff.rows.size()) || !seen.insert(index).second) {
            continue;
        }
        const DiffRow& row = diff.rows[static_cast<std::size_t>(index)];
        if (row.scope == DiffRow::Scope::Album) {
            for (const LibraryTrack& t : album.tracks) {
                out.push_back({t.id, row.field, row.proposed});
            }
        } else {
            out.push_back({row.trackId, row.field, row.proposed});
        }
    }
    return out;
}

}  // namespace mp::core::library
