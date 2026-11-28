#include "core/library/release_match.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>

#include "core/text.hpp"
#include "core/library/overrides.hpp"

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

// The credits a release track brings: its own, else those of the whole release.
const std::vector<ReleaseCredit>& creditsFor(const Release& release, const ReleaseTrack& t) {
    return t.credits.empty() ? release.credits : t.credits;
}

}  // namespace

std::string performerText(const std::vector<ReleaseCredit>& credits) {
    // Soloists (an instrument or a voice named), then other performers, then ensembles, then the conductor:
    // the order classical covers print them in.
    std::vector<std::string> names;
    auto add = [&](const std::string& name) {
        const std::string n = trimText(name);
        if (n.empty()) return;
        const bool seen = std::any_of(names.begin(), names.end(), [&](const std::string& x) { return normalizeText(x) == normalizeText(n); });
        if (!seen) names.push_back(n);
    };
    for (int pass = 0; pass < 4; ++pass) {
        for (const ReleaseCredit& c : credits) {
            const bool take = (pass == 0 && c.role == "performer" && !c.instrument.empty()) ||
                              (pass == 1 && c.role == "performer" && c.instrument.empty()) ||
                              (pass == 2 && c.role == "ensemble") || (pass == 3 && c.role == "conductor");
            if (take) add(c.name);
        }
    }
    std::string out;
    for (const std::string& n : names) {
        out += (out.empty() ? "" : "; ") + n;
    }
    return out;
}

std::string creditsSummary(const std::vector<ReleaseCredit>& credits, std::size_t maxNames) {
    std::vector<std::string> parts;
    std::size_t more = 0;
    for (const ReleaseCredit& c : credits) {
        std::string text = c.name;
        if (!c.instrument.empty()) text += " (" + c.instrument + ")";
        else if (c.role == "conductor") text += " (conductor)";
        if (std::find(parts.begin(), parts.end(), text) != parts.end()) continue;
        if (parts.size() < maxNames) parts.push_back(text);
        else ++more;
    }
    std::string out;
    for (const std::string& p : parts) out += (out.empty() ? "" : ", ") + p;
    if (more > 0) out += ", +" + std::to_string(more) + " more";
    return out;
}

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
        "SELECT id, title, artist, composer, disc_no, track_no, year, duration_ms, COALESCE(work_id, 0) FROM v_tracks "
        "WHERE album_id = ?1 AND missing_since IS NULL ORDER BY disc_no, track_no, path");
    s.bind(1, albumId);
    Statement credits = db.prepare(
        "SELECT a.name, c.role, COALESCE(c.instrument, '') FROM credits c JOIN artists a ON a.id = c.artist_id "
        "WHERE c.track_id = ?1 AND c.role <> 'artist' ORDER BY c.rowid");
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
        t.workId = s.getInt(8);
        credits.bind(1, t.id);
        while (credits.step()) {
            ReleaseCredit c{credits.getText(0), credits.getText(1), credits.getText(2)};
            if (std::find(t.credits.begin(), t.credits.end(), c) == t.credits.end()) t.credits.push_back(std::move(c));
        }
        credits.reset();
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

    // When the source names the composer as the artist, the performers it credits are what the artist should say
    // (M7b). For the album: the release's own performers, else those every matched track shares.
    std::vector<ReleaseCredit> shared;
    {
        bool first = true;
        for (std::size_t i = 0; i < album.tracks.size() && i < alignment.releaseIndex.size(); ++i) {
            const int j = alignment.releaseIndex[i];
            if (j < 0) continue;
            const auto& credits = creditsFor(release, release.tracks[static_cast<std::size_t>(j)]);
            if (first) {
                shared = credits;
                first = false;
            } else {
                std::erase_if(shared, [&](const ReleaseCredit& c) {
                    return std::none_of(credits.begin(), credits.end(), [&](const ReleaseCredit& d) { return normalizeText(d.name) == normalizeText(c.name); });
                });
            }
        }
    }
    const std::string releasePerformers = performerText(release.credits.empty() ? shared : release.credits);

    add(DiffRow::Scope::Album, 0, "album", album.title, trimText(release.title));
    if (!isComposer(release.artist)) {
        add(DiffRow::Scope::Album, 0, "album_artist", album.albumArtist, trimText(release.artist));
    } else if (!releasePerformers.empty() && !sameApartFromCase(releasePerformers, album.albumArtist)) {
        add(DiffRow::Scope::Album, 0, "album_artist", album.albumArtist, releasePerformers);
        diff.rows.back().selected = trimText(album.albumArtist).empty();
        diff.rows.back().fromPerformers = true;
    }
    add(DiffRow::Scope::Album, 0, "year", number(album.year), number(release.year));

    // Performers and instruments, one row for the whole album: what the source credits for the matched tracks.
    {
        std::vector<ReleaseCredit> proposed;
        std::vector<ReleaseCredit> current;
        for (std::size_t i = 0; i < album.tracks.size(); ++i) {
            for (const ReleaseCredit& c : album.tracks[i].credits) {
                if (std::find(current.begin(), current.end(), c) == current.end()) current.push_back(c);
            }
            const int j = i < alignment.releaseIndex.size() ? alignment.releaseIndex[i] : -1;
            if (j < 0) continue;
            for (const ReleaseCredit& c : creditsFor(release, release.tracks[static_cast<std::size_t>(j)])) {
                if (std::find(proposed.begin(), proposed.end(), c) == proposed.end()) proposed.push_back(c);
            }
        }
        const std::string now = creditsSummary(current);
        const std::string then = creditsSummary(proposed);
        if (!then.empty() && then != now) {
            DiffRow row;
            row.scope = DiffRow::Scope::Album;
            row.field = "credits";
            row.current = now;
            row.proposed = then;
            row.selected = current.empty();  // fills what is empty, like the other rows
            diff.rows.push_back(std::move(row));
        }
    }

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
        } else {
            // The source credits the composer (MusicBrainz's classical style): propose its performers instead.
            const std::string performers = performerText(creditsFor(release, r));
            if (!performers.empty() && !sameApartFromCase(performers, l.artist)) {
                add(DiffRow::Scope::Track, l.id, "artist", l.artist, performers);
                diff.rows.back().selected = trimText(l.artist).empty();
                diff.rows.back().fromPerformers = true;
            }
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
        if (!isOverridableField(row.field)) {
            continue;  // "credits": see creditChanges()
        }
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

std::vector<TrackCredits> creditChanges(const LibraryAlbum& album, const Release& release, const Alignment& alignment) {
    std::vector<TrackCredits> out;
    for (std::size_t i = 0; i < album.tracks.size() && i < alignment.releaseIndex.size(); ++i) {
        const int j = alignment.releaseIndex[i];
        if (j < 0) continue;
        const auto& credits = creditsFor(release, release.tracks[static_cast<std::size_t>(j)]);
        if (!credits.empty()) out.push_back({album.tracks[i].id, credits});
    }
    return out;
}

std::vector<ArtistSplit> artistSplits(const Release& release) {
    std::vector<ArtistSplit> out;
    auto add = [&](const std::string& text, const std::vector<std::string>& names) {
        if (names.size() < 2 || trimText(text).empty()) return;
        const std::string key = normalizeText(text);
        if (std::any_of(out.begin(), out.end(), [&](const ArtistSplit& s) { return normalizeText(s.text) == key; })) return;
        out.push_back({trimText(text), names});
    };
    add(release.artist, release.artistNames);
    for (const ReleaseTrack& t : release.tracks) add(t.artist, t.artistNames);
    return out;
}

}  // namespace mp::core::library
