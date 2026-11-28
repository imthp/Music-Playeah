#include "lastfm_controller.hpp"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <exception>

#include "core/text.hpp"
#include "core/version.hpp"

namespace mp::app {

namespace lf = core::lastfm;

namespace {

constexpr auto kKeyApi = "lastfm/apiKey";
constexpr auto kKeySecret = "lastfm/secret";
constexpr auto kKeySession = "lastfm/sessionKey";
constexpr auto kKeyUser = "lastfm/user";
constexpr auto kKeyEnabled = "lastfm/enabled";

constexpr int kTimeoutMs = 20'000;
constexpr int kMaxAttemptsBeforeDrop = 8;  // an entry Last.fm keeps refusing for a reason other than "try later"

QString userAgent() {
    return QStringLiteral("%1/%2 ( https://github.com/imthp/Music-Playeah )")
        .arg(QString::fromUtf8(core::kAppName.data(), static_cast<qsizetype>(core::kAppName.size())),
             QString::fromUtf8(core::kVersion.data(), static_cast<qsizetype>(core::kVersion.size())));
}

std::string utf8(const QString& s) { return s.toStdString(); }
QString fromUtf8(const std::string& s) { return QString::fromStdString(s); }

QString cleanKey(const QString& text) {
    QString t = text.trimmed();
    t.remove(QRegularExpression(QStringLiteral("[^A-Za-z0-9]")));
    return t;
}

}  // namespace

LastfmController::LastfmController(QObject* parent) : QObject(parent) {
    nam_.setTransferTimeout(kTimeoutMs);
    // `subtitle` depends on the state as well as on the queue: one notify signal serves it.
    connect(this, &LastfmController::stateChanged, this, &LastfmController::queuedChanged);
    retryTimer_.setSingleShot(true);
    connect(&retryTimer_, &QTimer::timeout, this, &LastfmController::flush);
    // What was left from the last run (a crash, no network at quit) goes out a few seconds after start.
    startupTimer_.setSingleShot(true);
    connect(&startupTimer_, &QTimer::timeout, this, [this] {
        refreshQueued();
        flush();
    });
    startupTimer_.start(5000);
    if (open()) {
        refreshQueued();
    }
}

LastfmController::~LastfmController() = default;

// ---- settings ---------------------------------------------------------------------------------------------------------

QString LastfmController::apiKey() const { return QSettings().value(kKeyApi).toString(); }
QString LastfmController::secret() const { return QSettings().value(kKeySecret).toString(); }
QString LastfmController::sessionKey() const { return QSettings().value(kKeySession).toString(); }

bool LastfmController::configured() const { return !apiKey().isEmpty() && !secret().isEmpty(); }
bool LastfmController::loggedIn() const { return configured() && !sessionKey().isEmpty(); }
QString LastfmController::userName() const { return QSettings().value(kKeyUser).toString(); }
bool LastfmController::scrobbling() const { return QSettings().value(kKeyEnabled, true).toBool(); }

void LastfmController::setScrobbling(bool on) {
    QSettings().setValue(kKeyEnabled, on);
    emit stateChanged();
    emit queuedChanged();
    if (on) {
        flush();
    }
}

QString LastfmController::state() const {
    if (!configured()) return QStringLiteral("off");
    if (!token_.isEmpty()) return QStringLiteral("waiting");
    if (!sessionKey().isEmpty()) return needsLogin_ ? QStringLiteral("needsLogin") : QStringLiteral("connected");
    return QStringLiteral("ready");
}

QString LastfmController::title() const {
    const QString s = state();
    if (s == QLatin1String("connected")) return tr("Last.fm: %1").arg(userName().isEmpty() ? tr("connected") : userName());
    if (s == QLatin1String("needsLogin")) return tr("Last.fm needs you to log in again");
    if (s == QLatin1String("waiting")) return tr("Waiting for Last.fm…");
    if (s == QLatin1String("ready")) return tr("Last.fm not connected");
    return tr("Last.fm not set up");
}

QString LastfmController::subtitle() const {
    const QString s = state();
    if (s == QLatin1String("connected")) {
        if (!scrobbling()) return tr("Scrobbling is off");
        if (queued_ > 0) return queued_ == 1 ? tr("1 scrobble waiting") : tr("%1 scrobbles waiting").arg(queued_);
        return tr("Scrobbling");
    }
    if (s == QLatin1String("needsLogin")) return queued_ > 0 ? tr("%1 waiting · open Settings").arg(queued_) : tr("Open Settings");
    if (s == QLatin1String("waiting")) return tr("Approve the app in your browser");
    if (s == QLatin1String("ready")) return tr("Log in to scrobble");
    return tr("Add your API key in Settings");
}

bool LastfmController::saveCredentials(const QString& apiKeyText, const QString& secretText) {
    const QString key = cleanKey(apiKeyText);
    const QString sec = cleanKey(secretText);
    if (key.isEmpty() || sec.isEmpty()) {
        setError(tr("Both the API key and the shared secret are needed (last.fm/api/account/create)."));
        return false;
    }
    QSettings settings;
    if (settings.value(kKeyApi).toString() != key) {
        // A session belongs to the key that made it.
        settings.remove(kKeySession);
        settings.remove(kKeyUser);
    }
    settings.setValue(kKeyApi, key);
    settings.setValue(kKeySecret, sec);
    needsLogin_ = false;
    token_.clear();
    setError({});
    emit stateChanged();
    return true;
}

void LastfmController::clearCredentials() {
    QSettings settings;
    settings.remove(kKeyApi);
    settings.remove(kKeySecret);
    settings.remove(kKeySession);
    settings.remove(kKeyUser);
    needsLogin_ = false;
    token_.clear();
    setError({});
    emit stateChanged();
    emit queuedChanged();
}

// ---- helpers ----------------------------------------------------------------------------------------------------------

bool LastfmController::open() {
    if (queue_) {
        return true;
    }
    try {
        const QString file =
            QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("library.db"));
        db_ = std::make_unique<core::library::Database>(core::pathFromUtf8(file.toUtf8().toStdString()));
        db_->migrate();
        queue_ = std::make_unique<lf::ScrobbleQueue>(*db_);
        return true;
    } catch (const std::exception& e) {
        db_.reset();
        queue_.reset();
        setError(tr("Last.fm could not open the library database: %1").arg(QString::fromUtf8(e.what())));
        return false;
    }
}

void LastfmController::setError(const QString& text) {
    if (error_ == text) return;
    error_ = text;
    emit errorTextChanged();
}

void LastfmController::setBusy(bool busy) {
    if (busy_ == busy) return;
    busy_ = busy;
    emit busyChanged();
}

void LastfmController::refreshQueued() {
    int n = 0;
    if (queue_) {
        try {
            n = static_cast<int>(queue_->size());
        } catch (const std::exception&) {
        }
    }
    queued_ = n;
    emit queuedChanged();
}

void LastfmController::post(const lf::Params& params, Callback done) {
    QNetworkRequest request{QUrl(QString::fromLatin1(lf::kEndpoint))};
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    const QByteArray body = QByteArray::fromStdString(lf::signedBody(params, utf8(secret())));
    QNetworkReply* reply = nam_.post(request, body);
    QPointer<LastfmController> self(this);
    connect(reply, &QNetworkReply::finished, this, [self, reply, done = std::move(done)] {
        reply->deleteLater();
        if (!self) return;
        Reply r;
        r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        r.body = reply->readAll();
        if (reply->error() != QNetworkReply::NoError && r.status == 0) {
            r.networkError = reply->errorString();
        }
        // Last.fm sends its errors with a 4xx/5xx status and a JSON body; read the body first.
        r.api = lf::parseError(r.body.toStdString());
        r.ok = r.status >= 200 && r.status < 300 && r.api.code == 0;
        done(r);
    });
}

// ---- login ------------------------------------------------------------------------------------------------------------

void LastfmController::beginLogin() {
    if (!configured()) {
        setError(tr("Add your Last.fm API key and shared secret first."));
        return;
    }
    setError({});
    setBusy(true);
    post(lf::getTokenParams(utf8(apiKey())), [this](const Reply& r) {
        setBusy(false);
        const auto token = r.ok ? lf::parseToken(r.body.toStdString()) : std::nullopt;
        if (!token) {
            setError(!r.api.message.empty()        ? tr("Last.fm says: %1").arg(fromUtf8(r.api.message))
                     : !r.networkError.isEmpty()   ? tr("Could not reach Last.fm: %1").arg(r.networkError)
                                                   : tr("Last.fm did not give a login token (status %1).").arg(r.status));
            return;
        }
        token_ = fromUtf8(token->token);
        needsLogin_ = false;
        emit stateChanged();
        if (!QDesktopServices::openUrl(QUrl(fromUtf8(lf::authUrl(utf8(apiKey()), token->token))))) {
            setError(tr("Could not open the browser. Open https://www.last.fm/api/auth/?api_key=%1&token=%2 yourself.")
                         .arg(apiKey(), token_));
        }
    });
}

void LastfmController::finishLogin() {
    if (token_.isEmpty()) {
        setError(tr("Start the login first."));
        return;
    }
    setError({});
    setBusy(true);
    post(lf::getSessionParams(utf8(apiKey()), utf8(token_)), [this](const Reply& r) {
        setBusy(false);
        const auto session = r.ok ? lf::parseSession(r.body.toStdString()) : std::nullopt;
        if (!session) {
            // Error 14: the user has not approved it yet. The token stays, so they can approve and try again.
            if (r.api.code == 14) {
                setError(tr("Last.fm has not seen your approval yet. Approve the app in the browser, then try again."));
            } else if (r.api.code == 15 || r.api.code == 4) {
                token_.clear();
                emit stateChanged();
                setError(tr("The login expired. Start it again."));
            } else {
                setError(!r.api.message.empty()      ? tr("Last.fm says: %1").arg(fromUtf8(r.api.message))
                         : !r.networkError.isEmpty() ? tr("Could not reach Last.fm: %1").arg(r.networkError)
                                                     : tr("Last.fm did not give a session (status %1).").arg(r.status));
            }
            return;
        }
        QSettings settings;
        settings.setValue(kKeySession, fromUtf8(session->key));
        settings.setValue(kKeyUser, fromUtf8(session->name));
        token_.clear();
        needsLogin_ = false;
        failures_ = 0;
        emit stateChanged();
        flush();  // whatever was waiting from before
    });
}

void LastfmController::cancelLogin() {
    token_.clear();
    setError({});
    emit stateChanged();
}

void LastfmController::logout() {
    QSettings settings;
    settings.remove(kKeySession);
    settings.remove(kKeyUser);
    token_.clear();
    needsLogin_ = false;
    retryTimer_.stop();
    setError({});
    emit stateChanged();
    emit queuedChanged();
}

void LastfmController::authRejected(const QString& message) {
    needsLogin_ = true;
    setError(message);
    emit stateChanged();
    emit queuedChanged();
}

// ---- now playing and scrobbling ---------------------------------------------------------------------------------------

void LastfmController::trackStarted(qlonglong trackId) {
    if (!loggedIn() || !scrobbling() || needsLogin_ || trackId <= 0 || !open()) {
        return;
    }
    try {
        const auto s = queue_->forTrack(trackId, QDateTime::currentSecsSinceEpoch());
        if (!s) {
            return;
        }
        // Now playing is best effort: no retry, no queue, and a failure is not shown (the scrobble is what matters).
        post(lf::nowPlayingParams(utf8(apiKey()), utf8(sessionKey()), *s), [this](const Reply& r) {
            if (!r.ok && r.api.failure == lf::Failure::Auth) {
                authRejected(tr("Last.fm no longer accepts the login. Log in again in Settings."));
            }
        });
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
}

void LastfmController::playFinished(qlonglong trackId, qlonglong startedAt, qlonglong playedMs, bool /*completed*/) {
    if (!loggedIn() || !scrobbling() || trackId <= 0 || !open()) {
        return;
    }
    try {
        const auto s = queue_->forTrack(trackId, startedAt);
        if (!s || !lf::shouldScrobble(static_cast<std::int64_t>(s->durationS) * 1000, playedMs)) {
            return;
        }
        if (queue_->add(*s) > 0) {
            refreshQueued();
        }
        flush();
    } catch (const std::exception& e) {
        setError(tr("Could not queue a scrobble: %1").arg(QString::fromUtf8(e.what())));
    }
}

void LastfmController::flushNow() {
    failures_ = 0;
    retryTimer_.stop();
    if (needsLogin_) {
        setError(tr("Log in to Last.fm again first."));
        return;
    }
    flush();
}

void LastfmController::flush() {
    if (flushing_ || !loggedIn() || !scrobbling() || needsLogin_ || !open()) {
        return;
    }
    try {
        queue_->dropOlderThan(QDateTime::currentSecsSinceEpoch() - lf::kMaxScrobbleAgeS);
        const auto batch = queue_->peek(lf::kMaxBatch);
        refreshQueued();
        if (batch.empty()) {
            failures_ = 0;
            return;
        }
        std::vector<lf::Scrobble> scrobbles;
        std::vector<std::int64_t> ids;
        for (const auto& q : batch) {
            scrobbles.push_back(q.scrobble);
            ids.push_back(q.id);
        }
        flushing_ = true;
        setBusy(true);
        post(lf::scrobbleParams(utf8(apiKey()), utf8(sessionKey()), scrobbles), [this, ids, scrobbles](const Reply& r) {
            flushing_ = false;
            setBusy(false);
            try {
                const auto result = r.ok ? lf::parseScrobbleResult(r.body.toStdString()) : std::nullopt;
                if (result) {
                    // Accepted or ignored: either way sending it again would not change anything.
                    queue_->remove(ids);
                    failures_ = 0;
                    setError({});
                    const auto& last = scrobbles.back();
                    lastScrobble_ = tr("%1 – %2").arg(fromUtf8(last.artist), fromUtf8(last.track));
                    emit lastScrobbleChanged();
                    refreshQueued();
                    flush();  // the next 50, if any
                    return;
                }
                lf::Failure failure = r.api.code != 0 ? r.api.failure : lf::failureForStatus(r.status);
                if (failure == lf::Failure::None) {
                    failure = lf::Failure::Retry;  // a 200 without a scrobbles answer: something in between; try later
                }
                if (failure == lf::Failure::Auth) {
                    authRejected(r.api.code == 13
                                     ? tr("Last.fm refused the signature: the shared secret in Settings is probably wrong.")
                                     : tr("Last.fm no longer accepts the login. Log in again in Settings; the waiting scrobbles are kept."));
                    return;
                }
                queue_->countAttempt(ids);
                if (failure == lf::Failure::Permanent) {
                    // The request itself was refused: drop entries that have been refused over and over, so one bad
                    // entry cannot hold the whole queue back.
                    std::vector<std::int64_t> hopeless;
                    for (const auto& q : queue_->peek(lf::kMaxBatch)) {
                        if (q.attempts >= kMaxAttemptsBeforeDrop) hopeless.push_back(q.id);
                    }
                    if (!hopeless.empty()) {
                        queue_->remove(hopeless);
                    }
                    setError(tr("Last.fm refused the scrobbles: %1%2")
                                 .arg(!r.api.message.empty() ? fromUtf8(r.api.message) : tr("status %1").arg(r.status),
                                      !hopeless.empty() ? tr(" (%1 dropped)").arg(hopeless.size()) : QString()));
                } else {
                    setError(!r.networkError.isEmpty() ? tr("Could not reach Last.fm; will try again. (%1)").arg(r.networkError)
                                                       : tr("Last.fm is busy; will try again."));
                }
                refreshQueued();
                scheduleRetry();
            } catch (const std::exception& e) {
                setError(QString::fromUtf8(e.what()));
            }
        });
    } catch (const std::exception& e) {
        flushing_ = false;
        setBusy(false);
        setError(QString::fromUtf8(e.what()));
    }
}

void LastfmController::scheduleRetry() {
    ++failures_;
    // 30 s, 1 min, 2 min, 4 min ... at most 15 min.
    const int seconds = std::min(15 * 60, 30 << std::min(failures_ - 1, 5));
    retryTimer_.start(seconds * 1000);
}

void LastfmController::clearQueue() {
    if (open()) {
        try {
            queue_->clear();
        } catch (const std::exception& e) {
            setError(QString::fromUtf8(e.what()));
        }
        refreshQueued();
    }
}

}  // namespace mp::app
