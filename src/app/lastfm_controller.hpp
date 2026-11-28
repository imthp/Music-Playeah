#pragma once

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <functional>
#include <memory>
#include <optional>

#include "core/lastfm/discovery.hpp"
#include "core/lastfm/history_import.hpp"
#include "core/lastfm/lastfm.hpp"
#include "core/lastfm/scrobble_queue.hpp"
#include "core/library/database.hpp"

class QNetworkReply;

namespace mp::app {

// Last.fm (milestone 8a, SPEC §8, exposed to QML as the singleton `Lastfm`): login, "now playing", scrobbling with an
// offline queue. The protocol (signing, requests, answers, the scrobble rule, the queue) is core/lastfm/*, tested without
// a network; this class only sends the requests and keeps the settings. Everything runs on the UI thread, on its own
// connection to the library database.
//
// Settings (QSettings, like the Discogs token; stored as plain text, see D87): lastfm/apiKey, lastfm/secret,
// lastfm/sessionKey, lastfm/user, lastfm/enabled.
//
// NOT TESTED AGAINST THE REAL SERVICE.
class LastfmController : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(Lastfm)
    QML_SINGLETON

    // "off" (no API key yet) · "ready" (key set, not logged in) · "waiting" (waiting for the user to approve in the
    // browser) · "connected" · "needsLogin" (Last.fm rejected the session: log in again, nothing is lost)
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(bool configured READ configured NOTIFY stateChanged)
    Q_PROPERTY(bool loggedIn READ loggedIn NOTIFY stateChanged)
    Q_PROPERTY(QString userName READ userName NOTIFY stateChanged)
    Q_PROPERTY(bool scrobbling READ scrobbling WRITE setScrobbling NOTIFY stateChanged)
    // Scrobbles waiting to be sent.
    Q_PROPERTY(int queued READ queued NOTIFY queuedChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    // Plain-language lines for the sidebar card and Settings ("Last.fm: name", "3 scrobbles waiting").
    Q_PROPERTY(QString title READ title NOTIFY stateChanged)
    Q_PROPERTY(QString subtitle READ subtitle NOTIFY queuedChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY errorTextChanged)
    Q_PROPERTY(QString lastScrobble READ lastScrobble NOTIFY lastScrobbleChanged)

    // Milestone 8b (D69): reading the account's scrobbles back, so listening elsewhere (Tidal, a phone) shows in the stats.
    // The user whose history is read: the one typed in Settings, else the one logged in. Needs an API key, not a login.
    Q_PROPERTY(QString importUser READ importUser NOTIFY importChanged)
    Q_PROPERTY(bool importing READ importing NOTIFY importChanged)
    // The whole history has been read once: from then on only new scrobbles are asked for, every 30 minutes.
    Q_PROPERTY(bool importComplete READ importComplete NOTIFY importChanged)
    // 0..1 while a full import runs; -1 when unknown.
    Q_PROPERTY(double importProgress READ importProgress NOTIFY importChanged)
    // "Reading page 3 of 12 · 400 scrobbles so far" while running.
    Q_PROPERTY(QString importText READ importText NOTIFY importChanged)
    // "2,345 scrobbles read: 1,900 matched your library, 445 are not in it. Checked 12 minutes ago." (empty before any import)
    Q_PROPERTY(QString importSummary READ importSummary NOTIFY importChanged)
    Q_PROPERTY(QString importError READ importError NOTIFY importChanged)

    // Milestone 9 (D95): liked tracks <-> Last.fm loved tracks. Optional, off by default.
    // On: liking / unliking a library track also loves / unloves it on Last.fm (needs a login).
    Q_PROPERTY(bool syncLoved READ syncLoved WRITE setSyncLoved NOTIFY lovedChanged)
    // Loves / unloves waiting to be sent.
    Q_PROPERTY(int lovedQueued READ lovedQueued NOTIFY lovedChanged)
    Q_PROPERTY(bool lovedBusy READ lovedBusy NOTIFY lovedChanged)
    Q_PROPERTY(QString lovedStatus READ lovedStatus NOTIFY lovedChanged)

public:
    explicit LastfmController(QObject* parent = nullptr);
    ~LastfmController() override;

    QString state() const;
    bool configured() const;
    bool loggedIn() const;
    QString userName() const;
    bool scrobbling() const;
    void setScrobbling(bool on);
    int queued() const { return queued_; }
    bool busy() const { return busy_; }
    QString title() const;
    QString subtitle() const;
    QString errorText() const { return error_; }
    QString lastScrobble() const { return lastScrobble_; }
    QString importUser() const;
    bool importing() const { return importMode_ != ImportMode::None; }
    bool importComplete() const { return importComplete_; }
    double importProgress() const;
    QString importText() const { return importText_; }
    QString importSummary() const { return importSummary_; }
    QString importError() const { return importError_; }
    bool syncLoved() const;
    void setSyncLoved(bool on);
    int lovedQueued() const { return lovedQueued_; }
    bool lovedBusy() const { return lovedImporting_ || lovesFlushing_; }
    QString lovedStatus() const { return lovedStatus_; }

    // The API key and shared secret of the user's own Last.fm API account (last.fm/api/account/create). Keys are
    // letters and digits; anything else is cut. Saving a different key logs out.
    Q_INVOKABLE bool saveCredentials(const QString& apiKey, const QString& secret);
    Q_INVOKABLE void clearCredentials();
    // 1. asks Last.fm for a token and opens its approval page in the browser  2. the user approves  3. finishLogin().
    Q_INVOKABLE void beginLogin();
    Q_INVOKABLE void finishLogin();
    Q_INVOKABLE void cancelLogin();
    // Forgets the session (the queue stays: it is sent after the next login).
    Q_INVOKABLE void logout();
    // Sends what is waiting, now.
    Q_INVOKABLE void flushNow();
    // Throws away what is waiting without sending it.
    Q_INVOKABLE void clearQueue();

    // ---- Milestone 8b
    // Whose history to read when nobody is logged in (a Last.fm user name; spaces trimmed). Forgets nothing already read.
    Q_INVOKABLE void setImportUser(const QString& name);
    // Reads the whole history, newest first, 200 a page. An interrupted import carries on where it stopped; `again` reads
    // everything once more (nothing stored is doubled or lost). Not while one is running.
    Q_INVOKABLE void importHistory(bool again = false);
    Q_INVOKABLE void cancelImport();
    // Asks for scrobbles newer than the newest one read (also runs by itself every 30 minutes once the import is complete).
    Q_INVOKABLE void pullNow();
    // Throws away every play read from Last.fm and the import's progress. Plays the app logged itself stay.
    Q_INVOKABLE void forgetImported();

    // ---- Milestone 9
    // Reads the account's loved tracks (a public list: the API key and a user name are enough) and likes the library tracks that
    // match. Never removes a like.
    Q_INVOKABLE void importLoved();
    // Puts every liked track in the outbox as "loved" and sends them (needs a login).
    Q_INVOKABLE void sendLikes();

public slots:
    // LibraryController::revisionChanged: the library changed, so plays kept as "not in your library" are matched again soon.
    void libraryChanged();
    // LibraryController::trackLiked: with syncLoved on, love / unlove it on Last.fm.
    void trackLikeChanged(qlonglong trackId, bool liked);
    // Player::trackAudible: a library track became the audible one -> "now playing".
    void trackStarted(qlonglong trackId);
    // Player::playFinished (D63): queue it if it counts as a scrobble (shouldScrobble), and send.
    void playFinished(qlonglong trackId, qlonglong startedAt, qlonglong playedMs, bool completed);

signals:
    void stateChanged();
    void queuedChanged();
    void busyChanged();
    void errorTextChanged();
    void lastScrobbleChanged();
    void importChanged();
    // The import stored or moved plays: the stats must be read again (main.cpp: LibraryController::lastfmHistoryChanged).
    void historyImported();
    void lovedChanged();
    // The loved-tracks import liked library tracks: the likes in the database changed (main.cpp: LibraryController::reloadLikesFromDisk).
    void lovedImported();

private:
    enum class ImportMode { None, Full, Pull };

    struct Reply {
        bool ok = false;  // HTTP 2xx and no "error" member
        int status = 0;
        QByteArray body;
        QString networkError;
        core::lastfm::ApiError api;
    };
    using Callback = std::function<void(const Reply&)>;

    void post(const core::lastfm::Params& params, Callback done);
    void get(const QUrl& url, Callback done);
    void watch(QNetworkReply* reply, Callback done);
    bool open();  // the database connection and queue; false (with errorText set) if unavailable
    void setError(const QString& text);
    void setBusy(bool busy);
    void refreshQueued();
    void flush();
    void scheduleRetry();
    void authRejected(const QString& message);
    // ---- history import (8b)
    void startImport(ImportMode mode, bool again);
    void requestImportPage();
    void importPageArrived(const Reply& r);
    void endImport(const QString& error);
    void refreshImportSummary();
    void rematchNow();
    // ---- loved tracks (M9, lastfm_controller_loved.cpp)
    void flushLoves();
    void refreshLovedQueued();
    void requestLovedPage(int page, const QString& user);
    QString apiKey() const;
    QString secret() const;
    QString sessionKey() const;

    QNetworkAccessManager nam_;
    std::unique_ptr<core::library::Database> db_;
    std::unique_ptr<core::lastfm::ScrobbleQueue> queue_;
    QTimer retryTimer_;
    QTimer startupTimer_;
    int queued_ = 0;
    bool busy_ = false;
    bool flushing_ = false;
    bool needsLogin_ = false;
    int failures_ = 0;  // consecutive failed flushes (backoff)
    QString token_;     // login in progress
    QString error_;
    QString lastScrobble_;

    std::unique_ptr<core::lastfm::HistoryImport> import_;
    std::unique_ptr<core::lastfm::TrackMatcher> matcher_;
    QTimer pullTimer_;     // every 30 minutes, once the whole history has been read
    QTimer rematchTimer_;  // a little after the library changed
    ImportMode importMode_ = ImportMode::None;
    bool importCancelled_ = false;
    bool importComplete_ = false;
    bool libraryDirty_ = false;
    core::lastfm::Window importWindow_;
    std::int64_t importStartedAt_ = 0;
    int importPage_ = 1;
    int importPages_ = 1;
    int importRead_ = 0;      // scrobbles read in this run
    int importStored_ = 0;    // of those, new to the database
    int importRetries_ = 0;   // consecutive "try later" answers for the current page
    QString importText_;
    QString importSummary_;
    QString importError_;

    std::unique_ptr<core::lastfm::TrackMatcher> lovedMatcher_;
    int lovedQueued_ = 0;
    bool lovesFlushing_ = false;
    bool lovedImporting_ = false;
    int lovedRead_ = 0;
    int lovedMatchedNow_ = 0;
    int lovedNew_ = 0;
    int lovedUnmatched_ = 0;
    QString lovedStatus_;
};

}  // namespace mp::app
