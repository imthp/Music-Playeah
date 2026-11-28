#include "system_controller.hpp"

#include <QAction>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QIcon>
#include <QMenu>
#include <QQuickWindow>
#include <QSettings>
#include <QSystemTrayIcon>
#include <QVariantMap>

#include <cstdlib>

#include "art_provider.hpp"
#include "core/library/album_links.hpp"
#include "core/library/database.hpp"
#include "discord_presence.hpp"
#include "platform/media_session.hpp"
#include "player.hpp"

namespace mp::app {

namespace {
constexpr auto kTrayIcon = "system/trayIcon";
constexpr auto kCloseToTray = "system/closeToTray";
constexpr auto kDiscordEnabled = "system/discordEnabled";
constexpr auto kDiscordAppId = "system/discordAppId";
constexpr qint64 kTimelineEveryMs = 5000;
constexpr qint64 kSeekJumpMs = 2000;

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }
}  // namespace

SystemController::SystemController(QObject* parent) : QObject(parent) {
    QSettings s;
    trayIcon_ = s.value(kTrayIcon, true).toBool();
    closeToTray_ = s.value(kCloseToTray, false).toBool();
    discordEnabled_ = s.value(kDiscordEnabled, false).toBool();
    discordAppId_ = s.value(kDiscordAppId).toString();

    discord_ = new DiscordPresence(this);
    connect(discord_, &DiscordPresence::stateChanged, this, &SystemController::discordChanged);

    coverRetry_.setSingleShot(true);
    coverRetry_.setInterval(2000);
    connect(&coverRetry_, &QTimer::timeout, this, &SystemController::trackChanged);
}

SystemController::~SystemController() {
    if (session_) {
        session_->clearMetadata();
    }
    delete trayMenu_;
}

void SystemController::attach(QQuickWindow* window, Player* player, const std::filesystem::path& databaseFile) {
    window_ = window;
    player_ = player;
    dbFile_ = databaseFile;

    session_ = platform::MediaSession::create(window);
    if (session_) {
        session_->onCommand = [this](platform::MediaSession::Command cmd) {
            if (!player_) return;
            using C = platform::MediaSession::Command;
            switch (cmd) {
                case C::Play: if (!player_->playing()) player_->playPause(); break;
                case C::Pause: if (player_->playing()) player_->playPause(); break;
                case C::Toggle: player_->playPause(); break;
                case C::Next: player_->next(); break;
                case C::Previous: player_->previous(); break;
                case C::Stop: player_->stop(); break;
            }
        };
        session_->onSeek = [this](qint64 ms) {
            if (player_) player_->seek(ms);
        };
    }
    if (player_) {
        connect(player_, &Player::currentChanged, this, &SystemController::trackChanged);
        connect(player_, &Player::stateChanged, this, &SystemController::stateChanged);
        connect(player_, &Player::positionChanged, this, &SystemController::positionTick);
    }
    applyTray();
    discord_->setClientId(discordAppId_);
    discord_->setEnabled(discordEnabled_);
    trackChanged();
    stateChanged();
    emit attachedChanged();
}

bool SystemController::mediaSessionAvailable() const { return session_ && session_->available(); }

bool SystemController::trayAvailable() const { return QSystemTrayIcon::isSystemTrayAvailable(); }

bool SystemController::hideOnClose() const { return closeToTray_ && trayIcon_ && tray_ != nullptr && tray_->isVisible(); }

void SystemController::setTrayIcon(bool on) {
    if (on == trayIcon_) return;
    trayIcon_ = on;
    QSettings().setValue(kTrayIcon, on);
    applyTray();
    emit settingsChanged();
}

void SystemController::setCloseToTray(bool on) {
    if (on == closeToTray_) return;
    closeToTray_ = on;
    QSettings().setValue(kCloseToTray, on);
    emit settingsChanged();
}

void SystemController::setDiscordEnabled(bool on) {
    if (on == discordEnabled_) return;
    discordEnabled_ = on;
    QSettings().setValue(kDiscordEnabled, on);
    discord_->setEnabled(on);
    if (on) updateDiscord();
    emit settingsChanged();
}

void SystemController::setDiscordAppId(const QString& id) {
    const QString trimmed = id.trimmed();
    if (trimmed == discordAppId_) return;
    discordAppId_ = trimmed;
    QSettings().setValue(kDiscordAppId, trimmed);
    discord_->setClientId(trimmed);
    updateDiscord();
    emit settingsChanged();
}

QString SystemController::discordState() const { return discord_->stateName(); }
QString SystemController::discordUser() const { return discord_->user(); }

void SystemController::showWindow() {
    if (!window_) return;
    if (window_->visibility() == QWindow::Minimized || !window_->isVisible()) {
        window_->showNormal();
    }
    window_->raise();
    window_->requestActivate();
}

void SystemController::quit() { QCoreApplication::quit(); }

void SystemController::applyTray() {
    const bool want = trayIcon_ && trayAvailable();
    if (!want) {
        if (tray_) tray_->hide();
        emit settingsChanged();  // hideOnClose changed
        return;
    }
    if (!tray_) {
        tray_ = new QSystemTrayIcon(QIcon(QStringLiteral(":/icons/app.png")), this);
        trayMenu_ = new QMenu();
        nowAction_ = trayMenu_->addAction(QString());
        nowAction_->setEnabled(false);
        trayMenu_->addSeparator();
        playAction_ = trayMenu_->addAction(tr("Play"), this, [this] { if (player_) player_->playPause(); });
        nextAction_ = trayMenu_->addAction(tr("Next"), this, [this] { if (player_) player_->next(); });
        prevAction_ = trayMenu_->addAction(tr("Previous"), this, [this] { if (player_) player_->previous(); });
        trayMenu_->addSeparator();
        trayMenu_->addAction(tr("Show Music-Playeah"), this, &SystemController::showWindow);
        trayMenu_->addAction(tr("Quit"), this, &SystemController::quit);
        tray_->setContextMenu(trayMenu_);
        connect(tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
            if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
                showWindow();
            } else if (reason == QSystemTrayIcon::MiddleClick && player_) {
                player_->playPause();
            }
        });
    }
    updateTray();
    tray_->show();
    emit settingsChanged();
}

void SystemController::updateTray() {
    if (!tray_ || !player_) return;
    const QVariantMap cur = player_->current();
    const QString title = player_->title();
    const QString artist = cur.value(QStringLiteral("artist")).toString();
    const QString line = title.isEmpty() ? tr("Nothing playing") : artist.isEmpty() ? title : title + QStringLiteral(" — ") + artist;
    nowAction_->setText(line.size() > 60 ? line.left(59) + QChar(0x2026) : line);
    playAction_->setText(player_->playing() ? tr("Pause") : tr("Play"));
    playAction_->setEnabled(!title.isEmpty());
    nextAction_->setEnabled(!title.isEmpty());
    prevAction_->setEnabled(!title.isEmpty());
    // The tooltip is limited to 127 characters on Windows.
    const QString tip = title.isEmpty() ? QStringLiteral("Music-Playeah") : line;
    tray_->setToolTip(tip.size() > 120 ? tip.left(119) + QChar(0x2026) : tip);
}

QString SystemController::coverFile(const QString& hash) const {
    if (hash.isEmpty()) return {};
    const QDir cache(ArtProvider::defaultCacheFolder());
    for (const int size : {600, 256}) {
        const QString f = cache.filePath(QStringLiteral("%1_%2.jpg").arg(hash).arg(size));
        if (QFile::exists(f)) return f;
    }
    return {};
}

QString SystemController::releaseCoverUrl(qlonglong albumId) {
    if (albumId <= 0 || dbFile_.empty()) return {};
    try {
        if (!db_) db_ = std::make_unique<core::library::Database>(dbFile_);
        return QString::fromStdString(core::library::coverArtArchiveUrl(core::library::releaseMbidForAlbum(*db_, albumId)));
    } catch (const std::exception& e) {
        qWarning() << "Cover Art Archive id:" << e.what();
        db_.reset();
        return {};
    }
}

void SystemController::trackChanged() {
    if (!player_) return;
    const QVariantMap cur = player_->current();
    const QString title = player_->title();
    const QString hash = cur.value(QStringLiteral("albumArtHash")).toString();
    const bool retry = sender() == &coverRetry_;
    if (!retry) {
        coverUrl_ = releaseCoverUrl(cur.value(QStringLiteral("albumId")).toLongLong());
    }
    if (session_) {
        if (title.isEmpty()) {
            session_->clearMetadata();
        } else {
            platform::MediaSession::Metadata m;
            m.title = title;
            m.artist = cur.value(QStringLiteral("artist")).toString();
            m.album = cur.value(QStringLiteral("albumTitle")).toString();
            m.albumArtist = cur.value(QStringLiteral("albumArtist")).toString();
            m.coverFile = coverFile(hash);
            m.durationMs = player_->durationMs();
            if (!retry || !m.coverFile.isEmpty()) {
                session_->setMetadata(m);
            }
            // The thumbnail is made when the player bar first shows the cover: look once more a little later.
            if (m.coverFile.isEmpty() && !hash.isEmpty() && !retry) {
                coverRetry_.start();
            }
            session_->setPosition(player_->positionMs(), player_->durationMs());
            lastTimelineAt_ = nowMs();
        }
    }
    if (retry) return;
    coverHash_ = hash;
    lastPositionMs_ = player_->positionMs();
    trackStartedAt_ = nowMs() - lastPositionMs_;
    updateTray();
    updateDiscord();
}

void SystemController::stateChanged() {
    if (!player_) return;
    if (session_) {
        using S = platform::MediaSession::State;
        session_->setState(player_->playing() ? S::Playing : player_->paused() ? S::Paused : S::Stopped);
        session_->setPosition(player_->positionMs(), player_->durationMs());
        lastTimelineAt_ = nowMs();
    }
    trackStartedAt_ = nowMs() - player_->positionMs();
    updateTray();
    updateDiscord();
}

void SystemController::positionTick() {
    if (!player_) return;
    const qint64 pos = player_->positionMs();
    const qint64 now = nowMs();
    const bool jumped = std::abs(pos - lastPositionMs_) > kSeekJumpMs;
    lastPositionMs_ = pos;
    if (session_ && (jumped || (player_->playing() && now - lastTimelineAt_ >= kTimelineEveryMs))) {
        session_->setPosition(pos, player_->durationMs());
        lastTimelineAt_ = now;
    }
    if (jumped) {
        trackStartedAt_ = now - pos;
        updateDiscord();
    } else if (discordEnabled_ && player_->playing() && player_->durationMs() != discordDurationMs_) {
        updateDiscord();  // the length is often known only a moment after the track starts
    }
}

void SystemController::updateDiscord() {
    if (!discordEnabled_ || !player_) return;
    if (!player_->playing() || player_->title().isEmpty()) {
        discord_->setActivity(std::nullopt);  // paused = cleared (SPEC §8b)
        discordStart_ = 0;
        discordDurationMs_ = -1;
        return;
    }
    const QVariantMap cur = player_->current();
    core::discord::NowPlaying np;
    np.title = player_->title().toStdString();
    np.artist = cur.value(QStringLiteral("artist")).toString().toStdString();
    np.album = cur.value(QStringLiteral("albumTitle")).toString().toStdString();
    np.imageUrl = coverUrl_.toStdString();
    np.startMs = trackStartedAt_;
    np.endMs = player_->durationMs() > 0 ? trackStartedAt_ + player_->durationMs() : 0;
    discordStart_ = np.startMs;
    discordDurationMs_ = player_->durationMs();
    discord_->setActivity(np);
}

}  // namespace mp::app
