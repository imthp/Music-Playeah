#pragma once

#include <QString>

#include <functional>
#include <memory>

class QWindow;

namespace mp::app::platform {

// The operating system's "now playing" session (D101): on Windows the System Media Transport Controls (media keys,
// the volume / media overlay, the lock screen, and tools that read it such as Music Presence for Discord, SPEC §8b).
// macOS (MPNowPlayingInfoCenter) and Linux (MPRIS) get their own files later; elsewhere `create` returns the generic
// do-nothing session (D22). All calls come from the UI thread; the callbacks are called on the UI thread too.
class MediaSession {
public:
    enum class Command { Play, Pause, Toggle, Next, Previous, Stop };
    enum class State { Stopped, Playing, Paused };

    struct Metadata {
        QString title;
        QString artist;
        QString album;
        QString albumArtist;
        QString coverFile;  // a local JPEG/PNG (the 600 px thumbnail) or empty
        qint64 durationMs = 0;
    };

    virtual ~MediaSession() = default;

    // False for the generic session: Settings says media keys are not available.
    virtual bool available() const = 0;
    virtual void setMetadata(const Metadata& m) = 0;
    virtual void clearMetadata() = 0;
    virtual void setState(State s) = 0;
    // Where playback is. Called on a seek, a track change, pause / play and every few seconds while playing.
    virtual void setPosition(qint64 positionMs, qint64 durationMs) = 0;
    virtual void setCanGoNext(bool can) = 0;
    virtual void setCanGoPrevious(bool can) = 0;

    std::function<void(Command)> onCommand;
    std::function<void(qint64 positionMs)> onSeek;

    // `window` must already have its native handle (call after the QML window exists).
    static std::unique_ptr<MediaSession> create(QWindow* window);
};

// Must run before the first window is created: the fixed identity Windows uses for the media session, the taskbar
// and notifications ("MusicPlayeah", SPEC §8b). No-op elsewhere.
void setAppIdentity();

// Whether a program with this executable name is running (Music Presence, D103). Windows only; false elsewhere.
bool isProcessRunning(const QString& exeName);

// The name QLocalSocket connects to for Discord's local RPC, n = 0..9 (D103): on Windows the pipe name
// ("discord-ipc-N", Qt adds \\.\pipe\); elsewhere the socket file in the runtime folder.
QString discordIpcName(int n);

}  // namespace mp::app::platform
