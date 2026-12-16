#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/library/database.hpp"

namespace mp::core::library::artistinfo {

// ---- Online info for artists and composers (milestone 9, SPEC §8c, D93, D94) -----------------------------------------
//
// Sources, in order: MusicBrainz (the artist, its life span and places, and the link to Wikidata / Wikipedia), Wikidata
// (which Wikipedia page that is), Wikipedia's summary (text and picture). If any step finds nothing, Last.fm's bio is the
// fallback (needs the user's API key). When none of them has a picture, Deezer's public artist search is asked for one
// (an exact name match only; the app shows "Photo: Deezer" next to it). Qt-free: `Fetch` is a small state machine that says which request to make next and
// is fed the answers, so the whole chain is tested without a network; the app (LibraryController) sends the requests and
// keeps the answers in the same HTTP cache as the other online services.
//
// NOT TESTED AGAINST THE REAL SERVICES: parsers follow the documentation and answers written by hand.

inline constexpr std::int64_t kRefreshSeconds = 30LL * 24 * 3600;  // SPEC §8c: refreshed after 30 days
inline constexpr std::int64_t kRetrySeconds = 24LL * 3600;         // nothing found: look again after a day, not a month

struct Info {
    std::string summary;      // plain text, "" = none found
    std::string born;         // "31 March 1685", "March 1685", "1685" or ""; for a group: when it formed
    std::string died;         // for a group: when it broke up
    std::string bornPlace;
    std::string diedPlace;
    std::vector<std::string> tags;
    std::string source;       // "wikipedia", "lastfm" or "" (nothing found)
    std::string sourceUrl;    // the page the text is from
    std::string license;      // "CC BY-SA 4.0" for Wikipedia text, "" otherwise
    std::string mbid;
    std::string photoUrl;     // "" = none
    std::string photoHash;    // the stored picture (set by the app once it is saved), "" = none
    bool photoDeclined = false;  // the user took the photo away: never put it back
    bool isGroup = false;     // MusicBrainz type Group / Orchestra / Choir: "formed / disbanded" instead of "born / died"
    std::int64_t fetchedAt = 0;
    bool empty() const { return summary.empty() && born.empty() && died.empty() && tags.empty() && photoUrl.empty(); }
};

// "1685-03-31" -> "31 March 1685", "1685-03" -> "March 1685", "1685" -> "1685", anything else -> "".
std::string formatDate(std::string_view iso);
// "https://upload.wikimedia.org/…/thumb/a/ab/X.jpg/320px-X.jpg" -> the same with "640px-"; other URLs unchanged.
std::string biggerThumbnail(std::string_view url, int width);

// ---- Request builders (full URLs) and parsers -------------------------------------------------------------------------

std::string mbSearchUrl(std::string_view name);
std::string mbLookupUrl(std::string_view mbid);
std::string wikidataUrl(std::string_view qid);
std::string wikipediaSummaryUrl(std::string_view title, std::string_view lang = "en");
std::string deezerSearchUrl(std::string_view name);

// Deezer's artist search answer -> the picture URL (500 px) of the artist whose name is exactly `name` (D90 folding; the most
// fans wins when several share it), "" when there is none or Deezer only has its grey placeholder.
std::string chooseDeezerPhoto(std::string_view searchJson, std::string_view name);

// The artist MusicBrainz means by `name`: an entry whose name, sort name ("Bach, Johann Sebastian") or alias matches it (case,
// accents' folding and punctuation as in D90), best score first; or, for a name of two words or more, a clear winner (score >= 95
// and 15 or more ahead of the next). "" = no confident match.
std::string chooseArtist(std::string_view searchJson, std::string_view name);

struct Facts {
    std::string mbid;
    std::string name;
    std::string type;          // "Person", "Group", "Orchestra", "Choir", ...
    std::string born, died;    // ISO dates as MusicBrainz has them
    std::string bornPlace, diedPlace;
    std::vector<std::string> tags;  // the most used first, at most 6
    std::string wikidataId;    // "Q1339" or ""
    std::string wikipediaTitle;  // from an English Wikipedia link, "" if there is none
};
std::optional<Facts> parseLookup(std::string_view json);
// {"entities": {"Q1339": {"sitelinks": {"enwiki": {"title": "Johann Sebastian Bach"}}}}} -> the title, or "".
std::string parseWikidataTitle(std::string_view json, std::string_view qid);

struct Summary {
    std::string title;
    std::string text;
    std::string pageUrl;
    std::string imageUrl;  // "" = none
    int originalWidth = 0;  // width of the full-size picture (0 = unknown): a thumbnail may not be larger
    bool disambiguation = false;
};
std::optional<Summary> parseWikipediaSummary(std::string_view json);

// ---- The chain ------------------------------------------------------------------------------------------------------------

struct Request {
    std::string service;  // "musicbrainz", "wikidata", "wikipedia", "lastfm" or "deezer": the lane to send it on
    std::string url;
    std::int64_t ttlSeconds = 0;  // how long the answer may be cached
};

class Fetch {
public:
    // `name`: as the library spells it. `mbid`: already known (skips the search), "" otherwise. `lastfmKey`: the user's API key,
    // "" = no Last.fm fallback. `lastfmOnly`: skip the other sources. `deezerPhoto`: ask Deezer for a picture when no other
    // source gave one (a failed Deezer request never makes the result incomplete: the text is worth keeping).
    Fetch(std::string name, std::string mbid, std::string lastfmKey, bool lastfmOnly = false, bool deezerPhoto = false);

    // The request to send now; nullopt when the chain is finished.
    std::optional<Request> next() const;
    // The answer to the request from next() (the body of a 2xx answer).
    void accept(std::string_view body);
    // That request failed. `status` 0 = no answer at all, 404 = nothing there, others as HTTP. The chain moves on to the
    // fallback; a temporary failure (no answer, 429, 5xx) makes `complete()` false so the app does not remember "nothing found".
    void fail(int status);

    bool finished() const { return step_ == Step::Done; }
    // False when a temporary failure happened: the result may be incomplete and should be tried again soon.
    bool complete() const { return !temporary_; }
    const Info& result() const { return info_; }

private:
    enum class Step { Search, Lookup, Wikidata, Summary, LastFm, Deezer, Done };
    void toLastFmOrDone();
    void toPhotoOrDone();
    void finishWithWikipediaText(const Summary& s);

    std::string name_;
    std::string lastfmKey_;
    Step step_ = Step::Search;
    Info info_;
    Facts facts_;
    bool haveFacts_ = false;
    bool temporary_ = false;
    bool lastfmOnly_ = false;
    bool deezerPhoto_ = false;
    std::string wikipediaTitle_;
    std::string wikidataId_;
};

// ---- Storing ------------------------------------------------------------------------------------------------------------------

std::optional<Info> load(Database& db, std::int64_t artistId);
// Keeps `photo_declined` and, unless `info.photoHash` is set, the stored picture's hash. `now` becomes fetched_at.
void save(Database& db, std::int64_t artistId, const Info& info, std::int64_t now);
// Remembers that the user removed the photo, so a refresh does not bring it back.
void declinePhoto(Database& db, std::int64_t artistId);
void forgetPhotoDecision(Database& db, std::int64_t artistId);
// True when there is no stored answer, or it is older than kRefreshSeconds (kRetrySeconds when it found nothing).
bool needsRefresh(const std::optional<Info>& stored, std::int64_t now);
// Forgets everything fetched (Settings: "Forget online info").
void clearAll(Database& db);

}  // namespace mp::core::library::artistinfo
