// Milestone 9 (D95): liked tracks <-> Last.fm "loved tracks". Optional and off by default (Settings → Last.fm → "Loved tracks").
//   * switched on, liking or unliking a library track also loves / unloves it on Last.fm (track.love / track.unlove, signed
//     POSTs, through an outbox in the database so nothing is lost offline);
//   * "Read my loved tracks" likes the library tracks that are loved on Last.fm (never removes a like);
//   * "Send my likes now" puts every liked track in the outbox.
// The rules and the outbox are core/lastfm/discovery.*; this file sends the requests. NOT TESTED AGAINST THE REAL SERVICE.

#include "lastfm_controller.hpp"

#include <QDateTime>
#include <QLocale>
#include <QSettings>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <exception>

#include "core/lastfm/discovery.hpp"

namespace mp::app {

namespace lf = core::lastfm;

namespace {

constexpr auto kKeySyncLoved = "lastfm/syncLoved";
constexpr int kLoveGapMs = 250;           // between two love / unlove requests
constexpr int kLoveRetryMs = 5 * 60 * 1000;
constexpr int kLovedPageGapMs = 250;
constexpr int kMaxLoveAttempts = 5;       // refused for a reason other than "try later": dropped after this many

std::string utf8(const QString& s) { return s.toStdString(); }

}  // namespace

bool LastfmController::syncLoved() const { return QSettings().value(kKeySyncLoved, false).toBool(); }

void LastfmController::setSyncLoved(bool on) {
    if (on == syncLoved()) return;
    QSettings().setValue(kKeySyncLoved, on);
    lovedStatus_.clear();
    emit lovedChanged();
    if (on) flushLoves();
}

void LastfmController::refreshLovedQueued() {
    if (!open()) return;
    try {
        lovedQueued_ = static_cast<int>(lf::pendingLoveCount(*db_));
    } catch (const std::exception&) {
        lovedQueued_ = 0;
    }
}

void LastfmController::trackLikeChanged(qlonglong trackId, bool liked) {
    if (!syncLoved() || trackId <= 0 || !open()) return;
    try {
        const auto names = lf::trackNames(*db_, trackId);
        if (!names || names->first.empty() || names->second.empty()) return;
        lf::enqueueLove(*db_, names->first, names->second, liked, QDateTime::currentSecsSinceEpoch());
        refreshLovedQueued();
        emit lovedChanged();
        flushLoves();
    } catch (const std::exception& e) {
        lovedStatus_ = QString::fromUtf8(e.what());
        emit lovedChanged();
    }
}

void LastfmController::sendLikes() {
    if (!open()) return;
    try {
        const int n = lf::enqueueAllLikedTracks(*db_, QDateTime::currentSecsSinceEpoch());
        refreshLovedQueued();
        lovedStatus_ = n == 0 ? tr("No liked tracks to send.") : tr("%1 liked tracks are waiting to be sent to Last.fm.").arg(QLocale().toString(n));
        emit lovedChanged();
        flushLoves();
    } catch (const std::exception& e) {
        lovedStatus_ = QString::fromUtf8(e.what());
        emit lovedChanged();
    }
}

void LastfmController::flushLoves() {
    if (lovesFlushing_ || !loggedIn() || needsLogin_ || !open()) return;
    try {
        const auto next = lf::pendingLoves(*db_, 1);
        refreshLovedQueued();
        if (next.empty()) {
            emit lovedChanged();
            return;
        }
        const lf::PendingLove item = next.front();
        lovesFlushing_ = true;
        emit lovedChanged();
        post(lf::loveParams(utf8(apiKey()), utf8(sessionKey()), item.artist, item.track, item.love), [this, item](const Reply& r) {
            lovesFlushing_ = false;
            try {
                if (r.ok) {
                    lf::removePendingLove(*db_, item.id);
                    refreshLovedQueued();
                    emit lovedChanged();
                    QTimer::singleShot(kLoveGapMs, this, &LastfmController::flushLoves);
                    return;
                }
                lf::Failure failure = r.api.code != 0 ? r.api.failure : lf::failureForStatus(r.status);
                if (failure == lf::Failure::None) failure = lf::Failure::Retry;
                if (failure == lf::Failure::Auth) {
                    authRejected(tr("Last.fm no longer accepts the login. Log in again in Settings; the likes waiting to be sent are kept."));
                } else if (failure == lf::Failure::Permanent) {
                    // The song is not one Last.fm knows, or the request is wrong: after a few tries it is dropped so it cannot block the rest.
                    lf::notePendingLoveFailed(*db_, item.id);
                    if (item.attempts + 1 >= kMaxLoveAttempts) lf::removePendingLove(*db_, item.id);
                    refreshLovedQueued();
                    emit lovedChanged();
                    QTimer::singleShot(kLoveGapMs, this, &LastfmController::flushLoves);
                } else {
                    QTimer::singleShot(kLoveRetryMs, this, &LastfmController::flushLoves);  // Last.fm busy or no network
                }
            } catch (const std::exception& e) {
                lovedStatus_ = QString::fromUtf8(e.what());
                emit lovedChanged();
            }
        });
    } catch (const std::exception& e) {
        lovesFlushing_ = false;
        lovedStatus_ = QString::fromUtf8(e.what());
        emit lovedChanged();
    }
}

// ---- reading the loved tracks ----------------------------------------------------------------------------------------------

void LastfmController::importLoved() {
    if (lovedImporting_) return;
    if (!configured()) {
        lovedStatus_ = tr("Add your Last.fm API key first (above).");
        emit lovedChanged();
        return;
    }
    const QString user = importUser();
    if (user.isEmpty()) {
        lovedStatus_ = tr("Type your Last.fm user name, or log in.");
        emit lovedChanged();
        return;
    }
    if (!open()) return;
    try {
        lovedMatcher_ = std::make_unique<lf::TrackMatcher>(*db_);
    } catch (const std::exception& e) {
        lovedStatus_ = QString::fromUtf8(e.what());
        emit lovedChanged();
        return;
    }
    lovedImporting_ = true;
    lovedRead_ = lovedMatchedNow_ = lovedNew_ = lovedUnmatched_ = 0;
    lovedStatus_ = tr("Reading your loved tracks…");
    emit lovedChanged();
    requestLovedPage(1, user);
}

void LastfmController::requestLovedPage(int page, const QString& user) {
    const QUrl url(QString::fromStdString(lf::getUrl(lf::lovedTracksParams(utf8(apiKey()), utf8(user), page))));
    get(url, [this, page, user](const Reply& r) {
        auto stop = [this](const QString& message) {
            lovedImporting_ = false;
            lovedMatcher_.reset();
            lovedStatus_ = message;
            emit lovedChanged();
        };
        if (!r.ok) {
            const QString why = r.api.code == 17 ? tr("That Last.fm user's loved tracks are private.")
                                : r.api.code == 6 ? tr("Last.fm does not know that user name.")
                                : r.api.code != 0 ? QString::fromStdString(r.api.message)
                                : !r.networkError.isEmpty() ? r.networkError
                                                            : tr("Last.fm did not answer (status %1).").arg(r.status);
            stop(tr("Could not read the loved tracks: %1").arg(why));
            return;
        }
        const auto parsed = lf::parseLovedTracks(r.body.toStdString());
        if (!parsed) {
            stop(tr("Last.fm's answer was not what was expected."));
            return;
        }
        try {
            const auto counts = lf::applyLoved(*db_, *lovedMatcher_, parsed->entries, QDateTime::currentSecsSinceEpoch());
            lovedRead_ += static_cast<int>(parsed->entries.size());
            lovedMatchedNow_ += counts.matched;
            lovedNew_ += counts.matched - counts.already;
            lovedUnmatched_ += counts.unmatched;
        } catch (const std::exception& e) {
            stop(QString::fromUtf8(e.what()));
            return;
        }
        if (parsed->page < parsed->totalPages) {
            lovedStatus_ = tr("Reading your loved tracks… page %1 of %2").arg(parsed->page + 1).arg(parsed->totalPages);
            emit lovedChanged();
            QTimer::singleShot(kLovedPageGapMs, this, [this, page, user] { requestLovedPage(page + 1, user); });
            return;
        }
        const int added = lovedNew_;
        stop(tr("%1 loved tracks read: %2 are in your library (%3 newly liked), %4 are not.")
                 .arg(QLocale().toString(lovedRead_), QLocale().toString(lovedMatchedNow_), QLocale().toString(added), QLocale().toString(lovedUnmatched_)));
        if (added > 0) emit lovedImported();  // the likes changed in the database: the library reloads them
    });
}

}  // namespace mp::app
