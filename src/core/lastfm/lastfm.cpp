#include "core/lastfm/lastfm.hpp"

#include <algorithm>

#include <nlohmann/json.hpp>

#include "core/lastfm/md5.hpp"

namespace mp::core::lastfm {

namespace {

using nlohmann::json;

std::optional<json> parseObject(std::string_view text) {
    json j = json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) {
        return std::nullopt;
    }
    return j;
}

// Last.fm sends numbers as numbers or as strings, depending on the method.
int intOf(const json& v) {
    if (v.is_number()) {
        return v.get<int>();
    }
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        try {
            return std::stoi(s);
        } catch (...) {
            return 0;
        }
    }
    return 0;
}

std::string textOf(const json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

}  // namespace

std::string urlEncode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() + 8);
    for (const char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            out += ch;
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

std::string signature(const Params& params, std::string_view secret) {
    std::vector<const std::pair<std::string, std::string>*> sorted;
    for (const auto& p : params) {
        if (p.first != "format" && p.first != "callback") {
            sorted.push_back(&p);
        }
    }
    std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
    std::string joined;
    for (const auto* p : sorted) {
        joined += p->first;
        joined += p->second;
    }
    joined += secret;
    return md5Hex(joined);
}

std::string signedBody(Params params, std::string_view secret) {
    const std::string sig = signature(params, secret);
    params.emplace_back("api_sig", sig);
    params.emplace_back("format", "json");
    std::string body;
    for (const auto& p : params) {
        if (!body.empty()) {
            body += '&';
        }
        body += urlEncode(p.first) + '=' + urlEncode(p.second);
    }
    return body;
}

std::string authUrl(std::string_view apiKey, std::string_view token) {
    return "https://www.last.fm/api/auth/?api_key=" + urlEncode(apiKey) + "&token=" + urlEncode(token);
}

Params getTokenParams(std::string_view apiKey) {
    return {{"method", "auth.getToken"}, {"api_key", std::string(apiKey)}};
}

Params getSessionParams(std::string_view apiKey, std::string_view token) {
    return {{"method", "auth.getSession"}, {"api_key", std::string(apiKey)}, {"token", std::string(token)}};
}

namespace {

void addScrobble(Params& p, const Scrobble& s, const std::string& suffix) {
    p.emplace_back("artist" + suffix, s.artist);
    p.emplace_back("track" + suffix, s.track);
    if (!s.album.empty()) {
        p.emplace_back("album" + suffix, s.album);
    }
    if (!s.albumArtist.empty() && s.albumArtist != s.artist) {
        p.emplace_back("albumArtist" + suffix, s.albumArtist);
    }
    if (s.trackNumber > 0) {
        p.emplace_back("trackNumber" + suffix, std::to_string(s.trackNumber));
    }
    if (s.durationS > 0) {
        p.emplace_back("duration" + suffix, std::to_string(s.durationS));
    }
}

}  // namespace

Params nowPlayingParams(std::string_view apiKey, std::string_view sessionKey, const Scrobble& s) {
    Params p = {{"method", "track.updateNowPlaying"}, {"api_key", std::string(apiKey)}, {"sk", std::string(sessionKey)}};
    addScrobble(p, s, "");
    return p;
}

Params scrobbleParams(std::string_view apiKey, std::string_view sessionKey, const std::vector<Scrobble>& batch) {
    Params p = {{"method", "track.scrobble"}, {"api_key", std::string(apiKey)}, {"sk", std::string(sessionKey)}};
    const std::size_t n = std::min<std::size_t>(batch.size(), kMaxBatch);
    for (std::size_t i = 0; i < n; ++i) {
        const std::string suffix = "[" + std::to_string(i) + "]";
        addScrobble(p, batch[i], suffix);
        p.emplace_back("timestamp" + suffix, std::to_string(batch[i].startedAt));
    }
    return p;
}

ApiError parseError(std::string_view text) {
    ApiError e;
    const auto j = parseObject(text);
    if (!j || !j->contains("error")) {
        return e;
    }
    e.code = intOf((*j)["error"]);
    e.message = textOf(*j, "message");
    switch (e.code) {
        case 4:   // invalid authentication token / authentication failed
        case 9:   // invalid session key
        case 14:  // token not authorized
        case 15:  // token expired
        case 26:  // suspended API key
        case 10:  // invalid API key
            e.failure = Failure::Auth;
            break;
        case 2:   // invalid service
        case 3:   // invalid method
        case 5:   // invalid format
        case 6:   // invalid parameters
        case 7:   // invalid resource
        case 13:  // invalid method signature (a wrong API secret ends up here)
            e.failure = Failure::Permanent;
            break;
        default:  // 8 operation failed, 11 offline, 16 temporarily unavailable, 29 rate limit, anything unknown
            e.failure = Failure::Retry;
            break;
    }
    if (e.code == 13) {
        e.failure = Failure::Auth;  // "Invalid method signature": the API secret is wrong, which only the user can fix
    }
    return e;
}

Failure failureForStatus(int status) {
    if (status >= 200 && status < 300) {
        return Failure::None;
    }
    if (status == 0 || status == 429 || status >= 500) {
        return Failure::Retry;
    }
    if (status == 401 || status == 403) {
        return Failure::Auth;
    }
    return Failure::Permanent;
}

std::optional<Token> parseToken(std::string_view text) {
    const auto j = parseObject(text);
    if (!j) {
        return std::nullopt;
    }
    const std::string t = textOf(*j, "token");
    if (t.empty()) {
        return std::nullopt;
    }
    return Token{t};
}

std::optional<Session> parseSession(std::string_view text) {
    const auto j = parseObject(text);
    if (!j || !j->contains("session") || !(*j)["session"].is_object()) {
        return std::nullopt;
    }
    const json& s = (*j)["session"];
    Session out{textOf(s, "name"), textOf(s, "key")};
    if (out.key.empty()) {
        return std::nullopt;
    }
    return out;
}

std::optional<ScrobbleResult> parseScrobbleResult(std::string_view text) {
    const auto j = parseObject(text);
    if (!j || !j->contains("scrobbles") || !(*j)["scrobbles"].is_object()) {
        return std::nullopt;
    }
    const json& s = (*j)["scrobbles"];
    const auto attr = s.find("@attr");
    if (attr == s.end() || !attr->is_object()) {
        return std::nullopt;
    }
    ScrobbleResult r;
    r.accepted = attr->contains("accepted") ? intOf((*attr)["accepted"]) : 0;
    r.ignored = attr->contains("ignored") ? intOf((*attr)["ignored"]) : 0;
    return r;
}

bool shouldScrobble(std::int64_t durationMs, std::int64_t heardMs) {
    if (durationMs <= 30'000) {
        return false;
    }
    return heardMs >= std::min<std::int64_t>(durationMs / 2, 240'000);
}

}  // namespace mp::core::lastfm
