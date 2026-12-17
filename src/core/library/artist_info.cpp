#include "core/library/artist_info.hpp"

#include <algorithm>
#include <array>
#include <cctype>

#include <nlohmann/json.hpp>

#include "core/lastfm/discovery.hpp"
#include "core/lastfm/history_import.hpp"
#include "core/lastfm/lastfm.hpp"
#include "core/text.hpp"

namespace mp::core::library::artistinfo {

using nlohmann::json;

namespace {

json parseObject(std::string_view text) {
    json root = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded() || !root.is_object()) {
        return json();
    }
    return root;
}

std::string stringOf(const json& obj, const char* key) {
    if (!obj.is_object()) {
        return {};
    }
    const auto it = obj.find(key);
    return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string();
}

double numberOf(const json& obj, const char* key) {
    if (!obj.is_object()) {
        return 0;
    }
    const auto it = obj.find(key);
    if (it == obj.end()) {
        return 0;
    }
    if (it->is_number()) {
        return it->get<double>();
    }
    if (it->is_string()) {
        try {
            return std::stod(it->get<std::string>());
        } catch (...) {
            return 0;
        }
    }
    return 0;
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

std::string percentDecode(std::string_view text) {
    std::string out;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() + 0 && hex(text[i + 1]) >= 0 && hex(text[i + 2]) >= 0) {
            out += static_cast<char>(hex(text[i + 1]) * 16 + hex(text[i + 2]));
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

// "Bach, Johann Sebastian" -> "Johann Sebastian Bach". Names without a comma are returned as they are.
std::string flipSortName(std::string_view name) {
    const auto comma = name.find(", ");
    if (comma == std::string_view::npos) {
        return std::string(name);
    }
    return std::string(name.substr(comma + 2)) + " " + std::string(name.substr(0, comma));
}

bool sameName(std::string_view a, std::string_view b) {
    const std::string ka = lastfm::artistKey(a);
    const std::string kb = lastfm::artistKey(b);
    if (ka.empty() || kb.empty()) {
        return false;
    }
    return ka == kb || ka == lastfm::artistKey(flipSortName(b)) || lastfm::artistKey(flipSortName(a)) == kb;
}

int wordCount(std::string_view text) {
    int n = 0;
    bool in = false;
    for (const char c : text) {
        const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
        if (!space && !in) ++n;
        in = !space;
    }
    return n;
}

constexpr std::array<const char*, 12> kMonths = {"January", "February", "March",     "April",   "May",      "June",
                                                 "July",    "August",   "September", "October", "November", "December"};

bool allDigits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

}  // namespace

std::string formatDate(std::string_view iso) {
    const std::string s = trimText(std::string(iso));
    const auto first = s.find('-');
    const std::string year = s.substr(0, first);
    if (year.size() != 4 || !allDigits(year)) {
        return {};
    }
    if (first == std::string::npos) {
        return year;
    }
    const auto second = s.find('-', first + 1);
    const std::string month = s.substr(first + 1, second == std::string::npos ? std::string::npos : second - first - 1);
    if (month.size() != 2 || !allDigits(month)) {
        return year;
    }
    const int m = std::stoi(month);
    if (m < 1 || m > 12) {
        return year;
    }
    if (second == std::string::npos) {
        return std::string(kMonths[static_cast<std::size_t>(m - 1)]) + " " + year;
    }
    const std::string day = s.substr(second + 1);
    if (day.size() != 2 || !allDigits(day) || std::stoi(day) < 1 || std::stoi(day) > 31) {
        return std::string(kMonths[static_cast<std::size_t>(m - 1)]) + " " + year;
    }
    return std::to_string(std::stoi(day)) + " " + kMonths[static_cast<std::size_t>(m - 1)] + " " + year;
}

std::string biggerThumbnail(std::string_view url, int width) {
    // …/thumb/a/ab/File.jpg/320px-File.jpg
    if (url.find("/thumb/") == std::string_view::npos) {
        return std::string(url);
    }
    const auto slash = url.rfind('/');
    if (slash == std::string_view::npos) {
        return std::string(url);
    }
    const std::string_view last = url.substr(slash + 1);
    const auto px = last.find("px-");
    if (px == std::string_view::npos || px == 0 || !allDigits(last.substr(0, px))) {
        return std::string(url);
    }
    return std::string(url.substr(0, slash + 1)) + std::to_string(width) + std::string(last.substr(px));
}

// ---- builders and parsers -----------------------------------------------------------------------------------------------

std::string mbSearchUrl(std::string_view name) {
    const std::string q = "artist:\"" + escapeLucene(name) + "\" OR alias:\"" + escapeLucene(name) + "\"";
    return "https://musicbrainz.org/ws/2/artist/?query=" + lastfm::urlEncode(q) + "&fmt=json&limit=6";
}

std::string mbLookupUrl(std::string_view mbid) {
    return "https://musicbrainz.org/ws/2/artist/" + lastfm::urlEncode(mbid) + "?inc=url-rels+tags&fmt=json";
}

std::string wikidataUrl(std::string_view qid) {
    return "https://www.wikidata.org/w/api.php?action=wbgetentities&ids=" + lastfm::urlEncode(qid) +
           "&props=sitelinks&sitefilter=enwiki&format=json";
}

std::string wikipediaSummaryUrl(std::string_view title, std::string_view lang) {
    std::string t = percentDecode(title);
    std::replace(t.begin(), t.end(), ' ', '_');
    return "https://" + std::string(lang) + ".wikipedia.org/api/rest_v1/page/summary/" + lastfm::urlEncode(t);
}

std::string deezerSearchUrl(std::string_view name) {
    return "https://api.deezer.com/search/artist?q=" + lastfm::urlEncode(name) + "&limit=5";
}

std::string chooseDeezerPhoto(std::string_view searchJson, std::string_view name) {
    const json root = parseObject(searchJson);
    const auto list = root.find("data");
    if (!root.is_object() || list == root.end() || !list->is_array()) {
        return {};
    }
    std::string best;
    double bestFans = -1;
    for (const auto& a : *list) {
        if (!sameName(stringOf(a, "name"), name)) {
            continue;
        }
        std::string url = stringOf(a, "picture_big");
        if (url.empty()) {
            url = stringOf(a, "picture_xl");
        }
        // An artist without a picture gets an address with an empty hash ("…/images/artist//500x500-…").
        if (url.empty() || url.find("/artist//") != std::string::npos) {
            continue;
        }
        const double fans = numberOf(a, "nb_fan");
        if (fans > bestFans) {
            bestFans = fans;
            best = std::move(url);
        }
    }
    return best;
}

std::string chooseArtist(std::string_view searchJson, std::string_view name) {
    const json root = parseObject(searchJson);
    const auto list = root.find("artists");
    if (!root.is_object() || list == root.end() || !list->is_array()) {
        return {};
    }
    struct Hit {
        std::string id;
        double score = 0;
        bool named = false;
    };
    std::vector<Hit> hits;
    for (const auto& a : *list) {
        Hit h;
        h.id = stringOf(a, "id");
        h.score = numberOf(a, "score");
        if (h.id.empty()) {
            continue;
        }
        h.named = sameName(stringOf(a, "name"), name) || sameName(stringOf(a, "sort-name"), name);
        if (!h.named) {
            if (const auto al = a.find("aliases"); al != a.end() && al->is_array()) {
                for (const auto& alias : *al) {
                    if (sameName(stringOf(alias, "name"), name) || sameName(stringOf(alias, "sort-name"), name)) {
                        h.named = true;
                        break;
                    }
                }
            }
        }
        hits.push_back(std::move(h));
    }
    // Best score first, MusicBrainz already sorts that way but do not rely on it.
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& x, const Hit& y) { return x.score > y.score; });
    // Prefer an entry whose own name matches (not only an alias) and then the best score.
    for (const Hit& h : hits) {
        if (h.named && h.score >= 80) {
            return h.id;
        }
    }
    if (wordCount(name) >= 2 && !hits.empty() && hits[0].score >= 95 && (hits.size() == 1 || hits[0].score - hits[1].score >= 15)) {
        return hits[0].id;
    }
    return {};
}

std::optional<Facts> parseLookup(std::string_view text) {
    const json root = parseObject(text);
    if (!root.is_object() || stringOf(root, "id").empty()) {
        return std::nullopt;
    }
    Facts f;
    f.mbid = stringOf(root, "id");
    f.name = stringOf(root, "name");
    f.type = stringOf(root, "type");
    if (const auto life = root.find("life-span"); life != root.end() && life->is_object()) {
        f.born = stringOf(*life, "begin");
        f.died = stringOf(*life, "end");
    }
    if (const auto a = root.find("begin-area"); a != root.end()) {
        f.bornPlace = stringOf(*a, "name");
    }
    if (const auto a = root.find("end-area"); a != root.end()) {
        f.diedPlace = stringOf(*a, "name");
    }
    if (const auto tags = root.find("tags"); tags != root.end() && tags->is_array()) {
        std::vector<std::pair<double, std::string>> sorted;
        for (const auto& t : *tags) {
            const std::string name = stringOf(t, "name");
            if (!name.empty()) {
                sorted.emplace_back(numberOf(t, "count"), name);
            }
        }
        std::stable_sort(sorted.begin(), sorted.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        for (const auto& [count, name] : sorted) {
            if (f.tags.size() >= 6) break;
            f.tags.push_back(name);
        }
    }
    if (const auto rels = root.find("relations"); rels != root.end() && rels->is_array()) {
        for (const auto& r : *rels) {
            const std::string type = stringOf(r, "type");
            const auto url = r.find("url");
            const std::string resource = url != r.end() ? stringOf(*url, "resource") : std::string();
            if (type == "wikidata") {
                const auto q = resource.rfind("/Q");
                if (q != std::string::npos && f.wikidataId.empty()) {
                    f.wikidataId = resource.substr(q + 1);
                }
            } else if (type == "wikipedia") {
                const std::string prefix = "https://en.wikipedia.org/wiki/";
                if (resource.rfind(prefix, 0) == 0 && f.wikipediaTitle.empty()) {
                    f.wikipediaTitle = percentDecode(resource.substr(prefix.size()));
                }
            }
        }
    }
    return f;
}

std::string parseWikidataTitle(std::string_view text, std::string_view qid) {
    const json root = parseObject(text);
    const auto entities = root.find("entities");
    if (!root.is_object() || entities == root.end() || !entities->is_object()) {
        return {};
    }
    const auto entity = entities->find(std::string(qid));
    if (entity == entities->end() || !entity->is_object()) {
        return {};
    }
    const auto links = entity->find("sitelinks");
    if (links == entity->end() || !links->is_object()) {
        return {};
    }
    const auto en = links->find("enwiki");
    return en != links->end() ? stringOf(*en, "title") : std::string();
}

std::optional<Summary> parseWikipediaSummary(std::string_view text) {
    const json root = parseObject(text);
    if (!root.is_object() || root.find("extract") == root.end()) {
        return std::nullopt;
    }
    Summary s;
    s.title = stringOf(root, "title");
    s.text = trimText(stringOf(root, "extract"));
    s.disambiguation = stringOf(root, "type") == "disambiguation";
    if (const auto c = root.find("content_urls"); c != root.end() && c->is_object()) {
        if (const auto d = c->find("desktop"); d != c->end()) {
            s.pageUrl = stringOf(*d, "page");
        }
    }
    if (const auto o = root.find("originalimage"); o != root.end()) {
        s.originalWidth = static_cast<int>(numberOf(*o, "width"));
    }
    if (const auto t = root.find("thumbnail"); t != root.end()) {
        s.imageUrl = stringOf(*t, "source");
    }
    if (s.imageUrl.empty()) {
        if (const auto o = root.find("originalimage"); o != root.end()) {
            s.imageUrl = stringOf(*o, "source");
        }
    }
    return s;
}

// ---- the chain ------------------------------------------------------------------------------------------------------------

Fetch::Fetch(std::string name, std::string mbid, std::string lastfmKey, bool lastfmOnly, bool deezerPhoto)
    : name_(std::move(name)), lastfmKey_(std::move(lastfmKey)), lastfmOnly_(lastfmOnly), deezerPhoto_(deezerPhoto) {
    info_.mbid = std::move(mbid);
    if (lastfmOnly) {
        step_ = lastfmKey_.empty() ? Step::Done : Step::LastFm;
    } else if (!info_.mbid.empty()) {
        step_ = Step::Lookup;
    }
}

std::optional<Request> Fetch::next() const {
    constexpr std::int64_t ttl = kRefreshSeconds;
    switch (step_) {
        case Step::Search:
            return Request{"musicbrainz", mbSearchUrl(name_), ttl};
        case Step::Lookup:
            return Request{"musicbrainz", mbLookupUrl(info_.mbid), ttl};
        case Step::Wikidata:
            return Request{"wikidata", wikidataUrl(wikidataId_), ttl};
        case Step::Summary:
            return Request{"wikipedia", wikipediaSummaryUrl(wikipediaTitle_), ttl};
        case Step::LastFm:
            return Request{"lastfm", lastfm::getUrl(lastfm::artistInfoParams(lastfmKey_, name_)), ttl};
        case Step::Deezer:
            return Request{"deezer", deezerSearchUrl(name_), ttl};
        case Step::Done:
            break;
    }
    return std::nullopt;
}

void Fetch::toLastFmOrDone() {
    if (lastfmKey_.empty()) {
        toPhotoOrDone();
    } else {
        step_ = Step::LastFm;
    }
}

// Deezer is only asked for a picture nobody else gave (and never in the Last.fm-only mode).
void Fetch::toPhotoOrDone() { step_ = deezerPhoto_ && !lastfmOnly_ && info_.photoUrl.empty() ? Step::Deezer : Step::Done; }

void Fetch::accept(std::string_view body) {
    switch (step_) {
        case Step::Search: {
            info_.mbid = chooseArtist(body, name_);
            if (info_.mbid.empty()) {
                toLastFmOrDone();
            } else {
                step_ = Step::Lookup;
            }
            break;
        }
        case Step::Lookup: {
            const auto f = parseLookup(body);
            if (!f) {
                toLastFmOrDone();
                break;
            }
            facts_ = *f;
            haveFacts_ = true;
            info_.mbid = f->mbid;
            info_.isGroup = f->type == "Group" || f->type == "Orchestra" || f->type == "Choir";
            info_.born = formatDate(f->born);
            info_.died = formatDate(f->died);
            info_.bornPlace = f->bornPlace;
            info_.diedPlace = f->diedPlace;
            info_.tags = f->tags;
            wikipediaTitle_ = f->wikipediaTitle;
            wikidataId_ = f->wikidataId;
            if (!wikipediaTitle_.empty()) {
                step_ = Step::Summary;
            } else if (!wikidataId_.empty()) {
                step_ = Step::Wikidata;
            } else {
                toLastFmOrDone();
            }
            break;
        }
        case Step::Wikidata: {
            wikipediaTitle_ = parseWikidataTitle(body, wikidataId_);
            if (wikipediaTitle_.empty()) {
                toLastFmOrDone();
            } else {
                step_ = Step::Summary;
            }
            break;
        }
        case Step::Summary: {
            const auto s = parseWikipediaSummary(body);
            if (!s || s->disambiguation || s->text.empty()) {
                toLastFmOrDone();
                break;
            }
            info_.summary = s->text;
            info_.source = "wikipedia";
            info_.sourceUrl = s->pageUrl;
            info_.license = "CC BY-SA 4.0";
            if (!s->imageUrl.empty()) {
                // Wikimedia only serves thumbnails in fixed steps (…, 330, 500, 960, …) and refuses ones wider than the original:
                // ask for the 500 px step when the original is at least that wide, otherwise keep the thumbnail it offered.
                constexpr int kStep = 500;
                info_.photoUrl = s->originalWidth >= kStep ? biggerThumbnail(s->imageUrl, kStep) : s->imageUrl;
            }
            toPhotoOrDone();
            break;
        }
        case Step::LastFm: {
            const auto bio = lastfm::parseArtistInfo(body);
            if (bio && !bio->summary.empty()) {
                info_.summary = bio->summary;
                info_.source = "lastfm";
                info_.sourceUrl = bio->url;
                info_.license = "";
                if (info_.tags.empty()) {
                    info_.tags.assign(bio->tags.begin(), bio->tags.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(bio->tags.size(), 6)));
                }
            }
            toPhotoOrDone();
            break;
        }
        case Step::Deezer:
            info_.photoUrl = chooseDeezerPhoto(body, name_);
            step_ = Step::Done;
            break;
        case Step::Done:
            break;
    }
}

void Fetch::fail(int status) {
    if (step_ == Step::Deezer) {  // no picture is a small loss: keep the text, do not ask again at once
        step_ = Step::Done;
        return;
    }
    if (status == 0 || status == 429 || status >= 500) {
        temporary_ = true;
    }
    switch (step_) {
        case Step::Search:
        case Step::Lookup:
        case Step::Wikidata:
        case Step::Summary:
            toLastFmOrDone();
            break;
        case Step::LastFm:
            toPhotoOrDone();
            break;
        case Step::Deezer:
        case Step::Done:
            break;
    }
}

// ---- storing --------------------------------------------------------------------------------------------------------------

namespace {

std::string joinTags(const std::vector<std::string>& tags) {
    std::string out;
    for (const auto& t : tags) {
        if (!out.empty()) out += '\n';
        out += t;
    }
    return out;
}

std::vector<std::string> splitTags(const std::string& text) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at <= text.size()) {
        const auto nl = text.find('\n', at);
        const std::string part = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        if (!part.empty()) out.push_back(part);
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    return out;
}

}  // namespace

std::optional<Info> load(Database& db, std::int64_t artistId) {
    Statement s = db.prepare(
        "SELECT summary, born, died, born_place, died_place, tags, source, source_url, license, mbid, photo_url, image_hash, "
        "photo_declined, fetched_at FROM artist_info WHERE artist_id = ?1");
    s.bind(1, artistId);
    if (!s.step()) {
        return std::nullopt;
    }
    Info i;
    i.summary = s.getText(0);
    i.born = s.getText(1);
    i.died = s.getText(2);
    i.bornPlace = s.getText(3);
    i.diedPlace = s.getText(4);
    i.tags = splitTags(s.getText(5));
    i.source = s.getText(6);
    i.sourceUrl = s.getText(7);
    i.license = s.getText(8);
    i.mbid = s.getText(9);
    i.photoUrl = s.getText(10);
    i.photoHash = s.getText(11);
    i.photoDeclined = s.getInt(12) != 0;
    i.fetchedAt = s.getInt(13);
    return i;
}

void save(Database& db, std::int64_t artistId, const Info& info, std::int64_t now) {
    Statement s = db.prepare(
        "INSERT INTO artist_info(artist_id, summary, born, died, born_place, died_place, tags, source, source_url, license, mbid, "
        "photo_url, image_hash, fetched_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14) "
        "ON CONFLICT(artist_id) DO UPDATE SET summary = excluded.summary, born = excluded.born, died = excluded.died, "
        "born_place = excluded.born_place, died_place = excluded.died_place, tags = excluded.tags, source = excluded.source, "
        "source_url = excluded.source_url, license = excluded.license, mbid = excluded.mbid, photo_url = excluded.photo_url, "
        "image_hash = CASE WHEN excluded.image_hash <> '' THEN excluded.image_hash ELSE artist_info.image_hash END, "
        "fetched_at = excluded.fetched_at");
    s.bind(1, artistId)
        .bind(2, info.summary)
        .bind(3, info.born)
        .bind(4, info.died)
        .bind(5, info.bornPlace)
        .bind(6, info.diedPlace)
        .bind(7, joinTags(info.tags))
        .bind(8, info.source)
        .bind(9, info.sourceUrl)
        .bind(10, info.license)
        .bind(11, info.mbid)
        .bind(12, info.photoUrl)
        .bind(13, info.photoHash)
        .bind(14, now);
    s.run();
}

void declinePhoto(Database& db, std::int64_t artistId) {
    Statement s = db.prepare(
        "INSERT INTO artist_info(artist_id, photo_declined, fetched_at) VALUES (?1, 1, 0) "
        "ON CONFLICT(artist_id) DO UPDATE SET photo_declined = 1");
    s.bind(1, artistId);
    s.run();
}

void forgetPhotoDecision(Database& db, std::int64_t artistId) {
    Statement s = db.prepare("UPDATE artist_info SET photo_declined = 0 WHERE artist_id = ?1");
    s.bind(1, artistId);
    s.run();
}

bool needsRefresh(const std::optional<Info>& stored, std::int64_t now) {
    if (!stored || stored->fetchedAt <= 0) {
        return true;
    }
    const std::int64_t age = now - stored->fetchedAt;
    return age >= (stored->empty() ? kRetrySeconds : kRefreshSeconds);
}

void clearAll(Database& db) { db.exec("DELETE FROM artist_info"); }

}  // namespace mp::core::library::artistinfo
