// Fallback for platforms without a media session yet (D22): media keys and the OS overlay are simply not offered.
#include "platform/media_session.hpp"

#include <QDir>
#include <QStandardPaths>

namespace mp::app::platform {

namespace {

class NoMediaSession final : public MediaSession {
public:
    bool available() const override { return false; }
    void setMetadata(const Metadata&) override {}
    void clearMetadata() override {}
    void setState(State) override {}
    void setPosition(qint64, qint64) override {}
    void setCanGoNext(bool) override {}
    void setCanGoPrevious(bool) override {}
};

}  // namespace

std::unique_ptr<MediaSession> MediaSession::create(QWindow*) { return std::make_unique<NoMediaSession>(); }

void setAppIdentity() {}

bool isProcessRunning(const QString&) { return false; }

QString discordIpcName(int n) {
    // Linux / macOS: $XDG_RUNTIME_DIR (or the temp folder) holds discord-ipc-N.
    QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty()) dir = QDir::tempPath();
    return QDir(dir).filePath(QStringLiteral("discord-ipc-%1").arg(n));
}

}  // namespace mp::app::platform
