#include "discord_presence.hpp"

#include <QCoreApplication>
#include <QDebug>

#include <algorithm>

#include "platform/media_session.hpp"

namespace mp::app {

namespace dc = core::discord;

namespace {
constexpr int kMinGapMs = 4000;     // Discord allows 5 SET_ACTIVITY per 20 s
constexpr int kDebounceMs = 400;    // a burst (next, next, next) sends only the last
constexpr int kRetryMs = 30000;
constexpr int kPipes = 10;
const QString kMusicPresenceExe = QStringLiteral("Music Presence.exe");
}  // namespace

DiscordPresence::DiscordPresence(QObject* parent) : QObject(parent) {
    retry_.setSingleShot(true);
    retry_.setInterval(kRetryMs);
    connect(&retry_, &QTimer::timeout, this, &DiscordPresence::restart);
    sendTimer_.setSingleShot(true);
    connect(&sendTimer_, &QTimer::timeout, this, &DiscordPresence::send);
    presenceCheck_.setInterval(60000);
    connect(&presenceCheck_, &QTimer::timeout, this, &DiscordPresence::checkMusicPresence);

    connect(&socket_, &QLocalSocket::connected, this, &DiscordPresence::onConnected);
    connect(&socket_, &QLocalSocket::readyRead, this, &DiscordPresence::onReadyRead);
    connect(&socket_, &QLocalSocket::disconnected, this, &DiscordPresence::onDisconnected);
    connect(&socket_, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError) {
        if (state_ == State::Connecting && socket_.state() != QLocalSocket::ConnectedState) {
            ++pipe_;  // not this pipe: try the next one (Discord, PTB and Canary take the first free)
            QMetaObject::invokeMethod(this, &DiscordPresence::connectNext, Qt::QueuedConnection);
        }
    });
}

DiscordPresence::~DiscordPresence() {
    if (ready_) {
        write(dc::Op::Frame, dc::setActivityJson(QCoreApplication::applicationPid(), std::nullopt, "bye"));
        socket_.flush();
    }
    socket_.abort();
}

QString DiscordPresence::stateName() const {
    switch (state_) {
        case State::Off: return QStringLiteral("off");
        case State::NeedsId: return QStringLiteral("needsId");
        case State::Connecting: return QStringLiteral("connecting");
        case State::Connected: return QStringLiteral("connected");
        case State::NotRunning: return QStringLiteral("notRunning");
        case State::Rejected: return QStringLiteral("rejected");
        case State::MusicPresence: return QStringLiteral("musicPresence");
    }
    return {};
}

void DiscordPresence::setState(State s) {
    if (s != state_) {
        state_ = s;
        emit stateChanged();
    }
}

void DiscordPresence::setEnabled(bool on) {
    if (on == enabled_) return;
    enabled_ = on;
    restart();
}

void DiscordPresence::setClientId(const QString& id) {
    const QString trimmed = id.trimmed();
    if (trimmed == clientId_) return;
    clientId_ = trimmed;
    if (enabled_) restart();
}

void DiscordPresence::setActivity(const std::optional<dc::NowPlaying>& activity) {
    wanted_ = activity;
    dirty_ = true;
    scheduleSend();
}

void DiscordPresence::restart() {
    retry_.stop();
    sendTimer_.stop();
    if (ready_) {
        // Leave no status behind when switching off or changing the ID.
        write(dc::Op::Frame, dc::setActivityJson(QCoreApplication::applicationPid(), std::nullopt, "clear"));
        socket_.flush();
    }
    ready_ = false;
    socket_.abort();
    reader_.clear();
    user_.clear();
    if (!enabled_) {
        presenceCheck_.stop();
        setState(State::Off);
        return;
    }
    if (!dc::validClientId(clientId_.toStdString())) {
        setState(State::NeedsId);
        return;
    }
    if (!presenceCheck_.isActive()) presenceCheck_.start();
    musicPresence_ = platform::isProcessRunning(kMusicPresenceExe);
    if (musicPresence_) {
        setState(State::MusicPresence);
        return;
    }
    pipe_ = 0;
    setState(State::Connecting);  // also leaves Rejected: the ID may have been fixed
    connectNext();
}

void DiscordPresence::connectNext() {
    if (!enabled_ || state_ == State::Rejected || musicPresence_) return;
    if (pipe_ >= kPipes) {
        setState(State::NotRunning);
        retry_.start();
        return;
    }
    setState(State::Connecting);
    socket_.abort();
    socket_.connectToServer(platform::discordIpcName(pipe_));
}

void DiscordPresence::write(dc::Op op, const std::string& json) {
    const std::string frame = dc::encodeFrame(op, json);
    socket_.write(frame.data(), static_cast<qint64>(frame.size()));
}

void DiscordPresence::onConnected() {
    reader_.clear();
    write(dc::Op::Handshake, dc::handshakeJson(clientId_.toStdString()));
}

void DiscordPresence::onReadyRead() {
    const QByteArray bytes = socket_.readAll();
    reader_.feed(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    while (auto frame = reader_.next()) {
        if (frame->op == dc::Op::Ping) {
            write(dc::Op::Pong, frame->json);
            continue;
        }
        const dc::Reply reply = dc::parseReply(*frame);
        switch (reply.kind) {
            case dc::Reply::Kind::Ready:
                ready_ = true;
                user_ = QString::fromStdString(reply.user);
                setState(State::Connected);
                dirty_ = true;  // whatever is playing now
                scheduleSend();
                emit stateChanged();  // user name
                break;
            case dc::Reply::Kind::Closed:
                qWarning() << "Discord closed the connection:" << reply.code << QString::fromStdString(reply.message);
                ready_ = false;
                socket_.abort();
                if (reply.code == 4000) {  // invalid client id: retrying will not help until it changes
                    setState(State::Rejected);
                } else {
                    setState(State::NotRunning);
                    retry_.start();
                }
                return;
            case dc::Reply::Kind::Error:
                qWarning() << "Discord refused an update:" << reply.code << QString::fromStdString(reply.message);
                break;
            default:
                break;
        }
    }
    if (reader_.broken()) {
        qWarning() << "Discord sent something unreadable; reconnecting later";
        ready_ = false;
        socket_.abort();
        setState(State::NotRunning);
        retry_.start();
    }
}

void DiscordPresence::onDisconnected() {
    const bool wasReady = ready_;
    ready_ = false;
    if (!enabled_ || state_ == State::Rejected || musicPresence_) return;
    if (wasReady || state_ == State::Connected) {
        setState(State::NotRunning);  // Discord quit
        retry_.start();
    }
}

void DiscordPresence::scheduleSend() {
    if (!ready_ || !dirty_) return;
    int wait = kDebounceMs;
    if (sinceSend_.isValid()) {
        wait = std::max<int>(wait, kMinGapMs - static_cast<int>(sinceSend_.elapsed()));
    }
    if (!sendTimer_.isActive() || sendTimer_.remainingTime() > wait) {
        sendTimer_.start(wait);
    }
}

void DiscordPresence::send() {
    if (!ready_ || !dirty_) return;
    write(dc::Op::Frame, dc::setActivityJson(QCoreApplication::applicationPid(), wanted_, std::to_string(++nonce_)));
    dirty_ = false;
    sinceSend_.restart();
}

void DiscordPresence::checkMusicPresence() {
    const bool now = platform::isProcessRunning(kMusicPresenceExe);
    if (now == musicPresence_) return;
    musicPresence_ = now;
    if (now) {
        if (ready_) {
            write(dc::Op::Frame, dc::setActivityJson(QCoreApplication::applicationPid(), std::nullopt, "music-presence"));
            socket_.flush();
        }
        ready_ = false;
        socket_.abort();
        retry_.stop();
        setState(State::MusicPresence);
    } else {
        restart();
    }
}

}  // namespace mp::app
