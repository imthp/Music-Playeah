// Milestone 5: the part of LibraryController behind playlists (SPEC §6, D56). The core store (core/library/playlists.*)
// does the work; this file turns its rows into QML values and bumps `playlistsRevision` after every change.
// Everything runs on the UI thread, on the controller's own database connection.

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSaveFile>

#include <algorithm>
#include <exception>

#include "core/library/playlist_io.hpp"
#include "library_controller.hpp"
#include "library_util.hpp"

namespace mp::app {

namespace {

std::vector<std::int64_t> toIds(const QVariantList& list) {
    std::vector<std::int64_t> ids;
    for (const QVariant& v : list) {
        const qlonglong id = v.toLongLong();
        if (id > 0) {
            ids.push_back(id);
        }
    }
    return ids;
}

std::int64_t nowSeconds() { return QDateTime::currentSecsSinceEpoch(); }

}  // namespace

QVariantList LibraryController::playlists() {
    QVariantList out;
    if (!playlistsStore_) {
        return out;
    }
    try {
        for (const auto& p : playlistsStore_->all()) {
            out << map({{"id", static_cast<qlonglong>(p.id)},
                        {"name", fromUtf8(p.name)},
                        {"tracks", static_cast<qlonglong>(p.trackCount)}});
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

QVariantList LibraryController::playlistTracks(qlonglong id) {
    QVariantList out;
    if (!playlistsStore_) {
        return out;
    }
    try {
        const auto items = playlistsStore_->items(id);
        if (items.empty()) {
            return out;
        }
        QStringList ids;
        for (const auto& item : items) {
            ids << QString::number(static_cast<qlonglong>(item.trackId));
        }
        // One query for the distinct tracks; a track in the list twice is looked up once and used twice.
        const QVariantList rows = trackRows(QStringLiteral("t.id IN (") + ids.join(QLatin1Char(',')) + QStringLiteral(") AND ?1 = ?1 AND ?2 = ?2"),
                                            0, 0, QStringLiteral("t.id"));
        QHash<qlonglong, QVariantMap> byId;
        for (const QVariant& row : rows) {
            const QVariantMap m = row.toMap();
            byId.insert(m.value(QStringLiteral("id")).toLongLong(), m);
        }
        for (const auto& item : items) {
            const auto it = byId.constFind(static_cast<qlonglong>(item.trackId));
            if (it == byId.constEnd()) {
                continue;  // the file is missing: the row stays in the playlist, it is just not shown or played
            }
            QVariantMap m = it.value();
            m.insert(QStringLiteral("itemId"), static_cast<qlonglong>(item.itemId));
            m.insert(QStringLiteral("position"), static_cast<qlonglong>(item.position));
            out << m;
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

QVariantMap LibraryController::playlist(qlonglong id) {
    if (!playlistsStore_) {
        return {};
    }
    try {
        const auto info = playlistsStore_->get(id);
        if (!info) {
            return {};
        }
        const QVariantList rows = playlistTracks(id);
        qlonglong durationMs = 0;
        for (const QVariant& row : rows) {
            durationMs += row.toMap().value(QStringLiteral("durationMs")).toLongLong();
        }
        return map({{"id", static_cast<qlonglong>(info->id)},
                    {"name", fromUtf8(info->name)},
                    {"tracks", static_cast<int>(rows.size())},
                    {"unavailable", static_cast<int>(info->trackCount - rows.size())},
                    {"durationMs", durationMs},
                    {"createdAt", static_cast<qlonglong>(info->createdAt)},
                    {"updatedAt", static_cast<qlonglong>(info->updatedAt)}});
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return {};
    }
}

qlonglong LibraryController::createPlaylist(const QString& name, const QVariantList& trackIds) {
    if (!playlistsStore_) {
        return 0;
    }
    try {
        std::string chosen = name.trimmed().toUtf8().toStdString();
        if (chosen.empty()) {
            // "New playlist", "New playlist 2", ... the first one nobody has.
            QStringList taken;
            for (const auto& p : playlistsStore_->all()) {
                taken << fromUtf8(p.name);
            }
            QString candidate = QStringLiteral("New playlist");
            for (int n = 2; taken.contains(candidate, Qt::CaseInsensitive); ++n) {
                candidate = QStringLiteral("New playlist %1").arg(n);
            }
            chosen = candidate.toUtf8().toStdString();
        }
        const auto id = playlistsStore_->create(chosen, nowSeconds());
        const auto ids = toIds(trackIds);
        if (!ids.empty()) {
            playlistsStore_->add(id, ids, nowSeconds());
        }
        ++playlistsRevision_;
        emit playlistsChanged();
        return id;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return 0;
    }
}

bool LibraryController::renamePlaylist(qlonglong id, const QString& name) {
    if (!playlistsStore_) {
        return false;
    }
    try {
        const bool ok = playlistsStore_->rename(id, name.toUtf8().toStdString(), nowSeconds());
        if (ok) {
            ++playlistsRevision_;
            emit playlistsChanged();
        }
        return ok;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

bool LibraryController::deletePlaylist(qlonglong id) {
    if (!playlistsStore_) {
        return false;
    }
    try {
        const bool ok = playlistsStore_->remove(id);
        if (ok) {
            ++playlistsRevision_;
            emit playlistsChanged();
        }
        return ok;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

int LibraryController::addToPlaylist(qlonglong id, const QVariantList& trackIds) {
    if (!playlistsStore_) {
        return 0;
    }
    try {
        const int added = playlistsStore_->add(id, toIds(trackIds), nowSeconds());
        if (added > 0) {
            ++playlistsRevision_;
            emit playlistsChanged();
        }
        return added;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return 0;
    }
}

bool LibraryController::removeFromPlaylist(qlonglong id, qlonglong itemId) {
    if (!playlistsStore_) {
        return false;
    }
    try {
        const bool ok = playlistsStore_->removeItem(id, itemId, nowSeconds());
        if (ok) {
            ++playlistsRevision_;
            emit playlistsChanged();
        }
        return ok;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

bool LibraryController::movePlaylistItem(qlonglong id, qlonglong itemId, int toPosition) {
    if (!playlistsStore_) {
        return false;
    }
    try {
        const bool ok = playlistsStore_->moveItem(id, itemId, toPosition, nowSeconds());
        if (ok) {
            ++playlistsRevision_;
            emit playlistsChanged();
        }
        return ok;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

namespace {

QVariantMap failure(const QString& message) { return map({{"ok", false}, {"message", message}}); }

// "D:/Music/Lists" for the file D:\Music\Lists\mix.m3u8: the stored form (UTF-8, '/').
std::string folderOf(const QFileInfo& info) { return QDir::fromNativeSeparators(info.absolutePath()).toUtf8().toStdString(); }

#ifdef Q_OS_WIN
constexpr bool kWindows = true;  // paths compare without case; the playlist is written with '\\'
#else
constexpr bool kWindows = false;
#endif

}  // namespace

QVariantMap LibraryController::importPlaylist(const QUrl& file) {
    if (!library_ || !playlistsStore_) {
        return failure(QStringLiteral("The library is not open."));
    }
    const QString localPath = file.isLocalFile() ? file.toLocalFile() : file.toString();
    QFile in(localPath);
    if (!in.open(QIODevice::ReadOnly)) {
        return failure(QStringLiteral("Could not open %1: %2").arg(QFileInfo(localPath).fileName(), in.errorString()));
    }
    constexpr qint64 kMaxBytes = 32 * 1024 * 1024;  // a playlist file is a few KB; this only stops a wrong pick
    if (in.size() > kMaxBytes) {
        return failure(QStringLiteral("%1 is too big to be a playlist.").arg(QFileInfo(localPath).fileName()));
    }
    const QByteArray bytes = in.readAll();
    in.close();

    try {
        const QFileInfo info(localPath);
        const auto report = core::library::importM3u(library_->db(), *playlistsStore_, std::string_view(bytes.constData(), static_cast<size_t>(bytes.size())),
                                                     folderOf(info), info.completeBaseName().toUtf8().toStdString(), nowSeconds(), kWindows);
        const int skipped = report.remote + report.notFound;
        QString message;
        if (report.total == 0) {
            message = QStringLiteral("%1 has no tracks in it.").arg(info.fileName());
        } else if (report.added == 0) {
            message = QStringLiteral("None of the %1 tracks in %2 are in your library.").arg(report.total).arg(info.fileName());
            if (!report.examples.empty()) {
                message += QStringLiteral(" First one: %1").arg(fromUtf8(report.examples.front()));
            }
        } else if (skipped == 0) {
            message = QStringLiteral("Imported \"%1\": %2 tracks.").arg(fromUtf8(report.name)).arg(report.added);
        } else {
            message = QStringLiteral("Imported \"%1\": %2 of %3 tracks (%4 not in your library).")
                          .arg(fromUtf8(report.name)).arg(report.added).arg(report.total).arg(skipped);
        }
        if (report.playlistId > 0) {
            ++playlistsRevision_;
            emit playlistsChanged();
        }
        return map({{"ok", report.playlistId > 0},
                    {"id", static_cast<qlonglong>(report.playlistId)},
                    {"name", fromUtf8(report.name)},
                    {"added", report.added},
                    {"total", report.total},
                    {"skipped", skipped},
                    {"message", message}});
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return failure(QString::fromUtf8(e.what()));
    }
}

QVariantMap LibraryController::exportPlaylist(qlonglong id, const QUrl& file) {
    if (!library_ || !playlistsStore_) {
        return failure(QStringLiteral("The library is not open."));
    }
    QString localPath = file.isLocalFile() ? file.toLocalFile() : file.toString();
    if (QFileInfo(localPath).suffix().isEmpty()) {
        localPath += QStringLiteral(".m3u8");  // the save dialog does not always add one
    }
    try {
        const QFileInfo info(localPath);
        const std::string text = core::library::exportM3u8(library_->db(), *playlistsStore_, id, folderOf(info), kWindows);
        if (text.empty()) {
            return failure(QStringLiteral("That playlist no longer exists."));
        }
        QSaveFile out(localPath);  // writes a temporary file and renames it, so a failed save never leaves half a playlist
        if (!out.open(QIODevice::WriteOnly)) {
            return failure(QStringLiteral("Could not write %1: %2").arg(info.fileName(), out.errorString()));
        }
        out.write(text.data(), static_cast<qint64>(text.size()));
        if (!out.commit()) {
            return failure(QStringLiteral("Could not write %1: %2").arg(info.fileName(), out.errorString()));
        }
        const auto playlistInfo = playlistsStore_->get(id);
        return map({{"ok", true},
                    {"message", QStringLiteral("Saved %1 tracks to %2.").arg(playlistInfo ? playlistInfo->trackCount : 0).arg(info.fileName())}});
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return failure(QString::fromUtf8(e.what()));
    }
}

}  // namespace mp::app
