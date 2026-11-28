#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mp::core::discord {

// Discord's local RPC protocol (SPEC §8b, D103), without the transport: the app connects a QLocalSocket to the pipe
// `discord-ipc-<0..9>` (Windows: \\.\pipe\discord-ipc-N; elsewhere a socket in the runtime folder) and moves bytes; this
// file makes and reads the frames. A frame is: opcode (uint32 little endian), length (uint32 LE), then that many bytes
// of UTF-8 JSON.
enum class Op : std::uint32_t { Handshake = 0, Frame = 1, Close = 2, Ping = 3, Pong = 4 };

std::string encodeFrame(Op op, std::string_view json);

struct Frame {
    Op op = Op::Frame;
    std::string json;
};

// Collects bytes as they arrive and hands out whole frames. A frame larger than kMaxFrame or an unknown opcode makes the
// stream `broken()` (the app then drops the connection).
class FrameReader {
public:
    static constexpr std::uint32_t kMaxFrame = 64 * 1024;
    void feed(const char* data, std::size_t size);
    std::optional<Frame> next();
    bool broken() const noexcept { return broken_; }
    void clear() {
        buffer_.clear();
        broken_ = false;
    }

private:
    std::string buffer_;
    bool broken_ = false;
};

// An application ID from discord.com/developers is a snowflake: 17 to 20 digits.
bool validClientId(std::string_view id);

// {"v":1,"client_id":"..."}: the first frame (Op::Handshake) after connecting.
std::string handshakeJson(std::string_view clientId);

// What the status shows. Times are Unix milliseconds: Discord counts up from `startMs` to `endMs` by itself, so the
// status is sent only when the track, pause state or position (a seek) changes.
struct NowPlaying {
    std::string title;
    std::string artist;
    std::string album;
    std::string imageUrl;  // a public https URL (Cover Art Archive); empty = the application's own asset `imageKey`
    std::string imageKey = "app_icon";
    std::int64_t startMs = 0;
    std::int64_t endMs = 0;  // 0 = unknown length: only "elapsed" is shown
};

// Discord's text fields must be 2..128 characters: shorter ones are padded with a blank Braille cell (U+2800, which
// Discord does not trim), longer ones cut at a code point boundary and ended with "…".
std::string fitText(std::string_view text, std::size_t maxChars = 128);

// SET_ACTIVITY (Op::Frame). `activity` empty = clear the status (paused or stopped, D103). `pid` is this process.
std::string setActivityJson(std::int64_t pid, const std::optional<NowPlaying>& activity, std::string_view nonce);

struct Reply {
    enum class Kind { Ready, Error, Closed, Ack, Other };
    Kind kind = Kind::Other;
    int code = 0;
    std::string message;
    std::string user;  // READY: the Discord user name
    std::string nonce;
};
// Reads a frame Discord sent: READY after the handshake, an ERROR event, the answer to SET_ACTIVITY (Ack), or a
// CLOSE frame (bad client id: code 4000). Malformed JSON is Kind::Other.
Reply parseReply(const Frame& frame);

}  // namespace mp::core::discord
