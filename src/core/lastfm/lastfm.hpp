#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mp::core::lastfm {

// ---- Last.fm web API, protocol side (milestone 8a, SPEC §8) -------------------------------------------------------
//
// Qt-free like musicbrainz.*: this builds signed requests and reads the answers; the app (LastfmClient) sends them.
// https://www.last.fm/api  ·  scrobbling: https://www.last.fm/api/scrobbling
//
// NOT TESTED AGAINST THE REAL SERVICE: the code follows the API documentation and answers written by hand.

inline constexpr const char* kEndpoint = "https://ws.audioscrobbler.com/2.0/";
inline constexpr int kMaxBatch = 50;  // scrobbles per track.scrobble request

using Params = std::vector<std::pair<std::string, std::string>>;

// api_sig (https://www.last.fm/api/authspec#_8-signing-calls): the parameters sorted by name, each as name + value
// (UTF-8, unencoded), `format` and `callback` left out, the shared secret appended, MD5 as lowercase hex.
std::string signature(const Params& params, std::string_view secret);
// A POST body: the parameters plus `api_sig` and `format=json`, percent-encoded (application/x-www-form-urlencoded).
std::string signedBody(Params params, std::string_view secret);
// Percent-encoding of one value (everything but A-Z a-z 0-9 - _ . ~).
std::string urlEncode(std::string_view text);

// The page where the user approves the app: https://www.last.fm/api/auth/?api_key=…&token=…
std::string authUrl(std::string_view apiKey, std::string_view token);

// ---- Requests (parameter lists; the caller signs and sends) -------------------------------------------------------

Params getTokenParams(std::string_view apiKey);                                      // auth.getToken
Params getSessionParams(std::string_view apiKey, std::string_view token);            // auth.getSession

struct Scrobble {
    std::string artist;
    std::string track;
    std::string album;        // "" = unknown
    std::string albumArtist;  // "" = same as artist
    int trackNumber = 0;      // 0 = unknown
    std::int64_t startedAt = 0;  // Unix seconds, when the track began
    int durationS = 0;           // 0 = unknown
};

Params nowPlayingParams(std::string_view apiKey, std::string_view sessionKey, const Scrobble& s);  // track.updateNowPlaying
// track.scrobble for up to kMaxBatch tracks (indexed parameters artist[0], track[0], timestamp[0]…). Extra ones are left out.
Params scrobbleParams(std::string_view apiKey, std::string_view sessionKey, const std::vector<Scrobble>& batch);

// ---- Answers --------------------------------------------------------------------------------------------------------

// How a failed request should be handled.
enum class Failure {
    None,       // not an error
    Retry,      // temporary (service down, busy, network): keep the scrobbles and try again later
    Auth,       // the session or key is no good: stop and ask the user to log in again; keep the scrobbles
    Permanent,  // the request itself is wrong (bad parameters): retrying will not help
};

struct ApiError {
    int code = 0;  // 0 = no "error" member
    std::string message;
    Failure failure = Failure::None;
};

// {"error": 9, "message": "..."} -> its code, message and what to do. Anything that is not JSON, or has no "error",
// gives code 0 / Failure::None. https://www.last.fm/api/errorcodes
ApiError parseError(std::string_view json);
// What to do after an HTTP-level failure: 0 (no answer at all), 429 and 5xx are temporary, 401 / 403 are auth, the rest permanent.
Failure failureForStatus(int status);

struct Token {
    std::string token;
};
std::optional<Token> parseToken(std::string_view json);

struct Session {
    std::string name;  // the Last.fm user name, as Last.fm spells it
    std::string key;   // the session key: it does not expire until the user removes the app on Last.fm
};
std::optional<Session> parseSession(std::string_view json);

// track.scrobble's answer: how many were accepted, how many ignored (too old, filtered artist...). Both count as
// "handled": an ignored scrobble will not be accepted by sending it again. nullopt if the answer is not a scrobbles reply.
struct ScrobbleResult {
    int accepted = 0;
    int ignored = 0;
};
std::optional<ScrobbleResult> parseScrobbleResult(std::string_view json);

// ---- Rules -----------------------------------------------------------------------------------------------------------

// When a play is scrobbled (https://www.last.fm/api/scrobbling#when-is-a-scrobble-a-scrobble): the track is longer
// than 30 seconds, and was heard for half its length or 4 minutes, whichever comes first. durationMs <= 0 (unknown)
// never scrobbles.
bool shouldScrobble(std::int64_t durationMs, std::int64_t heardMs);
// Last.fm ignores scrobbles older than 14 days.
inline constexpr std::int64_t kMaxScrobbleAgeS = 14 * 24 * 3600;

}  // namespace mp::core::lastfm
