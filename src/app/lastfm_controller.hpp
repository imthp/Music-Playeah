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

public slots:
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

private:
    struct Reply {
        bool ok = false;  // HTTP 2xx and no "error" member
        int status = 0;
        QByteArray body;
        QString networkError;
        core::lastfm::ApiError api;
    };
    using Callback = std::function<void(const Reply&)>;

    void post(const core::lastfm::Params& params, Callback done);
    bool open();  // the database connection and queue; false (with errorText set) if unavailable
    void setError(const QString& text);
    void setBusy(bool busy);
    void refreshQueued();
    void flush();
    void scheduleRetry();
    void authRejected(const QString& message);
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
};

}  // namespace mp::app
