#include <cctype>
#include "core/library/musicbrainz.hpp"

#include <algorithm>
#include <nlohmann/json.hpp>

#include "core/text.hpp"

namespace mp::core::library::musicbrainz {

namespace {

using nlohmann::json;

std::string str(const json& j, const char* key) {
    const auto it = j.find(key);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

int integer(const json& j, const char* key) {
    const auto it = j.find(key);
    if (it != j.end() && it->is_number_integer()) {
        const auto v = it->get<long long>();
        return v < 0 || v > 1'000'000'000 ? 0 : static_cast<int>(v);
    }
    return 0;
}

// "A feat. B": every artist-credit entry is {name, joinphrase, artist{...}}; the written form is name + joinphrase.
std::string creditText(const json& j) {
    const auto it = j.find("artist-credit");
    if (it == j.end() || !it->is_array()) {
        return {};
    }
    std::string out;
    for (const json& part : *it) {
        if (!part.is_object()) {
            continue;
        }
        std::string name = str(part, "name");
        if (name.empty()) {
            const auto a = part.find("artist");
            if (a != part.end() && a->is_object()) {
                name = str(*a, "name");
            }
        }
        out += name + str(part, "joinphrase");
    }
    return trimText(out);
}

// The names of an artist credit, one per person or group: {"Casals", "Friends"} for "Casals & Friends".
std::vector<std::string> creditNames(const json& j) {
    std::vector<std::string> out;
    const auto it = j.find("artist-credit");
    if (it == j.end() || !it->is_array()) {
        return out;
    }
    for (const json& part : *it) {
        if (!part.is_object()) {
            continue;
        }
        std::string name = trimText(str(part, "name"));
        if (name.empty()) {
            if (const auto a = part.find("artist"); a != part.end() && a->is_object()) {
                name = trimText(str(*a, "name"));
            }
        }
        if (!name.empty() && std::find(out.begin(), out.end(), name) == out.end()) {
            out.push_back(name);
        }
    }
    return out;
}

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

// Attributes of an instrument / vocal relationship that are not an instrument.
bool isNotInstrument(const std::string& attribute) {
    static const char* kWords[] = {"guest", "solo", "additional", "minor", "co", "assistant", "executive", "lead",
                                   "background", "choir", "pre", "associate", "task"};
    return std::any_of(std::begin(kWords), std::end(kWords), [&](const char* w) { return attribute == w; });
}

// Performer relationships (instrument, vocal, performer, conductor, performing orchestra) -> credits, in the order
// MusicBrainz lists them, each person once per role and instrument.
std::vector<ReleaseCredit> creditsOf(const json& owner) {
    std::vector<ReleaseCredit> out;
    const auto rels = owner.find("relations");
    if (rels == owner.end() || !rels->is_array()) {
        return out;
    }
    for (const json& rel : *rels) {
        if (!rel.is_object()) {
            continue;
        }
        const auto a = rel.find("artist");
        if (a == rel.end() || !a->is_object()) {
            continue;
        }
        const std::string type = str(rel, "type");
        ReleaseCredit c;
        c.name = trimText(str(*a, "name"));
        if (c.name.empty()) {
            continue;
        }
        std::vector<std::string> attributes;
        if (const auto at = rel.find("attributes"); at != rel.end() && at->is_array()) {
            for (const json& v : *at) {
                if (v.is_string()) {
                    const std::string lower = lowerAscii(trimText(v.get<std::string>()));
                    if (!lower.empty() && !isNotInstrument(lower)) attributes.push_back(lower);
                }
            }
        }
        if (type == "instrument") {
            c.role = "performer";
            c.instrument = attributes.empty() ? std::string() : attributes.front();
        } else if (type == "vocal") {
            c.role = "performer";
            c.instrument = attributes.empty() ? std::string("vocals") : attributes.front();
        } else if (type == "performer") {
            c.role = "performer";
        } else if (type == "conductor") {
            c.role = "conductor";
        } else if (type == "performing orchestra") {
            c.role = "ensemble";
        } else {
            continue;  // composer, producer, engineer, recording of ...: not performers
        }
        if (std::find(out.begin(), out.end(), c) == out.end()) {
            out.push_back(std::move(c));
        }
    }
    return out;
}

// Works a work is part of: its "parts" relationships that point backward (the parent).
std::vector<WorkRef> parentsOf(const json& work) {
    std::vector<WorkRef> out;
    const auto rels = work.find("relations");
    if (rels == work.end() || !rels->is_array()) {
        return out;
    }
    for (const json& rel : *rels) {
        if (!rel.is_object() || str(rel, "type") != "parts" || str(rel, "direction") != "backward") {
            continue;
        }
        const auto w = rel.find("work");
        if (w == rel.end() || !w->is_object()) {
            continue;
        }
        WorkRef ref{str(*w, "id"), trimText(str(*w, "title"))};
        if (isMbid(ref.id) && std::find(out.begin(), out.end(), ref) == out.end()) {
            out.push_back(std::move(ref));
        }
    }
    return out;
}

std::optional<json> parseObject(std::string_view text) {
    json j = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) {
        return std::nullopt;
    }
    return j;
}

std::string labelOf(const json& release) {
    const auto it = release.find("label-info");
    if (it == release.end() || !it->is_array()) {
        return {};
    }
    for (const json& info : *it) {
        const auto l = info.find("label");
        if (l != info.end() && l->is_object()) {
            const std::string name = str(*l, "name");
            if (!name.empty()) {
                return name;
            }
        }
    }
    return {};
}

void fillCommon(const json& j, Release& r) {
    r.source = kService;
    r.id = str(j, "id");
    r.title = str(j, "title");
    r.artist = creditText(j);
    r.artistNames = creditNames(j);
    r.date = str(j, "date");
    r.year = yearOfDate(r.date);
    r.country = str(j, "country");
    r.label = labelOf(j);
    if (const auto g = j.find("release-group"); g != j.end() && g->is_object()) {
        r.groupId = str(*g, "id");
    }
}

// Composer and work of a recording: its "performance" relationships point at a work, whose "composer"
// relationships point at artists.
void fillWork(const json& recording, ReleaseTrack& t) {
    const auto rels = recording.find("relations");
    if (rels == recording.end() || !rels->is_array()) {
        return;
    }
    for (const json& rel : *rels) {
        if (!rel.is_object() || str(rel, "type") != "performance") {
            continue;
        }
        const auto w = rel.find("work");
        if (w == rel.end() || !w->is_object()) {
            continue;
        }
        if (t.work.empty()) {
            t.work = str(*w, "title");
            t.workId = str(*w, "id");
            t.workParents = parentsOf(*w);
        }
        const auto wr = w->find("relations");
        if (wr == w->end() || !wr->is_array()) {
            continue;
        }
        for (const json& wrel : *wr) {
            if (!wrel.is_object() || str(wrel, "type") != "composer") {
                continue;
            }
            const auto a = wrel.find("artist");
            if (a == wrel.end() || !a->is_object()) {
                continue;
            }
            const std::string name = str(*a, "name");
            if (!name.empty() && t.composer.find(name) == std::string::npos) {
                t.composer += (t.composer.empty() ? "" : "; ") + name;
            }
        }
    }
}

std::string escapeLucene(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out;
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

}  // namespace

int yearOfDate(std::string_view date) {
    if (date.size() < 4) {
        return 0;
    }
    int year = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        if (date[i] < '0' || date[i] > '9') {
            return 0;
        }
        year = year * 10 + (date[i] - '0');
    }
    return year;
}

bool isMbid(std::string_view text) {
    if (text.size() != 36) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == '-'; });
}

namespace {
// Words for a Lucene field: everything that is not a letter or digit separates words, so "Bach, J.S.: Works for Lute
// Vol.2" becomes "bach works for lute vol 2". Bytes >= 0x80 count as letters (UTF-8 names stay whole; MusicBrainz folds
// accents itself). Single letters (initials like "J.S.") are dropped: they match nearly everything.
std::vector<std::string> searchWords(std::string_view text) {
    std::vector<std::string> out;
    std::string word;
    auto flush = [&] {
        if (word.size() > 1 || (word.size() == 1 && word[0] >= '0' && word[0] <= '9')) {
            if (std::find(out.begin(), out.end(), word) == out.end()) out.push_back(word);
        }
        word.clear();
    };
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if (c >= 0x80 || std::isalnum(c) != 0) {
            word += c < 0x80 ? static_cast<char>(std::tolower(c)) : ch;
        } else {
            flush();
        }
    }
    flush();
    return out;
}

std::string group(const char* field, const std::vector<std::string>& words) {
    std::string q = std::string(field) + ":(";
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (i > 0) q += ' ';
        q += words[i];
    }
    return q + ")";
}
}  // namespace

// Loose on purpose: release titles are written in many ways (classical ones above all), so the words are searched, not
// the exact phrase; MusicBrainz scores releases with more of the words higher, and rankRelease orders them after that.
std::string searchQuery(std::string_view album, std::string_view albumArtist) {
    const auto titleWords = searchWords(album);
    std::string q = titleWords.empty() ? "release:\"" + escapeLucene(trimText(album)) + "\"" : group("release", titleWords);
    const std::string artist = trimText(albumArtist);
    if (!artist.empty() && normalizeText(artist) != "various artists") {
        const auto artistWords = searchWords(artist);
        if (!artistWords.empty()) q += " AND " + group("artist", artistWords);
    }
    return q;
}

std::string searchPath(std::string_view luceneQuery, int limit) {
    return "/ws/2/release/?query=" + percentEncode(luceneQuery) + "&limit=" + std::to_string(std::clamp(limit, 1, 25)) + "&fmt=json";
}

std::string releasePath(std::string_view mbid) {
    // Same set Picard asks for, minus what is not needed here: recordings with their artist credits, and the
    // work relationships that carry the composer.
    return "/ws/2/release/" + std::string(mbid) +
           "?inc=artist-credits+labels+recordings+release-groups+media+artist-rels+recording-rels+work-rels+"
           "recording-level-rels+work-level-rels&fmt=json";
}

std::string coverListUrl(std::string_view releaseMbid) { return "https://coverartarchive.org/release/" + std::string(releaseMbid); }

std::string coverFrontUrl(std::string_view releaseMbid, int size) {
    const int s = size <= 250 ? 250 : (size <= 500 ? 500 : 1200);
    return "https://coverartarchive.org/release/" + std::string(releaseMbid) + "/front-" + std::to_string(s);
}

std::vector<Release> parseSearch(std::string_view jsonText) {
    std::vector<Release> out;
    const auto root = parseObject(jsonText);
    if (!root) {
        return out;
    }
    const auto list = root->find("releases");
    if (list == root->end() || !list->is_array()) {
        return out;
    }
    for (const json& j : *list) {
        if (!j.is_object() || str(j, "id").empty()) {
            continue;
        }
        Release r;
        fillCommon(j, r);
        r.score = std::clamp(integer(j, "score"), 0, 100);
        r.trackCount = integer(j, "track-count");
        if (const auto media = j.find("media"); media != j.end() && media->is_array()) {
            r.discCount = static_cast<int>(media->size());
            if (!media->empty() && (*media)[0].is_object()) {
                r.format = str((*media)[0], "format");
            }
        }
        out.push_back(std::move(r));
    }
    return out;
}

std::optional<Release> parseRelease(std::string_view jsonText) {
    const auto root = parseObject(jsonText);
    if (!root || str(*root, "id").empty() || root->find("media") == root->end()) {
        return std::nullopt;
    }
    Release r;
    fillCommon(*root, r);
    r.credits = creditsOf(*root);
    const auto media = root->find("media");
    if (!media->is_array()) {
        return std::nullopt;
    }
    int disc = 0;
    for (const json& m : *media) {
        if (!m.is_object()) {
            continue;
        }
        ++disc;
        if (r.format.empty()) {
            r.format = str(m, "format");
        }
        const int position = integer(m, "position");
        const int discNo = position > 0 ? position : disc;
        const auto tracks = m.find("tracks");
        if (tracks == m.end() || !tracks->is_array()) {
            continue;
        }
        int index = 0;
        for (const json& t : *tracks) {
            if (!t.is_object()) {
                continue;
            }
            ++index;
            ReleaseTrack rt;
            rt.disc = discNo;
            rt.number = integer(t, "position") > 0 ? integer(t, "position") : index;
            rt.title = str(t, "title");
            rt.lengthMs = integer(t, "length");
            rt.artist = creditText(t);
            rt.artistNames = creditNames(t);
            if (const auto rec = t.find("recording"); rec != t.end() && rec->is_object()) {
                rt.id = str(*rec, "id");
                if (rt.title.empty()) {
                    rt.title = str(*rec, "title");
                }
                if (rt.lengthMs == 0) {
                    rt.lengthMs = integer(*rec, "length");
                }
                if (rt.artist.empty()) {
                    rt.artist = creditText(*rec);
                    rt.artistNames = creditNames(*rec);
                }
                rt.credits = creditsOf(*rec);
                fillWork(*rec, rt);
            }
            r.tracks.push_back(std::move(rt));
        }
    }
    r.discCount = disc;
    r.trackCount = static_cast<int>(r.tracks.size());
    return r;
}

std::vector<CoverImage> parseCoverList(std::string_view jsonText) {
    std::vector<CoverImage> out;
    const auto root = parseObject(jsonText);
    if (!root) {
        return out;
    }
    const auto list = root->find("images");
    if (list == root->end() || !list->is_array()) {
        return out;
    }
    for (const json& j : *list) {
        if (!j.is_object() || str(j, "image").empty()) {
            continue;
        }
        CoverImage c;
        c.url = str(j, "image");
        if (const auto th = j.find("thumbnails"); th != j.end() && th->is_object()) {
            c.thumbnail = str(*th, "500");
            if (c.thumbnail.empty()) {
                c.thumbnail = str(*th, "large");
            }
        }
        if (const auto f = j.find("front"); f != j.end() && f->is_boolean()) {
            c.front = f->get<bool>();
        }
        out.push_back(std::move(c));
    }
    // Fronts first; the archive lists them in upload order otherwise.
    std::stable_sort(out.begin(), out.end(), [](const CoverImage& a, const CoverImage& b) { return a.front && !b.front; });
    return out;
}

// ---- works (M7b): collections such as "The Four Seasons" ---------------------------------------------------------

std::string workPath(std::string_view mbid) {
    return "/ws/2/work/" + std::string(mbid) + "?inc=work-rels+aliases+artist-rels&fmt=json";
}

std::string workSearchPath(std::string_view title, std::string_view composer, int limit) {
    const auto titleWords = searchWords(title);
    std::string q = titleWords.empty() ? "work:\"" + escapeLucene(trimText(title)) + "\"" : group("work", titleWords);
    const auto composerWords = searchWords(composer);
    if (!composerWords.empty()) q += " AND " + group("artist", composerWords);
    return "/ws/2/work/?query=" + percentEncode(q) + "&limit=" + std::to_string(std::clamp(limit, 1, 25)) + "&fmt=json";
}

namespace {
// The name people read: the primary English alias, else any English alias, else the work's own title.
std::string englishTitle(const json& work) {
    const std::string own = trimText(str(work, "title"));
    const auto aliases = work.find("aliases");
    if (aliases == work.end() || !aliases->is_array()) {
        return own;
    }
    std::string anyEnglish;
    for (const json& a : *aliases) {
        if (!a.is_object() || str(a, "locale") != "en") continue;
        const std::string name = trimText(str(a, "name"));
        if (name.empty()) continue;
        const auto primary = a.find("primary");
        if (primary != a.end() && primary->is_boolean() && primary->get<bool>()) return name;
        if (anyEnglish.empty()) anyEnglish = name;
    }
    return anyEnglish.empty() ? own : anyEnglish;
}

std::string composersOf(const json& work) {
    std::string out;
    const auto rels = work.find("relations");
    if (rels == work.end() || !rels->is_array()) return out;
    for (const json& rel : *rels) {
        if (!rel.is_object() || str(rel, "type") != "composer") continue;
        const auto a = rel.find("artist");
        if (a == rel.end() || !a->is_object()) continue;
        const std::string name = trimText(str(*a, "name"));
        if (!name.empty() && out.find(name) == std::string::npos) out += (out.empty() ? "" : "; ") + name;
    }
    return out;
}

MbWork workOf(const json& j) {
    MbWork w;
    w.id = str(j, "id");
    w.title = trimText(str(j, "title"));
    w.englishTitle = englishTitle(j);
    w.type = str(j, "type");
    w.composer = composersOf(j);
    w.parents = parentsOf(j);
    w.score = std::clamp(integer(j, "score"), 0, 100);
    return w;
}
}  // namespace

std::optional<MbWork> parseWork(std::string_view jsonText) {
    const auto root = parseObject(jsonText);
    if (!root || !isMbid(str(*root, "id"))) {
        return std::nullopt;
    }
    return workOf(*root);
}

std::vector<MbWork> parseWorkSearch(std::string_view jsonText) {
    std::vector<MbWork> out;
    const auto root = parseObject(jsonText);
    if (!root) return out;
    const auto list = root->find("works");
    if (list == root->end() || !list->is_array()) return out;
    for (const json& j : *list) {
        if (j.is_object() && isMbid(str(j, "id"))) out.push_back(workOf(j));
    }
    return out;
}

// An opus or catalogue set ("Il cimento dell'armonia e dell'inventione, Op. 8", "Six Sonatas, BWV 1001-1006") is less
// telling than a named set ("Le quattro stagioni"): a parent whose title carries an opus or catalog number comes last.
std::optional<WorkRef> chooseCollection(const std::vector<WorkRef>& parents) {
    if (parents.empty()) {
        return std::nullopt;
    }
    auto numbered = [](const std::string& title) {
        const std::string t = lowerAscii(title);
        for (const char* marker : {"op.", "opus", "bwv", "rv ", "hwv", "k.", "kv", "hob.", "d.", "woo"}) {
            if (t.find(marker) != std::string::npos) return true;
        }
        return false;
    };
    for (const WorkRef& p : parents) {
        if (!numbered(p.title)) return p;
    }
    return parents.front();
}

}  // namespace mp::core::library::musicbrainz
