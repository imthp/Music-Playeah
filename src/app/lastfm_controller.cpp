#include "lastfm_controller.hpp"

#include <QDateTime>
#include <QLocale>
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
constexpr auto kKeyImportUser = "lastfm/importUser";  // M8b: whose history to read when nobody is logged in

constexpr int kTimeoutMs = 20'000;
constexpr int kPullIntervalMs = 30 * 60 * 1000;  // D69: new scrobbles are pulled every 30 minutes
constexpr int kPageGapMs = 250;                  // between history pages: Last.fm asks for at most about 5 requests a second
constexpr int kMaxPageRetries = 5;               // "try later" answers in a row before an import stops (it can be continued)
constexpr int kMaxAttemptsBeforeDrop = 8;  // an entry Last.fm keeps refusing for a reason other than "try later"

QString userAgent() {
    return QStringLiteral("%1/%2 ( https://github.com/imthp/Music-Playeah )")
        .arg(QString::fromUtf8(core::kAppName.data(), static_cast<qsizetype>(core::kAppName.size())),
             QString::fromUtf8(core::kVersion.data(), static_cast<qsizetype>(core::kVersion.size())));
}

std::string utf8(const QString& s) { return s.toStdString(); }

QString ago(qint64 seconds) {
    if (seconds < 90) return QObject::tr("just now");
    if (seconds < 90 * 60) return QObject::tr("%1 minutes ago").arg(seconds / 60);
    if (seconds < 36 * 3600) return QObject::tr("%1 hours ago").arg(seconds / 3600);
    return QObject::tr("%1 days ago").arg(seconds / 86400);
}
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
    // Likes waiting to be sent as loved tracks (M9) go out as soon as there is a login to send them with.
    connect(this, &LastfmController::stateChanged, this, [this] {
        if (loggedIn()) QTimer::singleShot(0, this, &LastfmController::flushLoves);
    });
    retryTimer_.setSingleShot(true);
    connect(&retryTimer_, &QTimer::timeout, this, &LastfmController::flush);
    // What was left from the last run (a crash, no network at quit) goes out a few seconds after start.
    startupTimer_.setSingleShot(true);
    connect(&startupTimer_, &QTimer::timeout, this, [this] {
        refreshQueued();
        refreshLovedQueued();
        flush();
        flushLoves();
    });
    startupTimer_.start(5000);
    if (open()) {
        refreshQueued();
    }
    // History import (M8b): once the whole history has been read, new scrobbles are pulled a little after start and then
    // every 30 minutes.
    pullTimer_.setInterval(kPullIntervalMs);
    connect(&pullTimer_, &QTimer::timeout, this, [this] {
        if (importComplete_ && !importing()) pullNow();
    });
    rematchTimer_.setSingleShot(true);
    connect(&rematchTimer_, &QTimer::timeout, this, &LastfmController::rematchNow);
    QTimer::singleShot(20'000, this, [this] {
        refreshImportSummary();
        emit importChanged();
        if (importComplete_ && configured() && !importUser().isEmpty()) {
            pullNow();
            pullTimer_.start();
        }
    });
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
    if (importing()) {
        cancelImport();
    }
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
    watch(nam_.post(request, body), std::move(done));
}

// A public, unsigned request (user.getRecentTracks): the parameters are in the URL.
void LastfmController::get(const QUrl& url, Callback done) {
    QNetworkRequest request{url};
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    watch(nam_.get(request), std::move(done));
}

void LastfmController::watch(QNetworkReply* reply, Callback done) {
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

// ---- history import (M8b, SPEC §8, D69) -------------------------------------------------------------------------------

QString LastfmController::importUser() const {
    const QString typed = QSettings().value(kKeyImportUser).toString().trimmed();
    return typed.isEmpty() ? userName() : typed;
}

double LastfmController::importProgress() const {
    if (importMode_ != ImportMode::Full || importPages_ <= 0) return -1.0;
    return std::clamp(static_cast<double>(importPage_ - 1) / importPages_, 0.0, 1.0);
}

void LastfmController::setImportUser(const QString& name) {
    const QString clean = name.trimmed();
    if (clean == QSettings().value(kKeyImportUser).toString()) return;
    QSettings().setValue(kKeyImportUser, clean);
    importError_.clear();
    refreshImportSummary();
    emit importChanged();
}

void LastfmController::refreshImportSummary() {
    importSummary_.clear();
    importComplete_ = false;
    const QString user = importUser();
    if (user.isEmpty() || !open()) return;
    try {
        lf::HistoryImport reader(*db_, utf8(user));
        const lf::ImportState st = reader.state();
        importComplete_ = st.complete;
        if (st.imported > 0 || st.complete) {
            importSummary_ = tr("%1 scrobbles read: %2 matched your library, %3 are not in it.")
                                 .arg(QLocale().toString(static_cast<qlonglong>(st.imported)),
                                      QLocale().toString(static_cast<qlonglong>(st.matched)),
                                      QLocale().toString(static_cast<qlonglong>(st.external)));
            if (st.complete && st.lastRun > 0) {
                importSummary_ += tr(" Checked %1.").arg(ago(QDateTime::currentSecsSinceEpoch() - st.lastRun));
            } else if (!st.complete) {
                importSummary_ += tr(" Not finished: import again to carry on.");
            }
        }
    } catch (const std::exception& e) {
        importError_ = QString::fromUtf8(e.what());
    }
}

void LastfmController::importHistory(bool again) { startImport(ImportMode::Full, again); }

void LastfmController::pullNow() { startImport(ImportMode::Pull, false); }

void LastfmController::startImport(ImportMode mode, bool again) {
    if (importing()) return;
    if (!configured()) {
        importError_ = tr("Add your Last.fm API key first (above).");
        emit importChanged();
        return;
    }
    const QString user = importUser();
    if (user.isEmpty()) {
        importError_ = tr("Type your Last.fm user name, or log in.");
        emit importChanged();
        return;
    }
    if (!open()) return;
    try {
        import_ = std::make_unique<lf::HistoryImport>(*db_, utf8(user));
        if (mode == ImportMode::Full && again) {
            import_->restart();
        }
        if (mode == ImportMode::Pull && !import_->state().complete) {
            mode = ImportMode::Full;  // nothing to pull new scrobbles onto: read the history first
        }
        importStartedAt_ = QDateTime::currentSecsSinceEpoch();
        importWindow_ = import_->window(importStartedAt_);
        matcher_ = std::make_unique<lf::TrackMatcher>(*db_);
    } catch (const std::exception& e) {
        import_.reset();
        importError_ = QString::fromUtf8(e.what());
        emit importChanged();
        return;
    }
    importMode_ = mode;
    importCancelled_ = false;
    importPage_ = 1;
    importPages_ = 1;
    importRead_ = 0;
    importStored_ = 0;
    importRetries_ = 0;
    importError_.clear();
    importText_ = tr("Asking Last.fm…");
    emit importChanged();
    requestImportPage();
}

void LastfmController::cancelImport() {
    if (!importing()) return;
    importCancelled_ = true;
    importText_ = tr("Stopping…");
    emit importChanged();
}

void LastfmController::requestImportPage() {
    const lf::Params params = lf::recentTracksParams(utf8(apiKey()), utf8(importUser()), importPage_, importWindow_.from, importWindow_.to);
    get(QUrl(QString::fromStdString(lf::getUrl(params))), [this](const Reply& r) { importPageArrived(r); });
}

void LastfmController::importPageArrived(const Reply& r) {
    if (!importing()) return;
    if (importCancelled_) {
        endImport({});
        return;
    }
    if (!r.ok) {
        const QString user = importUser();
        if (r.api.code == 6) {
            endImport(tr("Last.fm does not know a user called %1.").arg(user));
        } else if (r.api.code == 17) {
            endImport(tr("%1's listening history is private. Make it public in Last.fm's privacy settings, then try again.").arg(user));
        } else if (r.api.failure == lf::Failure::Auth) {
            endImport(tr("Last.fm refused the API key (%1). Check the key in Settings.").arg(fromUtf8(r.api.message)));
        } else if (r.api.failure == lf::Failure::Permanent) {
            endImport(tr("Last.fm refused the request: %1").arg(fromUtf8(r.api.message)));
        } else {
            // Busy, offline, rate limited: wait and ask again for the same page.
            if (++importRetries_ > kMaxPageRetries) {
                endImport(tr("Could not get through to Last.fm. What was read is kept; import again to carry on."));
                return;
            }
            importText_ = tr("Last.fm is busy; trying again…");
            emit importChanged();
            QTimer::singleShot(importRetries_ * 5000, this, [this] {
                if (!importing()) return;
                importCancelled_ ? endImport({}) : requestImportPage();
            });
        }
        return;
    }
    const auto page = lf::parseRecentTracks(r.body.toStdString());
    if (!page) {
        endImport(tr("Last.fm sent an answer this app does not understand."));
        return;
    }
    importRetries_ = 0;
    importPages_ = std::max(page->totalPages, 1);
    try {
        const lf::ImportCounts counts = import_->apply(page->entries, *matcher_);
        importRead_ += static_cast<int>(page->entries.size());
        importStored_ += counts.matched + counts.external;
    } catch (const std::exception& e) {
        endImport(tr("Could not store the scrobbles: %1").arg(QString::fromUtf8(e.what())));
        return;
    }
    if (importMode_ == ImportMode::Full) {
        importText_ = tr("Reading page %1 of %2 · %3 scrobbles so far").arg(importPage_).arg(importPages_).arg(importRead_);
    } else {
        importText_ = tr("Checking for new scrobbles…");
    }
    emit importChanged();
    if (page->entries.empty() || importPage_ >= importPages_) {
        endImport({});
        return;
    }
    ++importPage_;
    QTimer::singleShot(kPageGapMs, this, [this] {
        if (!importing()) return;
        importCancelled_ ? endImport({}) : requestImportPage();
    });
}

void LastfmController::endImport(const QString& error) {
    const ImportMode mode = importMode_;
    const bool finished = error.isEmpty() && !importCancelled_;
    QString failure = error;
    int moved = 0;
    try {
        if (import_ && finished) {
            const std::int64_t now = QDateTime::currentSecsSinceEpoch();
            if (mode == ImportMode::Full) {
                import_->finishFull(now);
                // Songs that were not in the library when the import started may be by now.
                lf::TrackMatcher fresh(*db_);
                moved = lf::rematchExternal(*db_, fresh);
                libraryDirty_ = false;
            } else {
                import_->finishPull(now);
            }
        }
    } catch (const std::exception& e) {
        failure = QString::fromUtf8(e.what());
    }
    import_.reset();
    matcher_.reset();
    importMode_ = ImportMode::None;
    importCancelled_ = false;
    importError_ = failure;
    importText_.clear();
    refreshImportSummary();
    if (importComplete_ && configured() && !pullTimer_.isActive()) {
        pullTimer_.start();
    }
    emit importChanged();
    if (importStored_ > 0 || moved > 0) {
        emit historyImported();
    }
}

void LastfmController::libraryChanged() {
    libraryDirty_ = true;
    rematchTimer_.start(15'000);
}

// The library gained or fixed tracks: external plays that match one now become ordinary plays.
void LastfmController::rematchNow() {
    if (importing() || !libraryDirty_ || !open()) return;
    libraryDirty_ = false;
    try {
        if (lf::externalPlayCount(*db_) == 0) return;
        const lf::TrackMatcher matcher(*db_);
        if (lf::rematchExternal(*db_, matcher) > 0) {
            refreshImportSummary();
            emit importChanged();
            emit historyImported();
        }
    } catch (const std::exception& e) {
        importError_ = QString::fromUtf8(e.what());
        emit importChanged();
    }
}

void LastfmController::forgetImported() {
    if (importing() || !open()) return;
    try {
        lf::forgetImported(*db_);
    } catch (const std::exception& e) {
        importError_ = QString::fromUtf8(e.what());
        emit importChanged();
        return;
    }
    import_.reset();
    importError_.clear();
    pullTimer_.stop();
    refreshImportSummary();
    emit importChanged();
    emit historyImported();
}

}  // namespace mp::app
