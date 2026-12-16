// Milestone 9: the part of LibraryController behind For You, "Continue with similar music" (autoplay) and the online info on
// artist / composer pages. The rules are in core (suggest.*, artist_info.*, lastfm/discovery.*); this file turns them into
// QML calls and sends the requests through OnlineClient (one lane per service, answers cached in the database: Last.fm's
// similar artists for 7 days, MusicBrainz / Wikipedia for 30). UI thread only.
//
// NOT TESTED AGAINST THE REAL SERVICES.

#include "library_controller.hpp"

#include <QDateTime>
#include <QPointer>
#include <QSettings>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <exception>
#include <memory>

#include "core/lastfm/discovery.hpp"
#include "core/lastfm/history_import.hpp"
#include "core/library/artist_info.hpp"
#include "core/library/suggest.hpp"
#include "core/text.hpp"
#include "library_util.hpp"

namespace mp::app {

namespace library = core::library;
namespace suggest = core::library::suggest;
namespace info = core::library::artistinfo;
namespace lf = core::lastfm;

namespace {

constexpr qint64 kSimilarTtl = 7LL * 24 * 3600;  // SPEC §9: cached 7 days
constexpr int kAutoplaySeeds = 3;                // artists asked about when the queue runs out
constexpr int kAutoplayTimeoutMs = 8000;         // after this the library alone decides

std::string utf8(const QString& s) { return s.toUtf8().toStdString(); }
QString lastfmKey() { return QSettings().value(QStringLiteral("lastfm/apiKey")).toString().trimmed(); }

QVariantMap albumPickMap(const suggest::AlbumPick& p) {
    return map({{"albumId", static_cast<qlonglong>(p.albumId)},
                {"title", fromUtf8(p.title)},
                {"artist", fromUtf8(p.artist)},
                {"year", p.year},
                {"artHash", fromUtf8(p.artHash)},
                {"score", p.score},
                {"because", fromUtf8(p.because)}});
}

QVariantMap trackPickMap(const suggest::TrackPick& p) {
    return map({{"trackId", static_cast<qlonglong>(p.trackId)},
                {"workId", static_cast<qlonglong>(p.workId)},
                {"title", fromUtf8(p.title)},
                {"artist", fromUtf8(p.artist)},
                {"albumId", static_cast<qlonglong>(p.albumId)},
                {"score", p.score},
                {"because", fromUtf8(p.because)}});
}

QVariantMap forYouMap(const suggest::ForYou& page, const QString& status) {
    QVariantList albums;
    QVariantList tracks;
    QVariantList discover;
    for (const auto& a : page.albums) albums << albumPickMap(a);
    for (const auto& t : page.tracks) tracks << trackPickMap(t);
    for (const auto& d : page.discover) {
        discover << map({{"name", fromUtf8(d.name)}, {"because", fromUtf8(d.because)}, {"url", fromUtf8(d.url)}, {"score", d.score}});
    }
    return map({{"albums", albums},
                {"tracks", tracks},
                {"discover", discover},
                {"offline", page.offline},
                {"noSeeds", page.noSeeds},
                {"status", status},
                {"builtAt", QDateTime::currentSecsSinceEpoch()}});
}

}  // namespace

// ---- online info for artists and composers (SPEC §8c, D93) -----------------------------------------------------------------

bool LibraryController::onlineInfo() const { return QSettings().value(QStringLiteral("info/online"), true).toBool(); }

void LibraryController::setOnlineInfo(bool on) {
    if (on == onlineInfo()) {
        return;
    }
    QSettings().setValue(QStringLiteral("info/online"), on);
    emit onlineInfoChanged();
}

QVariantMap LibraryController::artistInfo(qlonglong artistId) {
    QVariantMap out;
    out.insert(QStringLiteral("loading"), infoLoading_.contains(artistId));
    out.insert(QStringLiteral("enabled"), onlineInfo());
    if (!library_ || artistId <= 0) {
        return out;
    }
    try {
        const auto stored = info::load(library_->db(), artistId);
        if (!stored || stored->empty()) {
            out.insert(QStringLiteral("has"), false);
            return out;
        }
        QStringList tags;
        for (const auto& t : stored->tags) tags << fromUtf8(t);
        out.insert(QStringLiteral("has"), true);
        out.insert(QStringLiteral("summary"), fromUtf8(stored->summary));
        out.insert(QStringLiteral("born"), fromUtf8(stored->born));
        out.insert(QStringLiteral("died"), fromUtf8(stored->died));
        out.insert(QStringLiteral("bornPlace"), fromUtf8(stored->bornPlace));
        out.insert(QStringLiteral("diedPlace"), fromUtf8(stored->diedPlace));
        out.insert(QStringLiteral("tags"), tags);
        out.insert(QStringLiteral("source"), fromUtf8(stored->source));
        out.insert(QStringLiteral("sourceUrl"), fromUtf8(stored->sourceUrl));
        out.insert(QStringLiteral("license"), fromUtf8(stored->license));
        out.insert(QStringLiteral("isGroup"), stored->isGroup);
        out.insert(QStringLiteral("fetchedAt"), static_cast<qlonglong>(stored->fetchedAt));
        // Where the picture on the page came from, only while it is the downloaded one (the user's own photo needs no credit).
        if (!stored->photoUrl.empty()) {
            auto s = library_->db().prepare("SELECT source FROM image_overrides WHERE kind = 'artist' AND ref_id = ?1");
            s.bind(1, static_cast<std::int64_t>(artistId));
            if (s.step() && s.getText(0) == "online") {
                if (stored->photoUrl.find("dzcdn.net") != std::string::npos) {
                    out.insert(QStringLiteral("photoCredit"), QStringLiteral("Photo: Deezer"));
                    out.insert(QStringLiteral("photoCreditUrl"), QStringLiteral("https://www.deezer.com/"));
                } else if (stored->photoUrl.find("wikimedia.org") != std::string::npos) {
                    out.insert(QStringLiteral("photoCredit"), QStringLiteral("Photo: Wikipedia"));
                    out.insert(QStringLiteral("photoCreditUrl"), fromUtf8(stored->sourceUrl));
                }
            }
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

void LibraryController::requestArtistInfo(qlonglong artistId, const QString& name, bool force) {
    if (!library_ || !online_ || artistId <= 0 || name.trimmed().isEmpty() || !onlineInfo() || infoLoading_.contains(artistId)) {
        return;
    }
    try {
        const auto stored = info::load(library_->db(), artistId);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        if (!force && !info::needsRefresh(stored, now)) {
            return;
        }
        infoLoading_.insert(artistId);
        emit artistInfoChanged(artistId);
        auto fetch = std::make_shared<info::Fetch>(utf8(name.trimmed()), stored ? stored->mbid : std::string(), utf8(lastfmKey()), false,
                                                    /*deezerPhoto=*/true);
        stepArtistInfo(artistId, fetch);
    } catch (const std::exception& e) {
        infoLoading_.remove(artistId);
        setError(QString::fromUtf8(e.what()));
    }
}

void LibraryController::stepArtistInfo(qlonglong artistId, std::shared_ptr<core::library::artistinfo::Fetch> fetch) {
    const auto request = fetch->next();
    if (!request) {
        finishArtistInfo(artistId, *fetch);
        return;
    }
    QPointer<LibraryController> self(this);
    online_->getJson(QString::fromStdString(request->service), QUrl(QString::fromStdString(request->url)), request->ttlSeconds,
                     [self, artistId, fetch](const OnlineClient::Reply& reply) {
                         if (!self) return;
                         if (reply.ok) {
                             fetch->accept(reply.body.toStdString());
                         } else {
                             fetch->fail(reply.status);
                         }
                         self->stepArtistInfo(artistId, fetch);
                     });
}

void LibraryController::finishArtistInfo(qlonglong artistId, const core::library::artistinfo::Fetch& fetch) {
    auto done = [this, artistId] {
        infoLoading_.remove(artistId);
        emit artistInfoChanged(artistId);
    };
    if (!library_) {
        done();
        return;
    }
    try {
        auto& db = library_->db();
        const auto stored = info::load(db, artistId);
        info::Info result = fetch.result();
        // A temporary failure (no network, Wikipedia busy) must neither replace what was found before nor be remembered as
        // "nothing found": nothing is saved, and the next visit asks again.
        if (!fetch.complete()) {
            done();
            return;
        }
        result.photoDeclined = stored && stored->photoDeclined;
        info::save(db, artistId, result, QDateTime::currentSecsSinceEpoch());

        // The photo: only when the user did not take one away or choose their own.
        bool wantPhoto = !result.photoUrl.empty() && !result.photoDeclined;
        if (wantPhoto) {
            auto s = db.prepare("SELECT source FROM image_overrides WHERE kind = 'artist' AND ref_id = ?1");
            s.bind(1, static_cast<std::int64_t>(artistId));
            if (s.step()) {
                const std::string source = s.getText(0);
                wantPhoto = source == "online" && !(stored && stored->photoUrl == result.photoUrl);  // refresh only when the picture changed
            }
        }
        if (!wantPhoto) {
            done();
            return;
        }
        QPointer<LibraryController> self(this);
        const bool fromDeezer = result.photoUrl.find("dzcdn.net") != std::string::npos;
        online_->getBytes(fromDeezer ? QStringLiteral("deezer") : QStringLiteral("wikimedia"), QUrl(QString::fromStdString(result.photoUrl)),
                          [self, artistId, done](const OnlineClient::Reply& reply) {
                              if (!self) return;
                              if (reply.ok) {
                                  self->storeImage("artist", artistId, reply.body, "online");
                              }
                              done();
                          });
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        done();
    }
}

void LibraryController::forgetArtistInfo() {
    if (!library_) {
        return;
    }
    try {
        info::clearAll(library_->db());
        library_->db().exec("DELETE FROM image_overrides WHERE kind = 'artist' AND source = 'online'");
        dataChanged();
        emit artistInfoChanged(0);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
}

// ---- playable maps for suggestions -----------------------------------------------------------------------------------------

// The track (or, for a work, its movements of one recording in order) as the maps Player.playTracks / addToQueue take.
QVariantList LibraryController::suggestionItems(qlonglong trackId, qlonglong workId) {
    if (workId > 0) {
        return trackRows(QStringLiteral("t.work_id = ?1 AND t.album_id = (SELECT r.album_id FROM tracks r JOIN albums ra ON ra.id = r.album_id "
                                        "WHERE r.work_id = t.work_id AND r.missing_since IS NULL ORDER BY ra.sort_key, ra.id LIMIT 1) AND ?2 = ?2"),
                         workId, 0, QStringLiteral("t.movement_no, t.disc_no, t.track_no, t.path"));
    }
    return trackRows(QStringLiteral("t.id = ?1 AND ?2 = ?2"), trackId, 0, QStringLiteral("t.id"));
}

// ---- For You (SPEC §9) --------------------------------------------------------------------------------------------------------

namespace {

// One run of the page: the Last.fm questions still to ask and the answers so far.
struct ForYouRun {
    int token = 0;
    suggest::Seeds seeds;
    std::vector<suggest::ArtistSimilarity> artistSets;
    std::vector<suggest::TrackSimilarity> trackSets;
    int next = 0;       // 0 .. seeds.artists.size() + seeds.tracks.size()
    int total = 0;
    int answered = 0;   // requests that got an answer (even "nothing similar")
    int failed = 0;
};

}  // namespace

void LibraryController::refreshForYou(bool force) {
    if (!library_ || forYouBusy_) {
        return;
    }
    try {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        if (!force && forYouBuiltAt_ > 0 && now - forYouBuiltAt_ < 600 && forYouRevision_ == historyRevision_ + likesRevision_ + revision_) {
            return;  // built a few minutes ago and nothing changed since
        }
        forYouRevision_ = historyRevision_ + likesRevision_ + revision_;
        auto run = std::make_shared<ForYouRun>();
        run->token = ++forYouToken_;
        run->seeds = suggest::loadSeeds(library_->db(), now);
        run->total = static_cast<int>(run->seeds.artists.size() + run->seeds.tracks.size());
        const QString key = lastfmKey();
        if (run->seeds.empty() || key.isEmpty()) {
            // Nothing to ask about, or no Last.fm key: the library alone (genre / artist of what you play).
            const auto page = suggest::buildOfflineForYou(library_->db(), run->seeds, now);
            forYou_ = forYouMap(page, run->seeds.empty() ? QString() : tr("Add your Last.fm API key in Settings for suggestions from other listeners. These come from your own library."));
            forYouBuiltAt_ = now;
            forYouStatus_.clear();
            emit forYouChanged();
            return;
        }
        // Something to look at straight away; the Last.fm answers replace it.
        forYou_ = forYouMap(suggest::buildOfflineForYou(library_->db(), run->seeds, now), QString());
        forYouBusy_ = true;
        forYouStatus_ = tr("Asking Last.fm…");
        emit forYouChanged();
        for (const auto& a : run->seeds.artists) run->artistSets.push_back({a.name, a.weight, {}});
        for (const auto& t : run->seeds.tracks) run->trackSets.push_back({t.artist, t.title, t.weight, {}});
        stepForYou(std::static_pointer_cast<void>(run));
    } catch (const std::exception& e) {
        forYouBusy_ = false;
        setError(QString::fromUtf8(e.what()));
        emit forYouChanged();
    }
}

void LibraryController::stepForYou(std::shared_ptr<void> state) {
    auto run = std::static_pointer_cast<ForYouRun>(state);
    if (run->token != forYouToken_) {
        return;
    }
    if (run->next >= run->total) {
        finishForYou(state);
        return;
    }
    const int index = run->next++;
    const std::string key = utf8(lastfmKey());
    const int nArtists = static_cast<int>(run->seeds.artists.size());
    lf::Params params = index < nArtists
                            ? lf::similarArtistsParams(key, run->seeds.artists[static_cast<std::size_t>(index)].name)
                            : lf::similarTracksParams(key, run->seeds.tracks[static_cast<std::size_t>(index - nArtists)].artist,
                                                      run->seeds.tracks[static_cast<std::size_t>(index - nArtists)].title);
    forYouStatus_ = tr("Asking Last.fm… %1 of %2").arg(index + 1).arg(run->total);
    emit forYouChanged();
    QPointer<LibraryController> self(this);
    online_->getJson(QStringLiteral("lastfm"), QUrl(QString::fromStdString(lf::getUrl(params))), kSimilarTtl,
                     [self, run, index, nArtists](const OnlineClient::Reply& reply) {
                         if (!self || run->token != self->forYouToken_) return;
                         if (reply.ok) {
                             ++run->answered;
                             const std::string body = reply.body.toStdString();
                             if (index < nArtists) {
                                 if (const auto list = lf::parseSimilarArtists(body)) run->artistSets[static_cast<std::size_t>(index)].similar = *list;
                             } else if (const auto list = lf::parseSimilarTracks(body)) {
                                 run->trackSets[static_cast<std::size_t>(index - nArtists)].similar = *list;
                             }
                         } else if (reply.status == 0 || reply.status == 429 || reply.status >= 500) {
                             ++run->failed;  // no network, or Last.fm busy; "not found" (404 / 400) is just an empty answer
                         } else {
                             ++run->answered;
                         }
                         // The service is not answering at all: stop asking and use what the library says.
                         if (run->failed >= 3 && run->answered == 0) {
                             run->next = run->total;
                         }
                         self->stepForYou(run);
                     });
}

void LibraryController::finishForYou(std::shared_ptr<void> state) {
    auto run = std::static_pointer_cast<ForYouRun>(state);
    forYouBusy_ = false;
    forYouStatus_.clear();
    if (!library_) {
        emit forYouChanged();
        return;
    }
    try {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        suggest::ForYou page;
        QString status;
        if (run->answered == 0) {
            page = suggest::buildOfflineForYou(library_->db(), run->seeds, now);
            status = tr("Could not reach Last.fm. These come from your own library.");
        } else {
            const auto artists = suggest::scoreArtists(run->artistSets, run->seeds);
            const auto tracks = suggest::scoreTracks(run->trackSets, run->seeds);
            page = suggest::buildForYou(library_->db(), run->seeds, artists, tracks, now);
            if (page.albums.empty() && page.tracks.empty() && page.discover.empty()) {
                page = suggest::buildOfflineForYou(library_->db(), run->seeds, now);
                status = tr("Last.fm had nothing new for you. These come from your own library.");
            }
        }
        forYou_ = forYouMap(page, status);
        forYouBuiltAt_ = now;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    emit forYouChanged();
}

// ---- Continue with similar music (SPEC §9, D20) --------------------------------------------------------------------------

namespace {

struct AutoplayRun {
    int token = 0;
    std::vector<qlonglong> recent;
    std::vector<suggest::ArtistSimilarity> sets;
    std::size_t next = 0;
    std::vector<std::pair<std::string, double>> seeds;
    bool done = false;
};

}  // namespace

void LibraryController::requestAutoplay(const QVariantList& recentTrackIds, int token) {
    if (!library_) {
        return;
    }
    auto run = std::make_shared<AutoplayRun>();
    run->token = token;
    for (const QVariant& v : recentTrackIds) {
        if (v.toLongLong() > 0) run->recent.push_back(v.toLongLong());
    }
    try {
        std::vector<std::int64_t> ids(run->recent.begin(), run->recent.end());
        run->seeds = suggest::autoplaySeedArtists(library_->db(), ids);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return;
    }
    if (run->seeds.size() > static_cast<std::size_t>(kAutoplaySeeds)) run->seeds.resize(kAutoplaySeeds);
    if (lastfmKey().isEmpty() || !online_ || run->seeds.empty()) {
        finishAutoplay(std::static_pointer_cast<void>(run));
        return;
    }
    QPointer<LibraryController> self(this);
    QTimer::singleShot(kAutoplayTimeoutMs, this, [self, run] {
        if (self && !run->done) self->finishAutoplay(std::static_pointer_cast<void>(run));
    });
    stepAutoplay(std::static_pointer_cast<void>(run));
}

void LibraryController::stepAutoplay(std::shared_ptr<void> state) {
    auto run = std::static_pointer_cast<AutoplayRun>(state);
    if (run->done) {
        return;
    }
    if (run->next >= run->seeds.size()) {
        finishAutoplay(state);
        return;
    }
    const auto seed = run->seeds[run->next++];
    QPointer<LibraryController> self(this);
    online_->getJson(QStringLiteral("lastfm"), QUrl(QString::fromStdString(lf::getUrl(lf::similarArtistsParams(utf8(lastfmKey()), seed.first)))),
                     kSimilarTtl, [self, run, seed](const OnlineClient::Reply& reply) {
                         if (!self || run->done) return;
                         if (reply.ok) {
                             if (const auto list = lf::parseSimilarArtists(reply.body.toStdString())) {
                                 run->sets.push_back({seed.first, seed.second, *list});
                             }
                         }
                         self->stepAutoplay(run);
                     });
}

void LibraryController::finishAutoplay(std::shared_ptr<void> state) {
    auto run = std::static_pointer_cast<AutoplayRun>(state);
    if (run->done) {
        return;
    }
    run->done = true;
    QVariantList items;
    if (library_) {
        try {
            suggest::AutoplayContext ctx;
            ctx.recentTrackIds.assign(run->recent.begin(), run->recent.end());
            ctx.now = QDateTime::currentSecsSinceEpoch();
            ctx.wanted = 3;
            for (const auto& pick : suggest::pickAutoplay(library_->db(), ctx, run->sets)) {
                const QString label = fromUtf8(pick.label);
                for (const QVariant& v : suggestionItems(pick.trackId, pick.workId)) {
                    QVariantMap m = v.toMap();
                    m.insert(QStringLiteral("autoplayLabel"), label);
                    items << m;
                }
            }
        } catch (const std::exception& e) {
            setError(QString::fromUtf8(e.what()));
        }
    }
    emit autoplayReady(items, run->token);
}

}  // namespace mp::app
