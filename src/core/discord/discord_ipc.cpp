#include "core/discord/discord_ipc.hpp"

#include <algorithm>
#include <cctype>

#include <nlohmann/json.hpp>

namespace mp::core::discord {

using nlohmann::json;

namespace {

void putU32(std::string& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
    }
}

std::uint32_t getU32(const std::string& in, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        v |= static_cast<std::uint32_t>(static_cast<unsigned char>(in[at + static_cast<std::size_t>(i)])) << (8 * i);
    }
    return v;
}

// Code points in a UTF-8 string (invalid bytes count as one each).
std::size_t codePoints(std::string_view s) {
    std::size_t n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

std::string text(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

}  // namespace

std::string encodeFrame(Op op, std::string_view payload) {
    std::string out;
    out.reserve(8 + payload.size());
    putU32(out, static_cast<std::uint32_t>(op));
    putU32(out, static_cast<std::uint32_t>(payload.size()));
    out.append(payload);
    return out;
}

void FrameReader::feed(const char* data, std::size_t size) {
    if (data != nullptr && size > 0) {
        buffer_.append(data, size);
    }
}

std::optional<Frame> FrameReader::next() {
    if (broken_ || buffer_.size() < 8) {
        return std::nullopt;
    }
    const std::uint32_t op = getU32(buffer_, 0);
    const std::uint32_t len = getU32(buffer_, 4);
    if (op > static_cast<std::uint32_t>(Op::Pong) || len > kMaxFrame) {
        broken_ = true;
        return std::nullopt;
    }
    if (buffer_.size() < 8 + static_cast<std::size_t>(len)) {
        return std::nullopt;
    }
    Frame f{static_cast<Op>(op), buffer_.substr(8, len)};
    buffer_.erase(0, 8 + static_cast<std::size_t>(len));
    return f;
}

bool validClientId(std::string_view id) {
    return id.size() >= 17 && id.size() <= 20 &&
           std::all_of(id.begin(), id.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::string handshakeJson(std::string_view clientId) {
    return json{{"v", 1}, {"client_id", std::string(clientId)}}.dump();
}

std::string fitText(std::string_view in, std::size_t maxChars) {
    std::string s(in);
    // Trim plain spaces at both ends (Discord would, and then the length check fails).
    while (!s.empty() && s.back() == ' ') s.pop_back();
    std::size_t lead = 0;
    while (lead < s.size() && s[lead] == ' ') ++lead;
    s.erase(0, lead);
    if (codePoints(s) > maxChars) {
        std::string cut;
        std::size_t n = 0;
        for (std::size_t i = 0; i < s.size(); ++i) {
            const auto c = static_cast<unsigned char>(s[i]);
            if ((c & 0xC0) != 0x80) {
                if (n == maxChars - 1) break;
                ++n;
            }
            cut.push_back(s[i]);
        }
        while (!cut.empty() && cut.back() == ' ') cut.pop_back();
        s = cut + "\xE2\x80\xA6";  // …
    }
    while (codePoints(s) < 2) {
        s += "\xE2\xA0\x80";  // U+2800 BRAILLE PATTERN BLANK
    }
    return s;
}

std::string setActivityJson(std::int64_t pid, const std::optional<NowPlaying>& activity, std::string_view nonce) {
    json args{{"pid", pid}};
    if (activity) {
        json a;
        a["type"] = 2;  // "Listening to"
        a["details"] = fitText(activity->title.empty() ? std::string("Unknown title") : activity->title);
        if (!activity->artist.empty()) {
            a["state"] = fitText("by " + activity->artist);
        }
        json ts{{"start", activity->startMs}};
        if (activity->endMs > activity->startMs) {
            ts["end"] = activity->endMs;
        }
        a["timestamps"] = ts;
        json assets;
        const std::string& image = activity->imageUrl.empty() ? activity->imageKey : activity->imageUrl;
        if (!image.empty()) {
            assets["large_image"] = image;
        }
        if (!activity->album.empty()) {
            assets["large_text"] = fitText(activity->album);
        }
        if (!assets.empty()) {
            a["assets"] = assets;
        }
        args["activity"] = a;
    } else {
        args["activity"] = nullptr;
    }
    return json{{"cmd", "SET_ACTIVITY"}, {"args", args}, {"nonce", std::string(nonce)}}.dump();
}

Reply parseReply(const Frame& frame) {
    Reply r;
    json j = json::parse(frame.json, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return r;
    }
    if (frame.op == Op::Close) {
        r.kind = Reply::Kind::Closed;
        if (auto it = j.find("code"); it != j.end() && it->is_number_integer()) r.code = it->get<int>();
        r.message = text(j, "message");
        return r;
    }
    r.nonce = text(j, "nonce");
    const std::string evt = text(j, "evt");
    const std::string cmd = text(j, "cmd");
    const json data = j.contains("data") && j["data"].is_object() ? j["data"] : json::object();
    if (evt == "ERROR") {
        r.kind = Reply::Kind::Error;
        if (auto it = data.find("code"); it != data.end() && it->is_number_integer()) r.code = it->get<int>();
        r.message = text(data, "message");
    } else if (cmd == "DISPATCH" && evt == "READY") {
        r.kind = Reply::Kind::Ready;
        if (auto it = data.find("user"); it != data.end() && it->is_object()) {
            r.user = text(*it, "global_name");
            if (r.user.empty()) r.user = text(*it, "username");
        }
    } else if (cmd == "SET_ACTIVITY") {
        r.kind = Reply::Kind::Ack;
    }
    return r;
}

}  // namespace mp::core::discord
