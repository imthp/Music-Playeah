// Milestone 6: the part of LibraryController behind the History & Stats page (SPEC §2, D63, D64). The core store
// (core/library/history.*) logs plays and runs the queries; this file picks the periods (local days) and turns the
// results into QML values. Everything runs on the UI thread, on the controller's own database connection.

#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QLocale>
#include <QSettings>

#include <algorithm>
#include <exception>

#include "library_controller.hpp"
#include "library_util.hpp"

namespace mp::app {

namespace {

qlonglong ll(std::int64_t v) { return static_cast<qlonglong>(v); }

// Days in each period; 0 = all time.
int periodDays(const QString& period) {
    if (period == QLatin1String("week")) {
        return 7;
    }
    if (period == QLatin1String("month")) {
        return 30;
    }
    if (period == QLatin1String("year")) {
        return 365;
    }
    return 0;
}

}  // namespace

void LibraryController::logPlay(qlonglong trackId, qlonglong startedAt, qlonglong playedMs, bool completed) {
    if (!historyStore_ || trackId <= 0) {
        return;
    }
    try {
        historyStore_->log({trackId, startedAt, playedMs, completed});
        ++historyRevision_;
        emit historyChanged();
    } catch (const std::exception& e) {
        setError(QStringLiteral("Could not save a play: %1").arg(QString::fromUtf8(e.what())));
    }
}

void LibraryController::setIncludeExternal(bool on) {
    if (includeExternal_ == on) {
        return;
    }
    includeExternal_ = on;
    QSettings().setValue(QStringLiteral("stats/includeExternal"), on);
    if (historyStore_) {
        historyStore_->setIncludeExternal(on);
    }
    ++historyRevision_;
    emit externalChanged();
    emit historyChanged();
}

void LibraryController::lastfmHistoryChanged() {
    if (!historyStore_ || !library_) {
        return;
    }
    try {
        externalPlays_ = static_cast<int>(library_->db().scalarInt("SELECT COUNT(*) FROM external_plays"));
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    ++historyRevision_;
    emit externalChanged();
    emit historyChanged();
}

bool LibraryController::removePlay(qlonglong playId) {
    if (!historyStore_) {
        return false;
    }
    try {
        const bool removed = historyStore_->remove(playId);
        if (removed) {
            if (playId >= core::library::kExternalPlayIdBase && library_) {
                externalPlays_ = static_cast<int>(library_->db().scalarInt("SELECT COUNT(*) FROM external_plays"));
                emit externalChanged();
            }
            ++historyRevision_;
            emit historyChanged();
        }
        return removed;
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return false;
    }
}

QVariantList LibraryController::recentPlays(int limit, qlonglong beforeStartedAt, qlonglong beforePlayId) {
    QVariantList out;
    if (!historyStore_) {
        return out;
    }
    try {
        std::optional<std::pair<std::int64_t, std::int64_t>> before;
        if (beforePlayId > 0) {
            before = std::pair<std::int64_t, std::int64_t>{beforeStartedAt, beforePlayId};
        }
        for (const auto& r : historyStore_->recent(limit, before)) {
            out << map({{"playId", ll(r.playId)},
                        {"trackId", ll(r.trackId)},
                        {"startedAt", ll(r.startedAt)},
                        {"playedMs", ll(r.playedMs)},
                        {"completed", r.completed},
                        {"title", fromUtf8(r.title)},
                        {"artist", fromUtf8(r.artist)},
                        {"album", fromUtf8(r.album)},
                        {"albumId", ll(r.albumId)},
                        {"artHash", fromUtf8(r.artHash)},
                        {"durationMs", ll(r.durationMs)},
                        {"workId", ll(r.workId)},
                        {"missing", r.missing},
                        {"external", r.external},
                        {"imageUrl", fromUtf8(r.imageUrl)}});
        }
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

namespace {

struct ChosenPeriod {
    core::library::Period period;
    int days = 0;  // 0 = all time
    QDateTime todayStart;
};

// Whole local days: the period ends at the end of today and starts `days - 1` midnights earlier.
ChosenPeriod choose(const QString& name) {
    ChosenPeriod c;
    c.days = periodDays(name);
    c.todayStart = QDate::currentDate().startOfDay();  // local midnight (DST-safe)
    c.period.to = c.todayStart.addDays(1).toSecsSinceEpoch();
    c.period.from = c.days > 0 ? c.todayStart.addDays(-(c.days - 1)).toSecsSinceEpoch() : 0;
    return c;
}

QVariantList artistRows(const std::vector<core::library::RankedArtist>& list) {
    QVariantList out;
    for (const auto& a : list) {
        out << map({{"id", ll(a.id)},
                    {"name", fromUtf8(a.name)},
                    {"plays", ll(a.plays)},
                    {"listeningMs", ll(a.listeningMs)},
                    {"external", a.external}});
    }
    return out;
}

QVariantList genreRows(const std::vector<core::library::RankedGenre>& list, std::int64_t totalMs) {
    QVariantList out;
    for (const auto& g : list) {
        out << map({{"name", g.name.empty() ? QStringLiteral("No genre tag") : fromUtf8(g.name)},
                    {"untagged", g.name.empty()},
                    {"plays", ll(g.plays)},
                    {"listeningMs", ll(g.listeningMs)},
                    {"share", totalMs > 0 ? static_cast<double>(g.listeningMs) / static_cast<double>(totalMs) : 0.0}});
    }
    return out;
}

// Listening time in bars across the period: one per day (week, month), per 7 days (year), per month (all time, from the
// month of the first play, at most the last 60). Each {label ("Nov 2", "Nov 2 – 8", "Mar 2025"), ms, today (the bar
// holding today)}.
QVariantList timelineRows(const std::vector<core::library::DayListening>& days, const ChosenPeriod& c, std::int64_t firstPlayAt) {
    const QDate today = c.todayStart.date();
    QHash<QDate, qlonglong> byDay;
    for (const auto& d : days) {
        byDay.insert(QDate::fromString(QString::fromStdString(d.day), Qt::ISODate), ll(d.listeningMs));
    }
    QVariantList out;
    auto bar = [&](const QString& label, qlonglong ms, bool holdsToday) {
        out << map({{"label", label}, {"ms", ms}, {"today", holdsToday}});
    };
    if (c.days > 0 && c.days <= 31) {
        for (int i = c.days - 1; i >= 0; --i) {
            const QDate d = today.addDays(-i);
            bar(QLocale().toString(d, QStringLiteral("ddd, MMM d")), byDay.value(d), i == 0);
        }
    } else if (c.days > 0) {
        const QDate first = today.addDays(-(c.days - 1));
        for (QDate start = first; start <= today; start = start.addDays(7)) {
            const QDate end = std::min(start.addDays(6), today);
            qlonglong ms = 0;
            for (QDate d = start; d <= end; d = d.addDays(1)) {
                ms += byDay.value(d);
            }
            bar(QLocale().toString(start, QStringLiteral("MMM d")) + QStringLiteral(" – ") + QLocale().toString(end, QStringLiteral("MMM d")),
                ms, end == today);
        }
    } else {
        QDate month = firstPlayAt > 0 ? QDateTime::fromSecsSinceEpoch(firstPlayAt).date() : today;
        month = QDate(month.year(), month.month(), 1);
        const QDate thisMonth(today.year(), today.month(), 1);
        if (month.addMonths(59) < thisMonth) {
            month = thisMonth.addMonths(-59);
        }
        QHash<int, qlonglong> byMonth;  // year * 12 + month
        for (auto it = byDay.cbegin(); it != byDay.cend(); ++it) {
            byMonth[it.key().year() * 12 + it.key().month()] += it.value();
        }
        for (; month <= thisMonth; month = month.addMonths(1)) {
            bar(QLocale().toString(month, QStringLiteral("MMM yyyy")), byMonth.value(month.year() * 12 + month.month()), month == thisMonth);
        }
    }
    return out;
}

}  // namespace

// Tracks as full rows (playable, with the album's cover) plus their counts in the period, in ranked order. tracksByIds
// leaves out missing files, so more are asked for than are shown. Songs heard elsewhere (M8b) are rows of their own kind:
// {id: 0, external: true, title, artist, album, imageUrl, periodPlays, periodMs}, not playable.
QVariantList LibraryController::rankedTrackRows(const std::vector<core::library::RankedTrack>& ranked, int limit) {
    QVariantList ids;
    for (const auto& t : ranked) {
        if (!t.external) {
            ids << ll(t.id);
        }
    }
    QHash<qlonglong, QVariantMap> rows;
    for (const QVariant& v : tracksByIds(ids)) {
        const QVariantMap m = v.toMap();
        rows.insert(m.value(QStringLiteral("id")).toLongLong(), m);
    }
    QVariantList out;
    for (const auto& t : ranked) {
        if (out.size() >= limit) {
            break;
        }
        QVariantMap m;
        if (t.external) {
            m = map({{"id", 0},
                     {"external", true},
                     {"title", fromUtf8(t.title)},
                     {"artist", fromUtf8(t.artist)},
                     {"album", fromUtf8(t.album)},
                     {"imageUrl", fromUtf8(t.imageUrl)}});
        } else if (rows.contains(ll(t.id))) {
            m = rows.value(ll(t.id));
            m.insert(QStringLiteral("external"), false);
        } else {
            continue;
        }
        m.insert(QStringLiteral("periodPlays"), ll(t.plays));
        m.insert(QStringLiteral("periodMs"), ll(t.listeningMs));
        out << m;
    }
    return out;
}

QVariantMap LibraryController::stats(const QString& period) {
    QVariantMap out;
    if (!historyStore_) {
        return out;
    }
    const ChosenPeriod c = choose(period);
    const core::library::Period& p = c.period;
    try {
        auto& h = *historyStore_;
        const std::int64_t firstPlayAt = h.firstPlayAt();
        out.insert(QStringLiteral("period"), c.days > 0 ? period : QStringLiteral("all"));
        out.insert(QStringLiteral("from"), ll(p.from));
        out.insert(QStringLiteral("to"), ll(p.to));
        out.insert(QStringLiteral("days"), c.days);
        out.insert(QStringLiteral("firstPlayAt"), ll(firstPlayAt));

        const auto t = h.totals(p);
        out.insert(QStringLiteral("totals"), map({{"listeningMs", ll(t.listeningMs)},
                                                  {"plays", ll(t.plays)},
                                                  {"completed", ll(t.completed)},
                                                  {"artists", ll(t.artists)},
                                                  {"newArtists", ll(t.newArtists)},
                                                  {"days", ll(t.days)},
                                                  {"externalPlays", ll(t.externalPlays)},
                                                  {"externalMs", ll(t.externalMs)}}));
        if (c.days > 0) {
            const std::int64_t prevFrom = c.todayStart.addDays(-(2 * c.days - 1)).toSecsSinceEpoch();
            const auto prev = h.totals({prevFrom, p.from});
            out.insert(QStringLiteral("previous"), map({{"listeningMs", ll(prev.listeningMs)}, {"plays", ll(prev.plays)}}));
        }
        const auto streak = h.longestStreak(p);
        out.insert(QStringLiteral("streak"), map({{"days", ll(streak.days)},
                                                  {"first", fromUtf8(streak.first)},
                                                  {"last", fromUtf8(streak.last)}}));
        QVariantList hours;
        for (const std::int64_t ms : h.listeningByHour(p)) {
            hours << ll(ms);
        }
        out.insert(QStringLiteral("hours"), hours);
        out.insert(QStringLiteral("timeline"), timelineRows(h.listeningByDay(p), c, firstPlayAt));
        out.insert(QStringLiteral("timelineUnit"), c.days > 31 ? QStringLiteral("week") : c.days > 0 ? QStringLiteral("day") : QStringLiteral("month"));

        out.insert(QStringLiteral("artists"), artistRows(h.topArtists(p, 8)));

        QVariantList albums;
        for (const auto& a : h.topAlbums(p, 6)) {
            albums << map({{"id", ll(a.id)},
                           {"title", fromUtf8(a.title)},
                           {"artist", fromUtf8(a.artist)},
                           {"artHash", fromUtf8(a.artHash)},
                           {"plays", ll(a.plays)},
                           {"listeningMs", ll(a.listeningMs)},
                           {"external", a.external},
                           {"imageUrl", fromUtf8(a.imageUrl)}});
        }
        out.insert(QStringLiteral("albums"), albums);
        out.insert(QStringLiteral("tracks"), rankedTrackRows(h.topTracks(p, 20), 8));
        // Genres: share of the period's listening time in the library (the genre times add up to it, D66). Listening
        // elsewhere has no genre tag and is left out of both sides.
        out.insert(QStringLiteral("genres"), genreRows(h.topGenres(p, 8), t.listeningMs - t.externalMs));

        QVariantList works;
        for (const auto& w : h.topWorks(p, 8)) {
            works << map({{"id", ll(w.id)},
                          {"title", fromUtf8(w.title)},
                          {"catalog", fromUtf8(w.catalog)},
                          {"composer", fromUtf8(w.composer)},
                          {"listens", ll(w.listens)},
                          {"plays", ll(w.plays)},
                          {"listeningMs", ll(w.listeningMs)}});
        }
        out.insert(QStringLiteral("works"), works);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

QVariantMap LibraryController::hourStats(const QString& period, int hourFrom, int hourTo) {
    QVariantMap out;
    if (!historyStore_) {
        return out;
    }
    const ChosenPeriod c = choose(period);
    core::library::Period p = c.period;
    p.hourFrom = hourFrom;
    p.hourTo = hourTo;
    if (!p.hasHours()) {
        return out;
    }
    try {
        auto& h = *historyStore_;
        const auto all = h.totals(c.period);
        const auto t = h.totals(p);
        out.insert(QStringLiteral("hourFrom"), hourFrom);
        out.insert(QStringLiteral("hourTo"), hourTo);
        out.insert(QStringLiteral("totals"), map({{"listeningMs", ll(t.listeningMs)},
                                                  {"plays", ll(t.plays)},
                                                  {"artists", ll(t.artists)},
                                                  {"days", ll(t.days)},
                                                  {"externalPlays", ll(t.externalPlays)}}));
        out.insert(QStringLiteral("share"), all.listeningMs > 0 ? static_cast<double>(t.listeningMs) / static_cast<double>(all.listeningMs) : 0.0);
        out.insert(QStringLiteral("artists"), artistRows(h.topArtists(p, 5)));
        out.insert(QStringLiteral("tracks"), rankedTrackRows(h.topTracks(p, 12), 5));
        out.insert(QStringLiteral("genres"), genreRows(h.topGenres(p, 4), t.listeningMs - t.externalMs));
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
    }
    return out;
}

}  // namespace mp::app
