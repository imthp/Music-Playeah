#include "core/library/discogs.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <nlohmann/json.hpp>

#include "core/text.hpp"

namespace mp::core::library::discogs {

namespace {

using nlohmann::json;

std::string str(const json& j, const char* key) {
    const auto it = j.find(key);
    if (it == j.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number_integer()) return std::to_string(it->get<long long>());
    return {};
}

int integer(const json& j, const char* key) {
    const auto it = j.find(key);
    if (it == j.end()) return 0;
    if (it->is_number_integer()) {
        const auto v = it->get<long long>();
        return v < 0 || v > 1'000'000'000 ? 0 : static_cast<int>(v);
    }
    if (it->is_string()) {
        const std::string s = it->get<std::string>();
        if (!s.empty() && s.size() < 10 && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            return std::stoi(s);
        }
    }
    return 0;
}

std::optional<json> parseObject(std::string_view text) {
    json j = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) return std::nullopt;
    return j;
}

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string percentEncode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

// The name to show for an artist entry: the credited variation ("anv") if there is one.
std::string nameOf(const json& a) {
    const std::string anv = trimText(str(a, "anv"));
    return cleanName(anv.empty() ? str(a, "name") : anv);
}

// "artists": [{name, join}] -> "A & B" and {"A", "B"}.
std::pair<std::string, std::vector<std::string>> artistsOf(const json& owner) {
    std::string text;
    std::vector<std::string> names;
    const auto it = owner.find("artists");
    if (it == owner.end() || !it->is_array()) return {text, names};
    std::string pendingJoin;
    for (const json& a : *it) {
        if (!a.is_object()) continue;
        const std::string name = nameOf(a);
        if (name.empty()) continue;
        if (!text.empty()) {
            text += pendingJoin.empty() ? std::string(", ") : (pendingJoin == "," ? std::string(", ") : " " + pendingJoin + " ");
        }
        text += name;
        if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
        pendingJoin = trimText(str(a, "join"));
    }
    return {text, names};
}

// A credit's "tracks" ("1 to 4, 6", "A1 to B2", "1-1 to 1-5"; "" = all) over the positions in tracklist order.
std::vector<bool> tracksCovered(const std::string& spec, const std::vector<std::string>& positions) {
    std::vector<bool> out(positions.size(), trimText(spec).empty());
    if (trimText(spec).empty()) return out;
    auto indexOf = [&](const std::string& p) -> int {
        const std::string want = lowerAscii(trimText(p));
        for (std::size_t i = 0; i < positions.size(); ++i) {
            if (lowerAscii(positions[i]) == want) return static_cast<int>(i);
        }
        return -1;
    };
    std::size_t start = 0;
    while (start <= spec.size()) {
        const std::size_t comma = std::min(spec.find(',', start), spec.size());
        const std::string item = spec.substr(start, comma - start);
        const std::string lower = lowerAscii(item);
        const std::size_t to = lower.find(" to ");
        if (to != std::string::npos) {
            const int a = indexOf(item.substr(0, to));
            const int b = indexOf(item.substr(to + 4));
            if (a >= 0 && b >= a) {
                for (int i = a; i <= b; ++i) out[static_cast<std::size_t>(i)] = true;
            }
        } else if (const int i = indexOf(item); i >= 0) {
            out[static_cast<std::size_t>(i)] = true;
        }
        start = comma + 1;
    }
    return out;
}

struct RawCredit {
    std::string name;
    std::string role;        // composer / performer / conductor / ensemble
    std::string instrument;
    std::string tracks;      // range spec ("" = all)
};

std::vector<RawCredit> creditsOf(const json& owner) {
    std::vector<RawCredit> out;
    const auto it = owner.find("extraartists");
    if (it == owner.end() || !it->is_array()) return out;
    for (const json& a : *it) {
        if (!a.is_object()) continue;
        const std::string name = nameOf(a);
        if (name.empty()) continue;
        // One entry can carry several roles: "Violin, Viola", "Conductor, Harpsichord".
        const std::string roles = str(a, "role");
        std::size_t start = 0;
        while (start <= roles.size()) {
            const std::size_t comma = std::min(roles.find(',', start), roles.size());
            const auto [role, instrument] = roleOf(roles.substr(start, comma - start));
            if (!role.empty()) out.push_back({name, role, instrument, str(a, "tracks")});
            start = comma + 1;
        }
    }
    return out;
}

void addCredit(ReleaseTrack& t, const RawCredit& c) {
    if (c.role == "composer") {
        if (t.composer.find(c.name) == std::string::npos) t.composer += (t.composer.empty() ? "" : "; ") + c.name;
        return;
    }
    ReleaseCredit rc{c.name, c.role, c.instrument};
    if (std::find(t.credits.begin(), t.credits.end(), rc) == t.credits.end()) t.credits.push_back(std::move(rc));
}

// "1-3" / "CD2-3" / "2.05" -> disc 1 / 2 / 2; "A1", "3" -> 0 (no disc in the position).
int discOfPosition(const std::string& position) {
    const std::size_t sep = position.find_first_of("-.");
    if (sep == std::string::npos) return 0;
    int disc = 0;
    bool digits = false;
    for (std::size_t i = 0; i < sep; ++i) {
        if (position[i] >= '0' && position[i] <= '9') {
            disc = disc * 10 + (position[i] - '0');
            digits = true;
        }
    }
    return digits && disc < 1000 ? disc : 0;
}

}  // namespace

std::string cleanName(std::string_view name) {
    std::string n = trimText(name);
    while (!n.empty() && n.back() == '*') n.pop_back();
    // " (2)": Discogs numbers people who share a name.
    if (n.size() > 3 && n.back() == ')') {
        const std::size_t open = n.rfind(" (");
        if (open != std::string::npos && open + 2 < n.size() - 1 &&
            std::all_of(n.begin() + static_cast<std::ptrdiff_t>(open) + 2, n.end() - 1, [](char c) { return c >= '0' && c <= '9'; })) {
            n.erase(open);
        }
    }
    return trimText(n);
}

int parseDuration(std::string_view text) {
    const std::string t = trimText(text);
    if (t.empty()) return 0;
    long long total = 0;
    long long part = 0;
    bool any = false;
    for (const char c : t) {
        if (c >= '0' && c <= '9') {
            part = part * 10 + (c - '0');
            any = true;
            if (part > 100000) return 0;
        } else if (c == ':') {
            total = total * 60 + part;
            part = 0;
        } else {
            return 0;
        }
    }
    if (!any) return 0;
    total = total * 60 + part;
    return total > 24 * 3600 ? 0 : static_cast<int>(total * 1000);
}

std::pair<std::string, std::string> roleOf(std::string_view roleText) {
    std::string role = trimText(roleText);
    // "Piano [Steinway D]", "Violin [Solo]": the bracket qualifies, the role is before it.
    if (const std::size_t b = role.find('['); b != std::string::npos) role = trimText(role.substr(0, b));
    const std::string r = lowerAscii(role);
    if (r.empty()) return {};
    if (r == "composed by" || r == "composer" || r == "written-by" || r == "music by" || r == "written by") return {"composer", ""};
    if (r == "conductor" || r == "directed by" || r == "chorus master") return {r == "conductor" ? "conductor" : "", ""};
    if (r == "orchestra" || r == "ensemble" || r == "choir" || r == "chorus" || r == "band" || r == "quartet") return {"ensemble", ""};
    static const char* kNotMusic[] = {" by", "producer", "engineer", "notes", "design", "photograph", "artwork", "editor",
                                      "supervis", "tonmeister", "management", "copyright", "phonographic", "translat",
                                      "coordinat", "liner", "layout", "cover", "manufactur", "distribut", "marketed", "a&r",
                                      "technician", "master", "lyrics", "arrang", "written", "compos", "art direction",
                                      "illustrat", "booklet", "recording", "edited", "executive", "programm", "mixed",
                                      "lacquer", "remix", "sleeve", "painting", "text", "libretto", "transcri", "orchestrat",
                                      "conceived", "concept", "other", "copyist", "researcher", "score", "public relations",
                                      "legal", "licensed", "published", "pressed", "glass", "made", "graphics", "creative",
                                      "dedicatee", "presenter"};
    if (r == "performer" || r == "performed by" || r == "soloist" || r == "musician" || r == "artist" || r == "featuring") {
        return {"performer", ""};
    }
    for (const char* w : kNotMusic) {
        if (r.find(w) != std::string::npos) return {};
    }
    return {"performer", r};
}

std::string searchPath(std::string_view album, std::string_view albumArtist, int limit) {
    std::string path = "/database/search?type=release&release_title=" + percentEncode(trimText(album));
    const std::string artist = trimText(albumArtist);
    if (!artist.empty() && normalizeText(artist) != "various artists") path += "&artist=" + percentEncode(artist);
    return path + "&per_page=" + std::to_string(std::clamp(limit, 1, 50));
}

bool isReleaseId(std::string_view text) {
    return !text.empty() && text.size() <= 12 && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::string releasePath(std::string_view id) { return "/releases/" + std::string(id); }

std::vector<Release> parseSearch(std::string_view jsonText) {
    std::vector<Release> out;
    const auto root = parseObject(jsonText);
    if (!root) return out;
    const auto list = root->find("results");
    if (list == root->end() || !list->is_array()) return out;
    for (const json& j : *list) {
        if (!j.is_object() || !isReleaseId(str(j, "id"))) continue;
        if (const std::string type = str(j, "type"); !type.empty() && type != "release") continue;
        Release r;
        r.source = kService;
        r.id = str(j, "id");
        // "Artist - Title": the search gives one string.
        const std::string both = trimText(str(j, "title"));
        const std::size_t dash = both.find(" - ");
        if (dash != std::string::npos) {
            r.artist = cleanName(both.substr(0, dash));
            r.title = trimText(both.substr(dash + 3));
        } else {
            r.title = both;
        }
        r.year = integer(j, "year");
        r.date = r.year > 0 ? std::to_string(r.year) : std::string();
        r.country = str(j, "country");
        if (const auto l = j.find("label"); l != j.end() && l->is_array() && !l->empty() && (*l)[0].is_string()) {
            r.label = (*l)[0].get<std::string>();
        }
        if (const auto f = j.find("format"); f != j.end() && f->is_array() && !f->empty() && (*f)[0].is_string()) {
            r.format = (*f)[0].get<std::string>();
        }
        r.coverUrl = str(j, "cover_image");
        out.push_back(std::move(r));
    }
    return out;
}

std::optional<Release> parseRelease(std::string_view jsonText) {
    const auto root = parseObject(jsonText);
    if (!root || !isReleaseId(str(*root, "id"))) return std::nullopt;
    const auto tracklist = root->find("tracklist");
    if (tracklist == root->end() || !tracklist->is_array()) return std::nullopt;

    Release r;
    r.source = kService;
    r.id = str(*root, "id");
    r.title = trimText(str(*root, "title"));
    std::tie(r.artist, r.artistNames) = artistsOf(*root);
    r.year = integer(*root, "year");
    r.date = trimText(str(*root, "released"));
    if (r.year == 0 && r.date.size() >= 4) r.year = integer(json{{"y", r.date.substr(0, 4)}}, "y");
    if (r.date.empty() && r.year > 0) r.date = std::to_string(r.year);
    r.country = str(*root, "country");
    if (const auto l = root->find("labels"); l != root->end() && l->is_array() && !l->empty() && (*l)[0].is_object()) {
        r.label = cleanName(str((*l)[0], "name"));
    }
    if (const auto f = root->find("formats"); f != root->end() && f->is_array() && !f->empty() && (*f)[0].is_object()) {
        r.format = str((*f)[0], "name");
    }
    if (const auto im = root->find("images"); im != root->end() && im->is_array()) {
        for (const json& i : *im) {
            if (!i.is_object()) continue;
            if (r.coverUrl.empty() || str(i, "type") == "primary") {
                const std::string uri = str(i, "uri");
                if (!uri.empty()) r.coverUrl = uri;
                if (str(i, "type") == "primary") break;
            }
        }
    }

    // Flatten: headings dropped; an "index" track's sub-tracks are the movements of one work.
    struct Flat {
        const json* track;
        std::string position;
        std::string workTitle;  // "" unless a sub-track of an index
    };
    std::vector<Flat> flat;
    for (const json& t : *tracklist) {
        if (!t.is_object()) continue;
        const std::string type = str(t, "type_");
        if (type == "heading") continue;
        if (type == "index") {
            const auto subs = t.find("sub_tracks");
            if (subs == t.end() || !subs->is_array()) continue;
            for (const json& s : *subs) {
                if (s.is_object() && str(s, "type_") != "heading") flat.push_back({&s, trimText(str(s, "position")), trimText(str(t, "title"))});
            }
            continue;
        }
        flat.push_back({&t, trimText(str(t, "position")), {}});
    }
    std::vector<std::string> positions;
    for (const Flat& f : flat) positions.push_back(f.position);

    const std::vector<RawCredit> releaseCredits = creditsOf(*root);
    std::map<int, int> perDisc;
    for (std::size_t i = 0; i < flat.size(); ++i) {
        const json& t = *flat[i].track;
        ReleaseTrack rt;
        rt.title = trimText(str(t, "title"));
        if (!flat[i].workTitle.empty()) {
            rt.work = flat[i].workTitle;
            rt.title = rt.title.empty() ? flat[i].workTitle : flat[i].workTitle + ": " + rt.title;
        }
        const int disc = discOfPosition(flat[i].position);
        rt.disc = disc > 0 ? disc : 1;
        rt.number = ++perDisc[rt.disc];
        rt.lengthMs = parseDuration(str(t, "duration"));
        std::tie(rt.artist, rt.artistNames) = artistsOf(t);
        if (rt.artist.empty()) {
            rt.artist = r.artist;
            rt.artistNames = r.artistNames;
        }
        for (const RawCredit& c : creditsOf(t)) addCredit(rt, c);
        for (const RawCredit& c : releaseCredits) {
            if (tracksCovered(c.tracks, positions)[i]) addCredit(rt, c);
        }
        rt.id = flat[i].position;
        r.tracks.push_back(std::move(rt));
    }
    r.trackCount = static_cast<int>(r.tracks.size());
    r.discCount = static_cast<int>(perDisc.size());
    return r;
}

}  // namespace mp::core::library::discogs
