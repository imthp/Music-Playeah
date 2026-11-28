#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <filesystem>
#include <memory>
#include <optional>

class QAction;
class QMenu;
class QQuickWindow;
class QSystemTrayIcon;

namespace mp::core::library {
class Database;
}

namespace mp::app {

class DiscordPresence;
class Player;
namespace platform {
class MediaSession;
}

// Exposed to QML as the singleton `System` (M10, SPEC §2 "System", §8b, D101–D104): the operating system around the
// player. Media keys and the Windows media overlay (platform::MediaSession), the tray icon and its menu, closing to
// the tray, and the optional built-in Discord status. main.cpp calls attach() once the window exists.
class SystemController : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(System)
    QML_SINGLETON

    // Media keys / overlay work on this system (Windows; false on the generic fallback).
    Q_PROPERTY(bool mediaSessionAvailable READ mediaSessionAvailable NOTIFY attachedChanged)
    Q_PROPERTY(bool trayAvailable READ trayAvailable NOTIFY attachedChanged)
    // An icon in the notification area with play / pause / next / previous / show / quit. On by default.
    Q_PROPERTY(bool trayIcon READ trayIcon WRITE setTrayIcon NOTIFY settingsChanged)
    // Closing the window hides it and playback goes on (needs the tray icon). Off by default.
    Q_PROPERTY(bool closeToTray READ closeToTray WRITE setCloseToTray NOTIFY settingsChanged)
    // What Main.qml's onClosing asks: hide instead of quitting.
    Q_PROPERTY(bool hideOnClose READ hideOnClose NOTIFY settingsChanged)
    Q_PROPERTY(bool discordEnabled READ discordEnabled WRITE setDiscordEnabled NOTIFY settingsChanged)
    Q_PROPERTY(QString discordAppId READ discordAppId WRITE setDiscordAppId NOTIFY settingsChanged)
    // off · needsId · connecting · connected · notRunning · rejected · musicPresence (see DiscordPresence)
    Q_PROPERTY(QString discordState READ discordState NOTIFY discordChanged)
    Q_PROPERTY(QString discordUser READ discordUser NOTIFY discordChanged)

public:
    explicit SystemController(QObject* parent = nullptr);
    ~SystemController() override;

    // Once, from main.cpp, after the window is created. `databaseFile` is read for the Cover Art Archive release id.
    void attach(QQuickWindow* window, Player* player, const std::filesystem::path& databaseFile);

    bool mediaSessionAvailable() const;
    bool trayAvailable() const;
    bool trayIcon() const { return trayIcon_; }
    void setTrayIcon(bool on);
    bool closeToTray() const { return closeToTray_; }
    void setCloseToTray(bool on);
    bool hideOnClose() const;
    bool discordEnabled() const { return discordEnabled_; }
    void setDiscordEnabled(bool on);
    QString discordAppId() const { return discordAppId_; }
    void setDiscordAppId(const QString& id);
    QString discordState() const;
    QString discordUser() const;

    Q_INVOKABLE void showWindow();
    Q_INVOKABLE void quit();

signals:
    void attachedChanged();
    void settingsChanged();
    void discordChanged();

private:
    void trackChanged();
    void stateChanged();
    void positionTick();
    void updateTray();
    void updateDiscord();
    void applyTray();
    QString coverFile(const QString& hash) const;
    QString releaseCoverUrl(qlonglong albumId);

    QPointer<QQuickWindow> window_;
    QPointer<Player> player_;
    std::unique_ptr<platform::MediaSession> session_;
    DiscordPresence* discord_ = nullptr;     // child
    QSystemTrayIcon* tray_ = nullptr;        // child, made when first shown
    QMenu* trayMenu_ = nullptr;              // owned here (QMenu has no QObject parent of ours)
    QAction* nowAction_ = nullptr;
    QAction* playAction_ = nullptr;
    QAction* nextAction_ = nullptr;
    QAction* prevAction_ = nullptr;
    std::filesystem::path dbFile_;
    std::unique_ptr<core::library::Database> db_;  // opened on first use, UI thread only
    QTimer coverRetry_;
    qint64 lastPositionMs_ = 0;   // to tell a seek from playing on
    qint64 lastTimelineAt_ = 0;   // ms since epoch of the last media session timeline update
    qint64 trackStartedAt_ = 0;   // Unix ms when the current position was 0 (Discord timestamps)
    qint64 discordStart_ = 0;     // what Discord was last told
    qint64 discordDurationMs_ = -1;
    QString coverHash_;
    QString coverUrl_;            // Cover Art Archive for the current album, or ""
    bool trayIcon_ = true;
    bool closeToTray_ = false;
    bool discordEnabled_ = false;
    QString discordAppId_;
};

}  // namespace mp::app
