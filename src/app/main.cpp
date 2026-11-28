#include <QFontDatabase>
#include <QApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QDir>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimer>
#include <QVariantMap>
#include <QDebug>

#include "appearance_controller.hpp"
#include "art_provider.hpp"
#include "core/text.hpp"
#include "platform/media_session.hpp"
#include "platform/window_style.hpp"
#include "lastfm_controller.hpp"
#include "library_controller.hpp"
#include "player.hpp"
#include "system_controller.hpp"
#include "waveform_controller.hpp"

int main(int argc, char* argv[]) {
    // M10 (D101): the fixed identity Windows shows for the media session; must come before any window exists.
    mp::app::platform::setAppIdentity();
    // QApplication (not QGuiApplication) since M10: the tray icon and its menu are Qt Widgets (D102).
    QApplication app(argc, argv);
    QApplication::setApplicationName("Music-Playeah");
    QApplication::setOrganizationName("Music-Playeah");
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));

    // Bundled Inter (OFL). Registered before QML loads so Theme.fontFamily resolves.
    for (const char* file : {"Inter-Regular", "Inter-Medium", "Inter-SemiBold", "Inter-Bold"}) {
        const int id = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/%1.ttf").arg(QLatin1StringView(file)));
        if (id < 0) {
            qWarning() << "Could not load font" << file;
        }
    }

    QQmlApplicationEngine engine;
    // Album covers: image://art/<hash>/<size> (milestone 3b). Same database file as LibraryController uses.
    mp::app::ArtProvider* art = nullptr;  // owned by the engine
    {
        const QString dbFile = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                                   .filePath(QStringLiteral("library.db"));
        art = new mp::app::ArtProvider(mp::core::pathFromUtf8(dbFile.toUtf8().toStdString()),
                                       mp::app::ArtProvider::defaultCacheFolder());
        engine.addImageProvider(QStringLiteral("art"), art);
    }
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
        []() { QCoreApplication::exit(-1); }, Qt::QueuedConnection);
    engine.loadFromModule("MusicPlayeah", "Main");

    if (engine.rootObjects().isEmpty()) {
        return -1;
    }
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    if (window) {
        mp::app::platform::applyDarkTitleBar(window);
    }

    // Thumbnails in the background (milestone 4a): a few seconds after start (the window and its first covers
    // come first), and again whenever a scan or a folder change bumps the library's revision. Covers that already
    // have their files are skipped, so after the first run this costs one file check per album.
    if (auto* library = engine.singletonInstance<mp::app::LibraryController*>("MusicPlayeah", "Library")) {
        auto warm = [art, library] { art->prewarm(library->artHashes()); };
        QTimer::singleShot(3000, library, warm);
        QObject::connect(library, &mp::app::LibraryController::revisionChanged, library, warm);
    }

    // Play history (milestone 6, D63): the player decides what counts as a play, the library stores it.
    {
        auto* library = engine.singletonInstance<mp::app::LibraryController*>("MusicPlayeah", "Library");
        auto* player = engine.singletonInstance<mp::app::Player*>("MusicPlayeah", "Player");
        if (library && player) {
            QObject::connect(player, &mp::app::Player::playFinished, library, &mp::app::LibraryController::logPlay);
        }
    }

    // Last.fm (milestone 8a): "now playing" when a track becomes audible, a scrobble when a play counts (D86).
    {
        auto* lastfm = engine.singletonInstance<mp::app::LastfmController*>("MusicPlayeah", "Lastfm");
        auto* player = engine.singletonInstance<mp::app::Player*>("MusicPlayeah", "Player");
        if (lastfm && player) {
            QObject::connect(player, &mp::app::Player::trackAudible, lastfm, &mp::app::LastfmController::trackStarted);
            QObject::connect(player, &mp::app::Player::playFinished, lastfm, &mp::app::LastfmController::playFinished);
        }
        // History import (milestone 8b, D69): what was read back from Last.fm refreshes the stats; a changed library
        // lets listening kept as "not in your library" be matched again.
        auto* library = engine.singletonInstance<mp::app::LibraryController*>("MusicPlayeah", "Library");
        if (lastfm && library) {
            QObject::connect(lastfm, &mp::app::LastfmController::historyImported, library,
                             &mp::app::LibraryController::lastfmHistoryChanged);
            QObject::connect(library, &mp::app::LibraryController::revisionChanged, lastfm, &mp::app::LastfmController::libraryChanged);
        }
    }

    // Autoplay / "Continue with similar music" (milestone 9, D20, D92): the player asks when the last track of the queue is
    // audible, the library answers with a few tracks that sound like the recent ones, the player adds them.
    {
        auto* library = engine.singletonInstance<mp::app::LibraryController*>("MusicPlayeah", "Library");
        auto* player = engine.singletonInstance<mp::app::Player*>("MusicPlayeah", "Player");
        if (library && player) {
            QObject::connect(player, &mp::app::Player::autoplayWanted, library, &mp::app::LibraryController::requestAutoplay);
            QObject::connect(library, &mp::app::LibraryController::autoplayReady, player, &mp::app::Player::addAutoplay);
        }
        // Loved tracks (M9, D95): a like on a track reaches Last.fm when that option is on; loved tracks read back become likes.
        auto* lastfm = engine.singletonInstance<mp::app::LastfmController*>("MusicPlayeah", "Lastfm");
        if (library && lastfm) {
            QObject::connect(library, &mp::app::LibraryController::trackLiked, lastfm, &mp::app::LastfmController::trackLikeChanged);
            QObject::connect(lastfm, &mp::app::LastfmController::lovedImported, library, &mp::app::LibraryController::reloadLikesFromDisk);
        }
    }

    // System and appearance (milestone 10): media keys / Windows overlay, tray, Discord (System); the accent from the cover
    // and the waveform of the playing track follow the player.
    {
        const auto dbFile = mp::core::pathFromUtf8(
            QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("library.db")).toUtf8().toStdString());
        auto* player = engine.singletonInstance<mp::app::Player*>("MusicPlayeah", "Player");
        auto* system = engine.singletonInstance<mp::app::SystemController*>("MusicPlayeah", "System");
        auto* appearance = engine.singletonInstance<mp::app::AppearanceController*>("MusicPlayeah", "Appearance");
        auto* waveforms = engine.singletonInstance<mp::app::WaveformController*>("MusicPlayeah", "Waveforms");
        if (system && player && window) {
            system->attach(window, player, dbFile);
        }
        if (waveforms && appearance) {
            waveforms->setDatabase(dbFile);
            auto enable = [waveforms, appearance] { waveforms->setEnabled(appearance->progressStyle() == QLatin1String("waveform")); };
            enable();
            QObject::connect(appearance, &mp::app::AppearanceController::progressStyleChanged, waveforms, enable);
        }
        if (player && (appearance || waveforms)) {
            auto follow = [player, appearance, waveforms] {
                const QVariantMap cur = player->current();
                if (appearance) appearance->setCoverHash(cur.value(QStringLiteral("albumArtHash")).toString());
                if (waveforms) waveforms->setTrack(cur.value(QStringLiteral("id")).toLongLong(), cur.value(QStringLiteral("path")).toString());
            };
            follow();
            QObject::connect(player, &mp::app::Player::currentChanged, player, follow);
        }
    }

    // Milestone 2 test aid: `music_playeah.exe "D:\Music\Some Album"` opens and plays that folder
    // (or a file, starting there). Handy as the debug command-line argument in VS / VS Code.
    const QStringList args = QCoreApplication::arguments();
    if (args.size() > 1) {
        if (auto* player = engine.singletonInstance<mp::app::Player*>("MusicPlayeah", "Player")) {
            player->openPath(args.at(1));
        }
    }

    return app.exec();
}
