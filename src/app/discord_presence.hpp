#pragma once

#include <QElapsedTimer>
#include <QLocalSocket>
#include <QObject>
#include <QString>
#include <QTimer>

#include <optional>

#include "core/discord/discord_ipc.hpp"

namespace mp::app {

// The optional built-in Discord status (SPEC §8b.2, D103): "Listening to <title> by <artist>" through Discord's local
// RPC, with the user's own Discord application ID. The protocol is in core/discord; this class owns the socket,
// reconnects, and keeps within Discord's limit (5 updates per 20 s) by sending at most one update every 4 s, always the
// latest. It never uploads anything: the picture is a public Cover Art Archive URL or the application's own asset.
// Paused or stopped clears the status. While Music Presence runs (it shows the same thing from the Windows media
// session) this stays quiet, so there are never two statuses.
class DiscordPresence : public QObject {
    Q_OBJECT
public:
    // off · needsId · connecting · connected · notRunning (no Discord found) · rejected (Discord refused the ID) ·
    // musicPresence (Music Presence runs, we stay quiet)
    enum class State { Off, NeedsId, Connecting, Connected, NotRunning, Rejected, MusicPresence };

    explicit DiscordPresence(QObject* parent = nullptr);
    ~DiscordPresence() override;

    void setEnabled(bool on);
    void setClientId(const QString& id);
    // nullopt = nothing is playing (or paused): clear the status.
    void setActivity(const std::optional<core::discord::NowPlaying>& activity);

    State state() const { return state_; }
    QString stateName() const;
    QString user() const { return user_; }

signals:
    void stateChanged();

private:
    void restart();
    void connectNext();
    void onConnected();
    void onReadyRead();
    void onDisconnected();
    void scheduleSend();
    void send();
    void setState(State s);
    void checkMusicPresence();
    void write(core::discord::Op op, const std::string& json);

    QLocalSocket socket_;
    core::discord::FrameReader reader_;
    QTimer retry_;       // reconnect while enabled and not connected (30 s)
    QTimer sendTimer_;   // the next allowed update
    QTimer presenceCheck_;  // Music Presence, every 60 s
    QElapsedTimer sinceSend_;
    bool enabled_ = false;
    bool ready_ = false;  // READY received
    bool musicPresence_ = false;
    int pipe_ = 0;        // discord-ipc-N being tried
    int nonce_ = 0;
    QString clientId_;
    QString user_;
    State state_ = State::Off;
    std::optional<core::discord::NowPlaying> wanted_;
    bool dirty_ = false;  // wanted_ not sent yet
};

}  // namespace mp::app
