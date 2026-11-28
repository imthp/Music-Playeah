// Milestone 7b: the part of LibraryController behind artist splitting, artist photos, works merged / split by hand,
// MusicBrainz collections and composer suggestions. The rules live in core (artist_split.*, work_edits.*,
// composer_suggest.*); this file turns them into QML calls and runs the online lookups (OnlineClient: one request a
// second, answers cached). UI thread only.

#include "library_controller.hpp"

#include <QFile>
#include <QUrl>

#include <algorithm>
#include <exception>
#include <map>
#include <set>

#include "core/library/artist_info.hpp"
#include "core/library/artist_split.hpp"
#include "core/library/composer_suggest.hpp"
#include "core/library/musicbrainz.hpp"
#include "core/text.hpp"
#include "library_util.hpp"

namespace mp::app {

namespace library = core::library;
namespace mb = core::library::musicbrainz;

namespace {

constexpr qint64 kWorkTtl = 30LL * 24 * 3600;
constexpr qint64 kSearchTtl = 24 * 3600;
constexpr qint64 kReleaseTtl = 30LL * 24 * 3600;
constexpr qint64 kMaxPhotoBytes = 25LL * 1024 * 1024;

std::string utf8(const QString& s) { return s.toUtf8().toStdString(); }

QUrl mbUrl(const std::string& path) { return QUrl(QStringLiteral("https://musicbrainz.org") + QString::fromStdString(path)); }

// Letters and digits only, lower case: "BWV 1007" and "bwv1007" compare equal.
std::string compact(const std::string& text) {
    std::string out;
    for (const char c : core::normalizeText(text)) {
        const auto u = static_cast<unsigned char>(c);
        if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u >= 0x80) out += c;
    }
    return out;
}

// The catalog number appears in the title as a whole number ("RV 269" in "Concerto … RV 269 “La primavera”", not in "RV 2690").
bool namesCatalog(const std::string& title, const std::string& catalog) {
    const std::string t = compact(title);
    const std::string c = compact(catalog);
    if (c.size() < 3) return false;
    for (std::size_t at = t.find(c); at != std::string::npos; at = t.find(c, at + 1)) {
        const std::size_t end = at + c.size();
        if (end >= t.size() || t[end] < '0' || t[end] > '9') return true;
    }
    return false;
}

// The composer's surname is in what MusicBrainz names (or MusicBrainz names nobody).
bool sameComposer(const std::string& ours, const std::string& theirs) {
    if (core::trimText(theirs).empty()) return true;
    std::string surname = core::normalizeText(ours);
    if (const std::size_t comma = surname.find(','); comma != std::string::npos) {
        surname = surname.substr(0, comma);  // "Bach, Johann Sebastian"
    } else if (const std::size_t space = surname.rfind(' '); space != std::string::npos) {
        surname = surname.substr(space + 1);
    }
    return !surname.empty() && core::normalizeText(theirs).find(surname) != std::string::npos;
}

}  // namespace

// ---- artists ---------------------------------------------------------------------------------------------------------

QStringList LibraryController::personParts(const QString& name) {
    QStringList out;
    if (!library_ || name.trimmed().isEmpty()) return out;
    try {
        const auto state = library::artistSplit(library_->db(), utf8(name));
        if (state.parts.size() >= 2) {
            for (const auto& p : state.parts) out << fromUtf8(p);
        }
    } catch (const std::exception&) {
    }
    return out;
}

QString LibraryController::photoHash(std::int64_t artistId) {
    if (!library_ || artistId == 0) return {};
    try {
        auto s = library_->db().prepare("SELECT image_hash FROM image_overrides WHERE kind = 'artist' AND ref_id = ?1");
        s.bind(1, artistId);
        return s.step() ? fromUtf8(s.getText(0)) : QString();
    } catch (const std::exception&) {
        return {};
    }
}

QVariantList LibraryController::albumArtistSplits(qlonglong albumId) {
    QVariantList out;
    if (!library_) return out;
    try {
        auto& db = library_->db();
        std::vector<std::string> texts;
        auto add = [&](const std::string& t) {
            const std::string clean = core::trimText(t);
            if (clean.empty() || core::normalizeText(clean) == "various artists") return;
            for (const auto& x : texts) {
                if (core::normalizeText(x) == core::normalizeText(clean)) return;
            }
            texts.push_back(clean);
        };
        {
            auto s = db.prepare("SELECT album_artist FROM albums WHERE id = ?1");
            s.bind(1, static_cast<std::int64_t>(albumId));
            if (s.step()) add(s.getText(0));
        }
        {
            auto s = db.prepare("SELECT artist, COUNT(*) FROM v_tracks WHERE album_id = ?1 AND missing_since IS NULL GROUP BY artist ORDER BY 2 DESC");
            s.bind(1, static_cast<std::int64_t>(albumId));
            while (s.step()) add(s.getText(0));
        }
        for (const auto& t : texts) {
            const auto state = library::artistSplit(db, t, static_cast<std::int64_t>(albumId));
            QStringList parts;
            for (const auto& p : state.parts) parts << fromUtf8(p);
            QStringList composers;
            for (const auto& p : state.composerParts) composers << fromUtf8(p);
            out << map({{"text", fromUtf8(t)}, {"parts", parts}, {"rule", fromUtf8(state.rule)}, {"composerParts", composers}});
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

bool LibraryController::setArtistParts(const QString& text, const QStringList& parts) {
    if (!metadataAllowed()) return false;
    try {
        std::vector<std::string> list;
        for (const QString& p : parts) {
            if (!p.trimmed().isEmpty()) list.push_back(utf8(p.trimmed()));
        }
        library::setArtistSplit(library_->db(), utf8(text), list, "manual");
        dataChanged();
        return true;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

QVariantMap LibraryController::setArtistPhotoFromFile(qlonglong artistId, const QUrl& file) {
    if (!library_ || artistId <= 0) {
        return map({{"ok", false}, {"message", tr("The library is not available.")}});
    }
    try {
        QFile f(file.toLocalFile());
        if (!f.open(QIODevice::ReadOnly)) {
            return map({{"ok", false}, {"message", tr("Could not open that file.")}});
        }
        if (f.size() > kMaxPhotoBytes) {
            return map({{"ok", false}, {"message", tr("That file is too large for a photo (25 MB at most).")}});
        }
        return storeImage("artist", artistId, f.readAll(), "file");
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return map({{"ok", false}, {"message", QString::fromUtf8(e.what())}});
    }
}

bool LibraryController::clearArtistPhoto(qlonglong artistId) {
    if (!library_) return false;
    try {
        auto s = library_->db().prepare("DELETE FROM image_overrides WHERE kind = 'artist' AND ref_id = ?1");
        s.bind(1, static_cast<std::int64_t>(artistId));
        s.run();
        // M9 (D94): a photo taken away is not brought back by the next refresh of the online info.
        library::artistinfo::declinePhoto(library_->db(), artistId);
        dataChanged();
        return true;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

// ---- works by hand ---------------------------------------------------------------------------------------------------

qlonglong LibraryController::afterWorkEdit(std::int64_t workId) {
    dataChanged();
    return static_cast<qlonglong>(workId);
}

QVariantMap LibraryController::workEdits(qlonglong workId) {
    QVariantMap out;
    if (!library_) return out;
    try {
        const auto st = library::workEditState(library_->db(), workId);
        QVariantList merged;
        for (const auto& m : st.merged) merged << map({{"key", fromUtf8(m.key)}, {"title", fromUtf8(m.title)}});
        out = map({{"merged", merged},
                   {"assignedTracks", st.assignedTracks},
                   {"madeByHand", st.madeByHand},
                   {"mbid", fromUtf8(st.mbid)},
                   {"collection", fromUtf8(st.collectionTitle)},
                   {"collectionChecked", st.collectionChecked}});
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

QVariantList LibraryController::mergeCandidates(qlonglong workId) {
    const QString id = QString::number(workId);
    return worksWhere(QStringLiteral("substr(w.work_key, 1, instr(w.work_key, char(31))) = "
                                     "(SELECT substr(work_key, 1, instr(work_key, char(31))) FROM works WHERE id = %1) AND w.id <> %1")
                          .arg(id),
                      QStringLiteral("w.sort_key"));
}

qlonglong LibraryController::mergeWork(qlonglong fromWorkId, qlonglong intoWorkId) {
    if (!metadataAllowed()) return -1;
    try {
        if (!library::mergeWorks(library_->db(), fromWorkId, intoWorkId)) return -1;
        return afterWorkEdit(intoWorkId);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return -1;
    }
}

qlonglong LibraryController::unmergeWork(qlonglong workId, const QString& fromKey) {
    if (!metadataAllowed()) return -1;
    try {
        const std::string key = [&] {
            auto s = library_->db().prepare("SELECT work_key FROM works WHERE id = ?1");
            s.bind(1, static_cast<std::int64_t>(workId));
            return s.step() ? s.getText(0) : std::string();
        }();
        if (!library::unmergeWork(library_->db(), utf8(fromKey))) return -1;
        // The work keeps its key: find it again (its id may have changed when it was detected again).
        auto s = library_->db().prepare("SELECT id FROM works WHERE work_key = ?1");
        s.bind(1, key);
        return afterWorkEdit(s.step() ? s.getInt(0) : 0);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return -1;
    }
}

qlonglong LibraryController::splitRecording(qlonglong workId, qlonglong albumId, const QString& title) {
    if (!metadataAllowed()) return -1;
    try {
        const auto id = library::splitRecording(library_->db(), workId, albumId, utf8(title));
        return id < 0 ? -1 : afterWorkEdit(id);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return -1;
    }
}

qlonglong LibraryController::detachRecording(qlonglong workId, qlonglong albumId) {
    if (!metadataAllowed()) return -1;
    try {
        const auto id = library::detachRecording(library_->db(), workId, albumId);
        return id < 0 ? -1 : afterWorkEdit(id);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return -1;
    }
}

qlonglong LibraryController::moveRecording(qlonglong workId, qlonglong albumId, qlonglong intoWorkId) {
    if (!metadataAllowed()) return -1;
    try {
        const auto id = library::moveRecording(library_->db(), workId, albumId, intoWorkId);
        return id < 0 ? -1 : afterWorkEdit(id);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return -1;
    }
}

qlonglong LibraryController::resetWork(qlonglong workId) {
    if (!metadataAllowed()) return -1;
    try {
        // A work that exists only because a recording was split off is gone afterwards: follow its first track.
        std::int64_t track = 0;
        {
            auto s = library_->db().prepare("SELECT MIN(id) FROM tracks WHERE work_id = ?1");
            s.bind(1, static_cast<std::int64_t>(workId));
            if (s.step()) track = s.getInt(0);
        }
        if (!library::resetWorkAssignments(library_->db(), workId)) return -1;
        auto s = library_->db().prepare("SELECT COALESCE(work_id, 0) FROM tracks WHERE id = ?1");
        s.bind(1, track);
        return afterWorkEdit(s.step() ? s.getInt(0) : 0);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return -1;
    }
}

// ---- MusicBrainz collections ---------------------------------------------------------------------------------------

void LibraryController::linkWorksFromRelease(qlonglong albumId, const library::Release& release) {
    try {
        auto& db = library_->db();
        const library::LibraryAlbum album = library::loadAlbum(db, albumId);
        const library::Alignment alignment = library::alignTracks(album, release);
        for (const auto& link : library::linksFromRelease(db, album, release, alignment.releaseIndex)) {
            library::storeWorkLink(db, link);
        }
        std::vector<CollectionStep> steps;
        for (auto& link : library::pendingWorkLinks(db)) {
            CollectionStep step;
            step.link = std::move(link);
            steps.push_back(std::move(step));
        }
        queueCollections(std::move(steps));
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
}

void LibraryController::findCollections(const QVariantList& workIds) {
    if (!metadataAllowed()) return;
    try {
        std::vector<std::int64_t> ids;
        for (const QVariant& v : workIds) ids.push_back(v.toLongLong());
        std::vector<CollectionStep> steps;
        for (auto& w : library::unlinkedWorks(library_->db(), ids)) {
            CollectionStep step;
            step.search = true;
            step.work = std::move(w);
            steps.push_back(std::move(step));
        }
        // Works linked earlier whose collection was never asked for (an interrupted run) go along.
        std::set<std::string> keys;
        {
            std::string list;
            for (const auto id : ids) list += (list.empty() ? "" : ",") + std::to_string(id);
            if (!list.empty()) {
                auto s = library_->db().prepare("SELECT work_key FROM works WHERE id IN (" + list + ")");
                while (s.step()) keys.insert(s.getText(0));
            }
        }
        for (auto& link : library::pendingWorkLinks(library_->db())) {
            if (ids.empty() || keys.count(link.workKey) > 0) {
                CollectionStep step;
                step.link = std::move(link);
                steps.push_back(std::move(step));
            }
        }
        if (steps.empty()) {
            emit collectionsFinished(0, tr("Every work here was looked up on MusicBrainz already."));
            return;
        }
        queueCollections(std::move(steps));
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
}

void LibraryController::cancelCollections() {
    if (!collectionsRunning_) return;
    ++collectionsGeneration_;
    collectionSteps_.clear();
    collectionsRunning_ = false;
    collectionsText_.clear();
    emit collectionsChanged();
    dataChanged();
    emit collectionsFinished(collectionsFound_, tr("Stopped."));
}

void LibraryController::queueCollections(std::vector<CollectionStep> steps) {
    if (steps.empty()) return;
    if (!collectionsRunning_) {
        collectionsTotal_ = 0;
        collectionsDone_ = 0;
        collectionsFound_ = 0;
    }
    for (auto& s : steps) collectionSteps_.push_back(std::move(s));
    collectionsTotal_ += static_cast<int>(steps.size());
    if (!collectionsRunning_) {
        collectionsRunning_ = true;
        pumpCollections();
    }
    collectionsText_ = tr("Looking up works on MusicBrainz: %1 of %2").arg(collectionsDone_).arg(collectionsTotal_);
    emit collectionsChanged();
}

void LibraryController::finishCollectionStep(bool found) {
    collectionsDone_ = std::min(collectionsDone_ + 1, collectionsTotal_);
    if (found) ++collectionsFound_;
    collectionsText_ = tr("Looking up works on MusicBrainz: %1 of %2").arg(collectionsDone_).arg(collectionsTotal_);
    emit collectionsChanged();
    pumpCollections();
}

void LibraryController::pumpCollections() {
    if (!collectionsRunning_) return;
    if (collectionSteps_.empty() || scanning_ || !online_ || !library_) {
        collectionsRunning_ = false;
        collectionsText_.clear();
        emit collectionsChanged();
        dataChanged();
        emit collectionsFinished(collectionsFound_, collectionsFound_ > 0
                                                         ? tr("Found %1 works that belong to a collection.").arg(collectionsFound_)
                                                         : tr("MusicBrainz knows no collection for these works."));
        return;
    }
    CollectionStep step = std::move(collectionSteps_.front());
    collectionSteps_.pop_front();
    const int generation = collectionsGeneration_;

    if (step.search) {
        // 1. Which MusicBrainz work is this? Its catalog number decides when there is one; else a near-perfect title.
        std::string catalog;
        try {
            auto s = library_->db().prepare("SELECT COALESCE(catalog_no, '') FROM works WHERE id = ?1");
            s.bind(1, step.work.id);
            if (s.step()) catalog = s.getText(0);
        } catch (const std::exception&) {
        }
        const QUrl url = mbUrl(mb::workSearchPath(step.work.title, step.work.composer, 8));
        online_->getJson(QStringLiteral("musicbrainz"), url, kSearchTtl, [this, generation, step, catalog](const OnlineClient::Reply& reply) {
            if (generation != collectionsGeneration_) return;
            const mb::MbWork* chosen = nullptr;
            std::vector<mb::MbWork> hits;
            if (reply.ok) {
                hits = mb::parseWorkSearch(reply.body.toStdString());
                for (const auto& h : hits) {
                    if (!sameComposer(step.work.composer, h.composer)) continue;
                    if (!catalog.empty() && (namesCatalog(h.title, catalog) || namesCatalog(h.englishTitle, catalog))) {
                        chosen = &h;
                        break;
                    }
                }
                if (chosen == nullptr && catalog.empty()) {
                    for (const auto& h : hits) {
                        if (h.score >= 95 && sameComposer(step.work.composer, h.composer) &&
                            std::max(library::titleSimilarity(step.work.title, h.title), library::titleSimilarity(step.work.title, h.englishTitle)) >= 0.6) {
                            chosen = &h;
                            break;
                        }
                    }
                }
            }
            if (!reply.ok) {
                // Not stored: the next run asks again.
                finishCollectionStep(false);
                return;
            }
            try {
                library::WorkLink link;
                link.workKey = step.work.key;
                link.source = "search";
                if (chosen == nullptr) {
                    link.checked = true;  // looked for, not found: not asked again
                    library::storeWorkLink(library_->db(), link);
                    finishCollectionStep(false);
                    return;
                }
                link.mbid = chosen->id;
                link.title = chosen->title;
                library::storeWorkLink(library_->db(), link);
                CollectionStep next;
                next.link = link;
                collectionSteps_.push_front(std::move(next));  // its collection next; counted with this work
                --collectionsDone_;
                finishCollectionStep(false);
            } catch (const std::exception& e) {
                setError(QString::fromUtf8(e.what()));
                finishCollectionStep(false);
            }
        });
        return;
    }

    // 2. The piece: which sets is it part of? Then that set's English name.
    const library::WorkLink link = step.link;
    online_->getJson(QStringLiteral("musicbrainz"), mbUrl(mb::workPath(link.mbid)), kWorkTtl,
                     [this, generation, link](const OnlineClient::Reply& reply) {
        if (generation != collectionsGeneration_) return;
        if (!reply.ok) {
            finishCollectionStep(false);
            return;
        }
        const auto piece = mb::parseWork(reply.body.toStdString());
        const auto collection = piece ? mb::chooseCollection(piece->parents) : std::nullopt;
        auto store = [this, link](const std::string& mbid, const std::string& title) {
            try {
                library::WorkLink done = link;
                done.collectionMbid = mbid;
                done.collectionTitle = title;
                done.checked = true;
                library::storeWorkLink(library_->db(), done);
            } catch (const std::exception& e) {
                setError(QString::fromUtf8(e.what()));
            }
        };
        if (!collection) {
            store({}, {});
            finishCollectionStep(false);
            return;
        }
        const QString cid = fromUtf8(collection->id);
        if (collectionTitles_.contains(cid)) {
            store(collection->id, utf8(collectionTitles_.value(cid)));
            finishCollectionStep(true);
            return;
        }
        online_->getJson(QStringLiteral("musicbrainz"), mbUrl(mb::workPath(collection->id)), kWorkTtl,
                         [this, generation, store, collection = *collection, cid](const OnlineClient::Reply& r2) {
            if (generation != collectionsGeneration_) return;
            std::string title = collection.title;
            if (r2.ok) {
                if (const auto w = mb::parseWork(r2.body.toStdString())) title = w->englishTitle.empty() ? w->title : w->englishTitle;
            }
            collectionTitles_.insert(cid, fromUtf8(title));
            store(collection.id, title);
            finishCollectionStep(true);
        });
    });
}

// ---- composers -------------------------------------------------------------------------------------------------------

QVariantList LibraryController::albumsWithoutComposer() {
    QVariantList out;
    if (!library_) return out;
    try {
        auto& db = library_->db();
        auto art = db.prepare(
            "SELECT COALESCE(o.image_hash, a.art_hash, '') FROM albums a "
            "LEFT JOIN image_overrides o ON o.kind = 'album' AND o.ref_id = a.id WHERE a.id = ?1");
        for (const auto& a : library::albumsWithoutComposer(db)) {
            art.bind(1, a.albumId);
            const QString hash = art.step() ? fromUtf8(art.getText(0)) : QString();
            art.reset();
            out << map({{"albumId", static_cast<qlonglong>(a.albumId)},
                        {"title", fromUtf8(a.title)},
                        {"artist", fromUtf8(a.albumArtist)},
                        {"artHash", hash},
                        {"tracks", a.tracks},
                        {"works", a.works}});
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

QVariantList LibraryController::composerSuggestions(qlonglong albumId) {
    QVariantList out;
    if (!library_) return out;
    try {
        for (const auto& s : library::suggestComposers(library_->db(), albumId)) {
            out << map({{"name", fromUtf8(s.name)}, {"reason", fromUtf8(s.reason)}, {"detail", fromUtf8(s.detail)}});
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

void LibraryController::askComposerOnline(qlonglong albumId) {
    const int token = ++composerToken_;
    if (!library_ || !online_) {
        emit composerFound(albumId, {}, {}, tr("The library is not available."));
        return;
    }
    library::LibraryAlbum album;
    try {
        album = library::loadAlbum(library_->db(), albumId);
    } catch (const std::exception& e) {
        emit composerFound(albumId, {}, {}, QString::fromUtf8(e.what()));
        return;
    }
    if (album.tracks.empty()) {
        emit composerFound(albumId, {}, {}, tr("This album has no tracks right now."));
        return;
    }
    const QUrl url = mbUrl(mb::searchPath(mb::searchQuery(album.title, album.albumArtist), 10));
    busy(+1);
    online_->getJson(QStringLiteral("musicbrainz"), url, kSearchTtl, [this, token, albumId, album](const OnlineClient::Reply& reply) {
        busy(-1);
        if (token != composerToken_) return;
        if (!reply.ok) {
            emit composerFound(albumId, {}, {}, reply.error);
            return;
        }
        auto hits = mb::parseSearch(reply.body.toStdString());
        const library::Release* best = nullptr;
        double bestRank = 0;
        for (const auto& h : hits) {
            const double r = library::rankRelease(album, h);
            if (r > bestRank) {
                bestRank = r;
                best = &h;
            }
        }
        if (best == nullptr || bestRank < 0.6) {
            emit composerFound(albumId, {}, {}, tr("MusicBrainz has no release that clearly matches this album."));
            return;
        }
        busy(+1);
        online_->getJson(QStringLiteral("musicbrainz"), mbUrl(mb::releasePath(best->id)), kReleaseTtl,
                         [this, token, albumId, album](const OnlineClient::Reply& r2) {
            busy(-1);
            if (token != composerToken_) return;
            if (!r2.ok) {
                emit composerFound(albumId, {}, {}, r2.error);
                return;
            }
            const auto release = mb::parseRelease(r2.body.toStdString());
            if (!release) {
                emit composerFound(albumId, {}, {}, tr("MusicBrainz sent no track list for that release."));
                return;
            }
            const auto alignment = library::alignTracks(album, *release);
            std::map<std::string, int> counts;
            std::vector<std::string> order;
            for (const int j : alignment.releaseIndex) {
                if (j < 0) continue;
                const std::string c = core::trimText(release->tracks[static_cast<std::size_t>(j)].composer);
                if (c.empty()) continue;
                if (counts[c]++ == 0) order.push_back(c);
            }
            std::stable_sort(order.begin(), order.end(), [&](const std::string& a, const std::string& b) { return counts[a] > counts[b]; });
            QVariantList out;
            for (const auto& c : order) out << map({{"name", fromUtf8(c)}, {"tracks", counts[c]}});
            emit composerFound(albumId, out, fromUtf8(release->title),
                               out.isEmpty() ? tr("MusicBrainz knows the album but not its composer.") : QString());
        });
    });
}

QVariantMap LibraryController::applyComposer(qlonglong albumId, const QString& name) {
    if (!metadataAllowed()) {
        return map({{"ok", false}, {"message", errorText_}, {"albumId", albumId}});
    }
    if (name.trimmed().isEmpty()) {
        return map({{"ok", false}, {"message", tr("Choose a composer first.")}, {"albumId", albumId}});
    }
    try {
        std::vector<library::OverrideChange> changes;
        {
            auto s = library_->db().prepare("SELECT id FROM v_tracks WHERE album_id = ?1 AND missing_since IS NULL AND composer = ''");
            s.bind(1, static_cast<std::int64_t>(albumId));
            while (s.step()) changes.push_back({s.getInt(0), "composer", utf8(name.trimmed())});
        }
        const auto out = overridesStore_->apply(changes, "manual");
        if (out.written + out.removed > 0) dataChanged();
        return editResult(out, albumId, tr("Composer set on %1 tracks.").arg(out.written));
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return map({{"ok", false}, {"message", QString::fromUtf8(e.what())}, {"albumId", albumId}});
    }
}

}  // namespace mp::app
