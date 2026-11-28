#include "core/library/composer_suggest.hpp"

#include <algorithm>
#include <map>
#include <set>

#include "core/library/work_identity.hpp"
#include "core/text.hpp"

namespace mp::core::library {

namespace {

// Catalog prefixes as work_parser writes them, with the one composer they name wherever they appear.
struct KnownCatalog {
    const char* prefix;
    const char* composer;  // nullptr: shared by several composers (only the library can tell)
};
constexpr KnownCatalog kCatalogs[] = {
    {"BWV ", "Johann Sebastian Bach"}, {"HWV ", "George Frideric Handel"}, {"RV ", "Antonio Vivaldi"},
    {"Hob. ", "Joseph Haydn"},         {"D. ", "Franz Schubert"},         {"K. ", nullptr},
    {"S. ", nullptr},
};

// "Bach: Cello Suites" -> "Bach"; "J.S. Bach - Partitas" -> "J.S. Bach"; "" when the text has no such lead.
std::string leadingName(const std::string& text) {
    std::size_t cut = text.find(':');
    const std::size_t dash = text.find(" - ");
    if (dash != std::string::npos && (cut == std::string::npos || dash < cut)) cut = dash;
    if (cut == std::string::npos || cut == 0 || cut > 60) return {};
    return trimText(text.substr(0, cut));
}

}  // namespace

std::vector<AlbumWithoutComposer> albumsWithoutComposer(Database& db) {
    std::vector<AlbumWithoutComposer> out;
    Statement s = db.prepare(
        "SELECT a.id, a.title, a.album_artist, COUNT(*), COUNT(DISTINCT t.work_id) FROM v_tracks t JOIN albums a ON a.id = t.album_id "
        "WHERE t.missing_since IS NULL AND t.work_id IS NOT NULL AND t.composer = '' GROUP BY a.id ORDER BY a.sort_key");
    while (s.step()) {
        out.push_back({s.getInt(0), s.getText(1), s.getText(2), static_cast<int>(s.getInt(3)), static_cast<int>(s.getInt(4))});
    }
    return out;
}

std::vector<ComposerSuggestion> suggestComposers(Database& db, std::int64_t albumId) {
    std::vector<ComposerSuggestion> out;
    std::vector<std::string> libraryComposers;
    {
        Statement s = db.prepare("SELECT DISTINCT composer FROM v_tags WHERE composer <> ''");
        while (s.step()) libraryComposers.push_back(s.getText(0));
    }
    const ComposerNames names(libraryComposers);
    // The longest spelling the library uses for a composer key ("Bach, Johann Sebastian" over "Bach").
    std::map<std::string, std::string> spelling;
    for (const std::string& n : libraryComposers) {
        std::string& best = spelling[names.key(n)];
        if (n.size() > best.size()) best = n;
    }
    auto add = [&](const std::string& name, const char* reason, const std::string& detail, int score) {
        const std::string n = trimText(name);
        if (n.empty()) return;
        const std::string folded = normalizeText(n);
        for (ComposerSuggestion& s : out) {
            if (normalizeText(s.name) == folded) {
                s.score = std::max(s.score, score);
                return;
            }
        }
        out.push_back({n, reason, detail, score});
    };

    std::string albumTitle;
    std::string albumArtist;
    {
        Statement s = db.prepare("SELECT title, album_artist FROM albums WHERE id = ?1");
        s.bind(1, albumId);
        if (!s.step()) return out;
        albumTitle = s.getText(0);
        albumArtist = s.getText(1);
    }

    // Catalog numbers of the album's works.
    std::set<std::string> prefixes;
    {
        Statement s = db.prepare(
            "SELECT DISTINCT w.catalog_no FROM works w JOIN tracks t ON t.work_id = w.id "
            "WHERE t.album_id = ?1 AND w.catalog_no IS NOT NULL AND w.catalog_no <> ''");
        s.bind(1, albumId);
        while (s.step()) {
            const std::string catalog = s.getText(0);
            for (const KnownCatalog& k : kCatalogs) {
                if (catalog.rfind(k.prefix, 0) == 0) prefixes.insert(k.prefix);
            }
        }
    }
    for (const std::string& prefix : prefixes) {
        std::set<std::string> keys;
        Statement s = db.prepare(
            "SELECT DISTINCT c.name FROM works w JOIN artists c ON c.id = w.composer_id WHERE w.catalog_no LIKE ?1");
        s.bind(1, prefix + "%");
        while (s.step()) keys.insert(names.key(s.getText(0)));
        const std::string shown = trimText(prefix);
        if (keys.size() == 1) {
            const std::string& who = spelling.count(*keys.begin()) ? spelling[*keys.begin()] : std::string();
            if (!who.empty()) {
                add(who, "catalog", shown + " numbers are " + who + "'s in your library", 90);
                continue;
            }
        }
        for (const KnownCatalog& k : kCatalogs) {
            if (prefix == k.prefix && k.composer != nullptr) {
                const std::string key = names.key(k.composer);
                const std::string who = spelling.count(key) ? spelling[key] : std::string(k.composer);
                add(who, "catalog", shown + " numbers are " + std::string(k.composer) + "'s", 80);
            }
        }
    }

    // "Bach: …" in the album title or the track titles, when the library knows that composer.
    auto byLead = [&](const std::string& text, int score, const char* where) {
        const std::string lead = leadingName(text);
        if (lead.empty()) return;
        const std::string key = names.key(lead);
        if (const auto it = spelling.find(key); it != spelling.end()) {
            add(it->second, "title", std::string(where) + " starts with \"" + lead + "\"", score);
        }
    };
    byLead(albumTitle, 70, "The album title");
    {
        std::map<std::string, int> leads;
        Statement s = db.prepare("SELECT title FROM v_tracks WHERE album_id = ?1 AND missing_since IS NULL");
        s.bind(1, albumId);
        int tracks = 0;
        while (s.step()) {
            ++tracks;
            const std::string lead = leadingName(s.getText(0));
            if (!lead.empty()) ++leads[lead];
        }
        for (const auto& [lead, count] : leads) {
            if (count * 2 >= tracks) byLead(lead + ":", 65, "The track titles");
        }
    }

    if (!trimText(albumArtist).empty() && normalizeText(albumArtist) != "various artists") {
        add(albumArtist, "album_artist", "The album artist", 30);
    }
    std::stable_sort(out.begin(), out.end(), [](const ComposerSuggestion& a, const ComposerSuggestion& b) { return a.score > b.score; });
    return out;
}

}  // namespace mp::core::library
