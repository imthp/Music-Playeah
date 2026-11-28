// Milestone 7a: the part of LibraryController behind "Fix metadata", manual edits, album tags and cover changes.
// Corrections go through core::library::Overrides (stored in the database, files untouched, D18); MusicBrainz and the
// Cover Art Archive are asked through OnlineClient (one request a second, answers cached). UI thread only.

#include "library_controller.hpp"

#include <QDateTime>
#include <QDir>
#include <QRegularExpression>
#include <QSettings>
#include <QFile>
#include <QImage>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <exception>
#include <memory>
#include <set>

#include "art_provider.hpp"
#include "core/library/art.hpp"
#include "core/library/artist_split.hpp"
#include "core/library/discogs.hpp"
#include "core/library/musicbrainz.hpp"
#include "core/library/work_edits.hpp"
#include "core/text.hpp"
#include "library_util.hpp"

namespace mp::app {

namespace library = core::library;
namespace mb = core::library::musicbrainz;
namespace dg = core::library::discogs;

namespace {

constexpr qint64 kSearchTtl = 24 * 3600;           // a search the user repeats within a day costs nothing
constexpr qint64 kReleaseTtl = 30LL * 24 * 3600;    // a release changes rarely
constexpr qint64 kCoverListTtl = 7LL * 24 * 3600;
constexpr qint64 kMaxCoverBytes = 25LL * 1024 * 1024;

std::string utf8(const QString& s) { return s.toUtf8().toStdString(); }

QString fieldLabel(const std::string& field) {
    if (field == "album") return QObject::tr("Album");
    if (field == "album_artist") return QObject::tr("Album artist");
    if (field == "year") return QObject::tr("Year");
    if (field == "genre") return QObject::tr("Genre");
    if (field == "title") return QObject::tr("Title");
    if (field == "artist") return QObject::tr("Artist");
    if (field == "composer") return QObject::tr("Composer");
    if (field == "disc_no") return QObject::tr("Disc");
    if (field == "track_no") return QObject::tr("Track");
    if (field == "credits") return QObject::tr("Performers");
    return fromUtf8(field);
}

QString numberOrEmpty(int n) { return n > 0 ? QString::number(n) : QString(); }

// The tags of one album that the album form edits (the same value on every track, or `mixed`).
struct Common {
    std::string value;
    bool mixed = false;
};

Common commonValue(library::Database& db, std::int64_t albumId, const char* column) {
    Common c;
    auto s = db.prepare(std::string("SELECT COUNT(DISTINCT ") + column + "), MIN(" + column +
                        ") FROM v_tracks WHERE album_id = ?1 AND missing_since IS NULL");
    s.bind(1, albumId);
    if (s.step()) {
        c.mixed = s.getInt(0) > 1;
        c.value = c.mixed ? std::string() : s.getText(1);
    }
    return c;
}

std::string cleanTag(const QString& tag) {
    QString t = tag;
    t.replace(QLatin1Char(','), QLatin1Char(' '));  // ", " separates tags in the lists QML gets
    const std::string folded = core::normalizeText(utf8(t));
    return folded.size() > 40 ? folded.substr(0, 40) : folded;
}

// Where the images the user chose live; the art provider looks there for hashes it finds no album source for.
QString coverFileName(const std::string& hash, const std::string& ext) { return fromUtf8(hash + "." + ext); }

bool allowedCoverHost(const QUrl& url) {
    if (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http")) {
        return false;
    }
    const QString host = url.host().toLower();
    return host == QLatin1String("coverartarchive.org") || host.endsWith(QLatin1String(".coverartarchive.org")) ||
           host == QLatin1String("archive.org") || host.endsWith(QLatin1String(".archive.org")) ||
           host == QLatin1String("i.discogs.com") || host == QLatin1String("img.discogs.com");
}

QString https(QString url) {
    if (url.startsWith(QLatin1String("http://"))) {
        url.replace(0, 4, QStringLiteral("https"));
    }
    return url;
}

}  // namespace

QString LibraryController::coversFolder() { return ArtProvider::coversFolder(); }

bool LibraryController::metadataAllowed() {
    if (!library_) {
        return false;
    }
    if (scanning_) {
        setError(tr("Wait for the running scan to finish first."));
        return false;
    }
    return true;
}

void LibraryController::dataChanged() {
    refreshCounts();  // bumps `revision` (pages reload, the search index and the covers' thumbnails are made again) and reloads likes
}

void LibraryController::busy(int delta) {
    const bool before = metadataBusy_ > 0;
    metadataBusy_ = std::max(0, metadataBusy_ + delta);
    if (before != (metadataBusy_ > 0)) {
        emit metadataBusyChanged();
    }
}

QVariantMap LibraryController::editResult(const library::OverrideOutcome& out, qlonglong albumId, const QString& what) {
    qlonglong newAlbum = albumId;
    // The album may have merged into another one (its new name already existed): follow its first track.
    try {
        auto s = library_->db().prepare("SELECT album_id FROM tracks WHERE id = (SELECT MIN(id) FROM tracks WHERE album_id = ?1)");
        s.bind(1, static_cast<std::int64_t>(albumId));
        if (!s.step()) {
            newAlbum = 0;  // no track left in it: the caller works out where they went
        }
    } catch (const std::exception&) {
    }
    QString message;
    if (out.written + out.removed == 0) {
        message = out.rejected > 0 ? tr("Nothing was saved: %1 values were not valid.").arg(out.rejected) : tr("Nothing to change.");
    } else {
        message = what;
    }
    return map({{"ok", out.rejected == 0},
                {"written", out.written},
                {"removed", out.removed},
                {"rejected", out.rejected},
                {"albumId", newAlbum},
                {"message", message}});
}

// ---- what has been corrected ----------------------------------------------------------------------------------------

QVariantMap LibraryController::albumCorrections(qlonglong albumId) {
    QVariantMap out;
    if (!library_) {
        return out;
    }
    try {
        const auto c = overridesStore_->album(albumId);
        const bool cover = library_->db().scalarInt("SELECT COUNT(*) FROM image_overrides WHERE kind = 'album' AND ref_id = " +
                                                    std::to_string(albumId)) > 0;
        out = map({{"tracks", c.tracks},
                   {"correctedTracks", c.correctedTracks},
                   {"corrections", c.corrections},
                   {"source", fromUtf8(c.source)},
                   {"sourceId", fromUtf8(c.sourceId)},
                   {"hasCoverOverride", cover}});
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

QVariantMap LibraryController::albumFields(qlonglong albumId) {
    QVariantMap out;
    if (!library_) {
        return out;
    }
    try {
        auto& db = library_->db();
        auto put = [&](const char* key, const Common& c) {
            out.insert(QString::fromLatin1(key), map({{"value", fromUtf8(c.value)}, {"mixed", c.mixed}}));
        };
        put("album", commonValue(db, albumId, "album"));
        put("genre", commonValue(db, albumId, "genre"));
        put("composer", commonValue(db, albumId, "composer"));
        Common y = commonValue(db, albumId, "year");
        if (y.value == "0") {
            y.value.clear();
        }
        put("year", y);
        // The album's artist is the one the album carries (derived from the tracks when no tag says it, D29).
        auto s = db.prepare("SELECT album_artist FROM albums WHERE id = ?1");
        s.bind(1, static_cast<std::int64_t>(albumId));
        Common artist;
        if (s.step()) {
            artist.value = s.getText(0);
        }
        put("album_artist", artist);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

QVariantMap LibraryController::correctedFields(qlonglong albumId) {
    QVariantMap out;
    if (!library_) {
        return out;
    }
    try {
        auto s = library_->db().prepare(
            "SELECT o.track_id, o.field FROM tag_overrides o JOIN tracks t ON t.id = o.track_id WHERE t.album_id = ?1 "
            "ORDER BY o.track_id, o.field");
        s.bind(1, static_cast<std::int64_t>(albumId));
        while (s.step()) {
            const QString key = QString::number(s.getInt(0));
            QStringList fields = out.value(key).toStringList();
            fields << fromUtf8(s.getText(1));
            out.insert(key, fields);
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

// ---- manual edits -----------------------------------------------------------------------------------------------------

QVariantMap LibraryController::saveAlbumEdits(qlonglong albumId, const QVariantMap& albumValues, const QVariantList& trackEdits) {
    if (!metadataAllowed()) {
        return map({{"ok", false}, {"message", errorText_}, {"albumId", albumId}});
    }
    try {
        // Album fields reach every existing track of the album.
        std::vector<std::int64_t> trackIds;
        {
            auto s = library_->db().prepare("SELECT id FROM tracks WHERE album_id = ?1 AND missing_since IS NULL ORDER BY id");
            s.bind(1, static_cast<std::int64_t>(albumId));
            while (s.step()) {
                trackIds.push_back(s.getInt(0));
            }
        }
        std::vector<library::OverrideChange> changes;
        for (auto it = albumValues.cbegin(); it != albumValues.cend(); ++it) {
            const std::string field = utf8(it.key());
            if (!library::isOverridableField(field)) {
                continue;
            }
            for (const std::int64_t id : trackIds) {
                changes.push_back({id, field, utf8(it.value().toString())});
            }
        }
        // Single tracks come after, so a track's own edit wins over the album-wide value for the same field.
        const std::set<std::int64_t> inAlbum(trackIds.begin(), trackIds.end());
        for (const QVariant& v : trackEdits) {
            const QVariantMap edit = v.toMap();
            const std::int64_t id = edit.value(QStringLiteral("id")).toLongLong();
            if (inAlbum.count(id) == 0) {
                continue;
            }
            for (auto it = edit.cbegin(); it != edit.cend(); ++it) {
                if (it.key() == QLatin1String("id") || !library::isOverridableField(utf8(it.key()))) {
                    continue;
                }
                changes.push_back({id, utf8(it.key()), utf8(it.value().toString())});
            }
        }
        const auto out = overridesStore_->apply(changes, "manual");
        if (out.written + out.removed > 0) {
            dataChanged();
        }
        fix_.valid = false;  // the album changed under any open preview
        QVariantMap result = editResult(out, albumId, tr("Saved."));
        if (result.value(QStringLiteral("albumId")).toLongLong() == 0 && !trackIds.empty()) {
            auto s = library_->db().prepare("SELECT album_id FROM tracks WHERE id = ?1");
            s.bind(1, trackIds.front());
            if (s.step()) {
                result.insert(QStringLiteral("albumId"), static_cast<qlonglong>(s.getInt(0)));
            }
        }
        return result;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return map({{"ok", false}, {"message", QString::fromUtf8(e.what())}, {"albumId", albumId}});
    }
}

bool LibraryController::revertAlbumCorrections(qlonglong albumId) {
    if (!metadataAllowed()) {
        return false;
    }
    try {
        if (overridesStore_->revertAlbum(albumId) > 0) {
            fix_.valid = false;
            dataChanged();
        }
        return true;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

bool LibraryController::revertTrackCorrections(qlonglong trackId) {
    if (!metadataAllowed()) {
        return false;
    }
    try {
        if (overridesStore_->revertTrack(trackId) > 0) {
            fix_.valid = false;
            dataChanged();
        }
        return true;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

// ---- MusicBrainz ----------------------------------------------------------------------------------------------------

void LibraryController::searchReleases(qlonglong albumId, const QString& albumTitle, const QString& artist, const QString& source) {
    const int token = ++searchToken_;
    if (!library_ || !online_) {
        emit releasesFound(albumId, {}, tr("The library is not available."));
        return;
    }
    if (albumTitle.trimmed().isEmpty()) {
        emit releasesFound(albumId, {}, tr("Type an album title to search for."));
        return;
    }
    const bool discogs = source == QLatin1String("discogs");
    if (discogs && discogsToken().isEmpty()) {
        emit releasesFound(albumId, {}, tr("Paste your Discogs token first (discogs.com → Settings → Developers)."));
        return;
    }
    runReleaseSearch(albumId, albumTitle, artist, discogs ? QStringLiteral("discogs") : QStringLiteral("musicbrainz"), token);
}

// One search; when title + artist find nothing, the title alone is tried once (the artist may be credited differently).
void LibraryController::runReleaseSearch(qlonglong albumId, const QString& albumTitle, const QString& artist, const QString& source,
                                         int token) {
    const bool discogs = source == QLatin1String("discogs");
    QUrl url;
    OnlineClient::Headers headers;
    if (discogs) {
        url = QUrl(QString::fromLatin1(dg::kHost) + QString::fromStdString(dg::searchPath(utf8(albumTitle), utf8(artist), 15)));
        headers = discogsHeaders();
    } else {
        const std::string query = mb::searchQuery(utf8(albumTitle), utf8(artist));
        url = QUrl(QStringLiteral("https://musicbrainz.org") + QString::fromStdString(mb::searchPath(query, 15)));
    }
    busy(+1);
    online_->getJson(source, url, kSearchTtl, [this, token, albumId, albumTitle, artist, source, discogs](const OnlineClient::Reply& reply) {
        busy(-1);
        if (token != searchToken_) {
            return;  // the dialog asked again (or closed) meanwhile
        }
        if (!reply.ok) {
            emit releasesFound(albumId, {}, reply.error);
            return;
        }
        try {
            auto hits = discogs ? dg::parseSearch(reply.body.toStdString()) : mb::parseSearch(reply.body.toStdString());
            if (hits.empty() && !artist.trimmed().isEmpty()) {
                runReleaseSearch(albumId, albumTitle, QString(), source, token);
                return;
            }
            const library::LibraryAlbum album = library::loadAlbum(library_->db(), albumId);
            std::vector<std::pair<double, library::Release>> ranked;
            for (auto& h : hits) {
                const double r = library::rankRelease(album, h);
                ranked.emplace_back(r, std::move(h));
            }
            std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            QVariantList out;
            bool first = true;
            for (const auto& [rank, r] : ranked) {
                out << map({{"id", fromUtf8(r.id)},
                            {"source", source},
                            {"title", fromUtf8(r.title)},
                            {"artist", fromUtf8(r.artist)},
                            {"year", r.year},
                            {"country", fromUtf8(r.country)},
                            {"label", fromUtf8(r.label)},
                            {"format", fromUtf8(r.format)},
                            {"trackCount", r.trackCount},
                            {"match", static_cast<int>(std::lround(std::min(1.0, rank) * 100))},
                            // Discogs gives no track count in a search: its "best" needs a little less.
                            {"best", first && rank >= (discogs ? 0.65 : 0.75)}});
                first = false;
            }
            const QString none = discogs ? tr("Discogs found nothing. Try fewer or different words, or leave the artist empty.")
                                         : tr("MusicBrainz found nothing. Try fewer or different words, or leave the artist empty.");
            emit releasesFound(albumId, out, out.isEmpty() ? none : QString());
        } catch (const std::exception& e) {
            emit releasesFound(albumId, {}, QString::fromUtf8(e.what()));
        }
    }, headers);
}

void LibraryController::previewRelease(qlonglong albumId, const QString& releaseId, const QString& source) {
    const int token = ++searchToken_;
    if (!library_ || !online_) {
        emit releasePreview(albumId, {}, tr("The library is not available."));
        return;
    }
    const bool discogs = source == QLatin1String("discogs");
    if (discogs ? !dg::isReleaseId(utf8(releaseId)) : !mb::isMbid(utf8(releaseId))) {
        emit releasePreview(albumId, {}, discogs ? tr("That is not a Discogs release.") : tr("That is not a MusicBrainz release."));
        return;
    }
    if (discogs && discogsToken().isEmpty()) {
        emit releasePreview(albumId, {}, tr("Paste your Discogs token first (discogs.com → Settings → Developers)."));
        return;
    }
    const QUrl url = discogs ? QUrl(QString::fromLatin1(dg::kHost) + QString::fromStdString(dg::releasePath(utf8(releaseId))))
                             : QUrl(QStringLiteral("https://musicbrainz.org") + QString::fromStdString(mb::releasePath(utf8(releaseId))));
    busy(+1);
    online_->getJson(discogs ? QStringLiteral("discogs") : QStringLiteral("musicbrainz"), url, kReleaseTtl,
                     [this, token, albumId, discogs](const OnlineClient::Reply& reply) {
        busy(-1);
        if (token != searchToken_) {
            return;
        }
        if (!reply.ok) {
            emit releasePreview(albumId, {}, reply.error);
            return;
        }
        try {
            auto release = discogs ? dg::parseRelease(reply.body.toStdString()) : mb::parseRelease(reply.body.toStdString());
            if (!release || release->tracks.empty()) {
                emit releasePreview(albumId, {}, discogs ? tr("Discogs sent no track list for that release.")
                                                         : tr("MusicBrainz sent no track list for that release."));
                return;
            }
            FixSession session;
            session.albumId = albumId;
            session.album = library::loadAlbum(library_->db(), albumId);
            session.release = std::move(*release);
            session.alignment = library::alignTracks(session.album, session.release);
            session.diff = library::buildDiff(session.album, session.release, session.alignment);
            session.valid = true;

            std::map<std::int64_t, const library::LibraryTrack*> byId;
            std::map<std::int64_t, int> releaseMs;  // library track id -> length of its partner on the release
            for (std::size_t i = 0; i < session.album.tracks.size(); ++i) {
                const auto& t = session.album.tracks[i];
                byId[t.id] = &t;
                const int j = i < session.alignment.releaseIndex.size() ? session.alignment.releaseIndex[i] : -1;
                if (j >= 0 && j < static_cast<int>(session.release.tracks.size())) {
                    releaseMs[t.id] = session.release.tracks[static_cast<std::size_t>(j)].lengthMs;
                }
            }
            QVariantList rows;
            for (int i = 0; i < static_cast<int>(session.diff.rows.size()); ++i) {
                const auto& row = session.diff.rows[static_cast<std::size_t>(i)];
                QString track;
                int libraryLength = 0;
                int releaseLength = 0;
                if (row.scope == library::DiffRow::Scope::Track) {
                    if (const auto it = byId.find(row.trackId); it != byId.end()) {
                        const auto* t = it->second;
                        track = (t->number > 0 ? QString::number(t->number) + QStringLiteral(" · ") : QString()) + fromUtf8(t->title);
                        libraryLength = t->durationMs;
                    }
                    if (const auto it = releaseMs.find(row.trackId); it != releaseMs.end()) {
                        releaseLength = it->second;
                    }
                }
                rows << map({{"index", i},
                             {"scope", row.scope == library::DiffRow::Scope::Album ? QStringLiteral("album") : QStringLiteral("track")},
                             {"trackId", static_cast<qlonglong>(row.trackId)},
                             {"track", track},
                             {"lengthMs", libraryLength},
                             {"releaseLengthMs", releaseLength},
                             {"field", fromUtf8(row.field)},
                             {"label", fieldLabel(row.field)},
                             {"current", fromUtf8(row.current)},
                             {"proposed", fromUtf8(row.proposed)},
                             {"fromPerformers", row.fromPerformers},
                             {"selected", row.selected}});
            }
            QVariantList unmatched;
            for (const std::int64_t id : session.diff.unmatchedTracks) {
                if (const auto it = byId.find(id); it != byId.end()) {
                    unmatched << map({{"id", static_cast<qlonglong>(id)}, {"title", fromUtf8(it->second->title)}});
                }
            }
            const QString cover = discogs ? https(fromUtf8(session.release.coverUrl)) : fromUtf8(mb::coverFrontUrl(session.release.id, 500));
            const QVariantMap preview = map({{"releaseId", fromUtf8(session.release.id)},
                                             {"source", discogs ? QStringLiteral("discogs") : QStringLiteral("musicbrainz")},
                                             {"title", fromUtf8(session.release.title)},
                                             {"artist", fromUtf8(session.release.artist)},
                                             {"year", session.release.year},
                                             {"trackCount", static_cast<int>(session.release.tracks.size())},
                                             {"libraryTracks", static_cast<int>(session.album.tracks.size())},
                                             {"confidence", static_cast<int>(std::lround(std::min(1.0, session.alignment.confidence) * 100))},
                                             {"rows", rows},
                                             {"unmatched", unmatched},
                                             {"unmatchedRelease", session.diff.unmatchedReleaseTracks},
                                             {"coverUrl", cover}});
            fix_ = std::move(session);
            emit releasePreview(albumId, preview, QString());
        } catch (const std::exception& e) {
            emit releasePreview(albumId, {}, QString::fromUtf8(e.what()));
        }
    });
}

QVariantMap LibraryController::applyRelease(qlonglong albumId, const QVariantList& rowIndexes, bool withCover) {
    if (!metadataAllowed()) {
        return map({{"ok", false}, {"message", errorText_}, {"albumId", albumId}});
    }
    if (!fix_.valid || fix_.albumId != albumId) {
        return map({{"ok", false}, {"message", tr("Look at the release again first.")}, {"albumId", albumId}});
    }
    try {
        std::vector<int> selected;
        bool creditsChosen = false;
        std::set<std::string> artistTexts;  // artist values applied: their split rules come along (D79)
        for (const QVariant& v : rowIndexes) {
            const int i = v.toInt();
            selected.push_back(i);
            if (i >= 0 && i < static_cast<int>(fix_.diff.rows.size())) {
                const auto& row = fix_.diff.rows[static_cast<std::size_t>(i)];
                if (row.field == "credits") creditsChosen = true;
                if (row.field == "artist" || row.field == "album_artist") artistTexts.insert(core::normalizeText(row.proposed));
            }
        }
        // The session is invalid after this call; keep what the steps below need.
        const library::Release release = fix_.release;
        const library::LibraryAlbum before = fix_.album;
        const library::Alignment alignment = fix_.alignment;
        const std::string source = release.source.empty() ? std::string("musicbrainz") : release.source;
        const std::string releaseId = release.id;
        const auto changes = library::toChanges(before, fix_.diff, selected);
        fix_.valid = false;  // the album is different now

        // Artist rules first: they are read when the albums are made again below.
        for (const auto& split : library::artistSplits(release)) {
            if (artistTexts.count(core::normalizeText(split.text)) > 0) {
                library::setArtistSplit(library_->db(), split.text, split.parts, source);
            }
        }
        auto out = overridesStore_->apply(changes, source, releaseId);
        int creditTracks = 0;
        if (creditsChosen) {
            std::vector<std::pair<std::int64_t, std::vector<library::ReleaseCredit>>> credits;
            for (auto& c : library::creditChanges(before, release, alignment)) credits.emplace_back(c.trackId, std::move(c.credits));
            creditTracks = overridesStore_->applyCredits(credits, source, releaseId);
            out.written += creditTracks;
        }
        if (out.written + out.removed > 0) {
            dataChanged();
        }
        QVariantMap result = editResult(out, albumId, tr("Applied."));
        qlonglong newAlbum = result.value(QStringLiteral("albumId")).toLongLong();
        if (newAlbum == 0 && !before.tracks.empty()) {
            auto s = library_->db().prepare("SELECT album_id FROM tracks WHERE id = ?1");
            s.bind(1, static_cast<std::int64_t>(before.tracks.front().id));
            if (s.step()) {
                newAlbum = s.getInt(0);
                result.insert(QStringLiteral("albumId"), newAlbum);
            }
        }
        if (withCover && newAlbum > 0) {
            const QString cover = source == "discogs" ? https(fromUtf8(release.coverUrl)) : QString::fromStdString(mb::coverFrontUrl(releaseId, 1200));
            if (!cover.isEmpty()) setAlbumCoverFromUrl(newAlbum, cover);
        }
        // MusicBrainz knows which work each recording is: remember it, and look up the collections (D81).
        if (source == "musicbrainz" && newAlbum > 0) {
            linkWorksFromRelease(newAlbum, release);
        }
        return result;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return map({{"ok", false}, {"message", QString::fromUtf8(e.what())}, {"albumId", albumId}});
    }
}

// ---- Discogs token ---------------------------------------------------------------------------------------------------

QString LibraryController::discogsToken() const {
    return QSettings().value(QStringLiteral("metadata/discogsToken")).toString().trimmed();
}

OnlineClient::Headers LibraryController::discogsHeaders() const {
    return {{QByteArrayLiteral("Authorization"), QByteArrayLiteral("Discogs token=") + discogsToken().toUtf8()}};
}

void LibraryController::setDiscogsToken(const QString& token) {
    QString clean = token.trimmed();
    // A token is letters and digits; anything else (spaces, a pasted "token=" prefix) is not sent.
    if (clean.startsWith(QLatin1String("token="), Qt::CaseInsensitive)) clean = clean.mid(6);
    clean.remove(QRegularExpression(QStringLiteral("[^A-Za-z0-9]")));
    QSettings settings;
    if (clean.isEmpty()) {
        settings.remove(QStringLiteral("metadata/discogsToken"));
    } else {
        settings.setValue(QStringLiteral("metadata/discogsToken"), clean);
    }
    emit discogsChanged();
}

// ---- tags ---------------------------------------------------------------------------------------------------------------

QStringList LibraryController::userTags(qlonglong albumId) {
    QStringList out;
    if (!library_) {
        return out;
    }
    try {
        auto s = library_->db().prepare("SELECT tag FROM album_tags WHERE album_id = ?1 AND kind = 'user' ORDER BY tag");
        s.bind(1, static_cast<std::int64_t>(albumId));
        while (s.step()) {
            out << fromUtf8(s.getText(0));
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

QStringList LibraryController::allUserTags() {
    QStringList out;
    if (!library_) {
        return out;
    }
    try {
        auto s = library_->db().prepare(
            "SELECT tag FROM album_tags WHERE kind = 'user' GROUP BY tag ORDER BY COUNT(*) DESC, tag LIMIT 50");
        while (s.step()) {
            out << fromUtf8(s.getText(0));
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

bool LibraryController::addUserTag(qlonglong albumId, const QString& tag) {
    if (!library_) {
        return false;
    }
    const std::string clean = cleanTag(tag);
    if (clean.empty()) {
        return false;
    }
    try {
        auto s = library_->db().prepare("INSERT OR IGNORE INTO album_tags(album_id, tag, kind, source) VALUES (?1, ?2, 'user', 'user')");
        s.bind(1, static_cast<std::int64_t>(albumId)).bind(2, clean);
        s.run();
        dataChanged();
        return true;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

bool LibraryController::removeUserTag(qlonglong albumId, const QString& tag) {
    if (!library_) {
        return false;
    }
    try {
        auto s = library_->db().prepare("DELETE FROM album_tags WHERE album_id = ?1 AND tag = ?2 AND kind = 'user'");
        s.bind(1, static_cast<std::int64_t>(albumId)).bind(2, cleanTag(tag));
        s.run();
        dataChanged();
        return true;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

// ---- covers -------------------------------------------------------------------------------------------------------------

// Checks that the bytes are a picture, copies them to covers/<hash>.<ext> and makes them the album's cover.
QVariantMap LibraryController::storeCover(qlonglong albumId, const QByteArray& bytes, const char* source) {
    return storeImage("album", albumId, bytes, source);
}

// Checks that the bytes are a picture, copies them to covers/<hash>.<ext> and records them for an album or an artist.
QVariantMap LibraryController::storeImage(const char* kind, qlonglong refId, const QByteArray& bytes, const char* source) {
    const bool album = std::string_view(kind) == "album";
    if (bytes.isEmpty() || bytes.size() > kMaxCoverBytes) {
        return map({{"ok", false}, {"message", tr("That file is empty or too large for a cover (25 MB at most).")}});
    }
    const QImage image = QImage::fromData(bytes);
    if (image.isNull() || image.width() < 64 || image.height() < 64) {
        return map({{"ok", false}, {"message", tr("That is not a picture the app can read, or it is too small.")}});
    }
    const library::Bytes raw(reinterpret_cast<const std::uint8_t*>(bytes.constData()),
                             reinterpret_cast<const std::uint8_t*>(bytes.constData()) + bytes.size());
    const std::string hash = library::hashImage(raw);
    std::string ext = library::imageExtension(raw);
    if (ext.empty()) {
        ext = "img";
    }
    QDir().mkpath(coversFolder());
    const QString path = QDir(coversFolder()).filePath(coverFileName(hash, ext));
    if (!QFile::exists(path)) {
        QSaveFile out(path);
        if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
            return map({{"ok", false}, {"message", tr("Could not save the cover in the app's data folder.")}});
        }
    }
    auto s = library_->db().prepare(
        "INSERT INTO image_overrides(kind, ref_id, image_hash, source, updated_at) VALUES (?5, ?1, ?2, ?3, ?4) "
        "ON CONFLICT(kind, ref_id) DO UPDATE SET image_hash = excluded.image_hash, source = excluded.source, updated_at = excluded.updated_at");
    s.bind(1, static_cast<std::int64_t>(refId)).bind(2, hash).bind(3, source).bind(4, QDateTime::currentSecsSinceEpoch()).bind(5, kind);
    s.run();
    dataChanged();
    return map({{"ok", true}, {"message", album ? tr("Cover changed.") : tr("Photo changed.")}, {"hash", fromUtf8(hash)}});
}

QVariantMap LibraryController::setAlbumCoverFromFile(qlonglong albumId, const QUrl& file) {
    if (!library_) {
        return map({{"ok", false}, {"message", tr("The library is not available.")}});
    }
    try {
        QFile f(file.toLocalFile());
        if (!f.open(QIODevice::ReadOnly)) {
            return map({{"ok", false}, {"message", tr("Could not open that file.")}});
        }
        if (f.size() > kMaxCoverBytes) {
            return map({{"ok", false}, {"message", tr("That file is too large for a cover (25 MB at most).")}});
        }
        return storeCover(albumId, f.readAll(), "file");
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return map({{"ok", false}, {"message", QString::fromUtf8(e.what())}});
    }
}

void LibraryController::setAlbumCoverFromUrl(qlonglong albumId, const QString& urlText) {
    const QUrl url(https(urlText));
    if (!library_ || !online_ || !allowedCoverHost(url)) {
        emit coverChanged(albumId, false, tr("That address is not one the app downloads covers from."));
        return;
    }
    busy(+1);
    online_->getBytes(QStringLiteral("coverartarchive"), url, [this, albumId](const OnlineClient::Reply& reply) {
        busy(-1);
        if (!reply.ok) {
            emit coverChanged(albumId, false, reply.error);
            return;
        }
        try {
            const QVariantMap r = storeCover(albumId, reply.body, "coverartarchive");
            emit coverChanged(albumId, r.value(QStringLiteral("ok")).toBool(), r.value(QStringLiteral("message")).toString());
        } catch (const std::exception& e) {
            emit coverChanged(albumId, false, QString::fromUtf8(e.what()));
        }
    });
}

void LibraryController::findCovers(qlonglong albumId) {
    const int token = ++searchToken_;
    if (!library_ || !online_) {
        emit coversFound(albumId, {}, tr("The library is not available."));
        return;
    }
    // Which releases to ask the archive about: the one the album was fixed with, else the best search results.
    auto askArchive = [this, token, albumId](std::vector<std::pair<std::string, std::string>> releases) {
        if (releases.empty()) {
            emit coversFound(albumId, {}, tr("No matching release found on MusicBrainz."));
            return;
        }
        struct Gather {
            QVariantList covers;
            int pending = 0;
        };
        auto gather = std::make_shared<Gather>();
        gather->pending = static_cast<int>(releases.size());
        for (const auto& [id, title] : releases) {
            busy(+1);
            const QUrl url(QString::fromStdString(mb::coverListUrl(id)));
            online_->getJson(QStringLiteral("coverartarchive"), url, kCoverListTtl,
                             [this, token, albumId, gather, id = id, title = title](const OnlineClient::Reply& reply) {
                busy(-1);
                if (token == searchToken_ && reply.ok) {  // a 404 just means that release has no cover
                    for (const auto& c : mb::parseCoverList(reply.body.toStdString())) {
                        if (gather->covers.size() >= 16) {
                            break;
                        }
                        gather->covers << map({{"url", https(fromUtf8(c.url))},
                                               {"thumbnail", https(fromUtf8(c.thumbnail.empty() ? c.url : c.thumbnail))},
                                               {"front", c.front},
                                               {"releaseId", fromUtf8(id)},
                                               {"releaseTitle", fromUtf8(title)}});
                    }
                }
                if (--gather->pending == 0 && token == searchToken_) {
                    emit coversFound(albumId, gather->covers,
                                     gather->covers.isEmpty() ? tr("The Cover Art Archive has no pictures for this album.") : QString());
                }
            });
        }
    };

    try {
        const auto corrections = overridesStore_->album(albumId);
        if (corrections.source == "musicbrainz" && mb::isMbid(corrections.sourceId)) {
            askArchive({{corrections.sourceId, std::string()}});
            return;
        }
        const library::LibraryAlbum album = library::loadAlbum(library_->db(), albumId);
        const QString query = QString::fromStdString(mb::searchQuery(album.title, album.albumArtist));
        const QUrl url(QStringLiteral("https://musicbrainz.org") + QString::fromStdString(mb::searchPath(query.toStdString(), 10)));
        busy(+1);
        online_->getJson(QStringLiteral("musicbrainz"), url, kSearchTtl,
                         [this, token, albumId, album, askArchive](const OnlineClient::Reply& reply) {
            busy(-1);
            if (token != searchToken_) {
                return;
            }
            if (!reply.ok) {
                emit coversFound(albumId, {}, reply.error);
                return;
            }
            auto hits = mb::parseSearch(reply.body.toStdString());
            std::vector<std::pair<double, library::Release>> ranked;
            for (auto& h : hits) {
                ranked.emplace_back(library::rankRelease(album, h), std::move(h));
            }
            std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            std::vector<std::pair<std::string, std::string>> top;
            for (const auto& [rank, r] : ranked) {
                if (top.size() < 3 && rank >= 0.5 && mb::isMbid(r.id)) {
                    top.emplace_back(r.id, r.title);
                }
            }
            askArchive(std::move(top));
        });
    } catch (const std::exception& e) {
        emit coversFound(albumId, {}, QString::fromUtf8(e.what()));
    }
}

bool LibraryController::clearAlbumCover(qlonglong albumId) {
    if (!library_) {
        return false;
    }
    try {
        auto s = library_->db().prepare("DELETE FROM image_overrides WHERE kind = 'album' AND ref_id = ?1");
        s.bind(1, static_cast<std::int64_t>(albumId));
        s.run();
        dataChanged();
        return true;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

}  // namespace mp::app
