// Milestone 6: the part of LibraryController behind the History & Stats page (SPEC §2, D63, D64). The core store
// (core/library/history.*) logs plays and runs the queries; this file picks the periods (local days) and turns the
// results into QML values. The page asks by requestStats / requestHourStats: the queries then run on a stats thread with
// its own connection (WAL: reading never waits for a writer), and only the conversion to QML values runs on the UI thread.

#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QLocale>
#include <QSettings>

#include <array>
#include <filesystem>
#include <memory>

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

namespace stats_detail {

struct ChosenPeriod {
    core::library::Period period;
    int days = 0;  // 0 = all time; a picked range: its length in days
    QDateTime todayStart;
    std::int64_t previousFrom = 0;  // the period compared with is [previousFrom, period.from); 0 = none
    bool picked = false;            // a range picked on the page's histogram, not a named period
};

// What the stats page shows for one period, as the core store returns it (no Qt values: made on the stats thread).
struct StatsData {
    std::int64_t firstPlayAt = 0;
    core::library::HistoryTotals totals;
    std::optional<core::library::HistoryTotals> previous;
    core::library::Streak streak;
    std::array<std::int64_t, 24> hours{};
    std::array<std::int64_t, 7> weekdays{};
    std::vector<core::library::DayListening> days;
    std::vector<core::library::RankedArtist> artists;
    std::vector<core::library::RankedAlbum> albums;
    std::vector<core::library::RankedTrack> tracks;
    std::vector<core::library::RankedGenre> genres;
    std::vector<core::library::RankedWork> works;
};

// The same period narrowed to some hours of the day (the clock).
struct HourData {
    core::library::HistoryTotals all;
    core::library::HistoryTotals totals;
    std::vector<core::library::RankedArtist> artists;
    std::vector<core::library::RankedTrack> tracks;
    std::vector<core::library::RankedGenre> genres;
};

// Listening in a range, for the page's bars: per day, or per hour for a bar of hours.
struct BarsData {
    std::int64_t firstPlayAt = 0;
    std::vector<core::library::DayListening> days;
    std::array<std::int64_t, 24> hours{};
};

}  // namespace stats_detail

namespace {

using stats_detail::ChosenPeriod;
using stats_detail::HourData;
using stats_detail::StatsData;
using stats_detail::BarsData;

// Whole local days: the period ends at the end of today and starts `days - 1` midnights earlier.
ChosenPeriod choose(const QString& name) {
    ChosenPeriod c;
    c.days = periodDays(name);
    c.todayStart = QDate::currentDate().startOfDay();  // local midnight (DST-safe)
    c.period.to = c.todayStart.addDays(1).toSecsSinceEpoch();
    c.period.from = c.days > 0 ? c.todayStart.addDays(-(c.days - 1)).toSecsSinceEpoch() : 0;
    c.previousFrom = c.days > 0 ? c.todayStart.addDays(-(2 * c.days - 1)).toSecsSinceEpoch() : 0;
    return c;
}

// A range picked on the histogram: [from, to) in Unix seconds, cut at the end of today. Compared with
// [previousFrom, from); previousFrom <= 0 = the same length just before.
ChosenPeriod chooseRange(qlonglong from, qlonglong to, qlonglong previousFrom) {
    ChosenPeriod c;
    c.picked = true;
    c.todayStart = QDate::currentDate().startOfDay();
    c.period.from = std::max<qlonglong>(0, from);
    c.period.to = std::min<qlonglong>(to, c.todayStart.addDays(1).toSecsSinceEpoch());
    if (c.period.to <= c.period.from) {
        c.period.to = c.period.from + 1;
    }
    c.days = static_cast<int>(std::max<qlonglong>(1, (c.period.to - c.period.from + 43'200) / 86'400));  // DST days are 23 or 25 h
    c.previousFrom = previousFrom > 0 ? previousFrom : std::max<qlonglong>(0, c.period.from - (to - from));
    return c;
}

// The bars across [from, end) by `unit`: "hour" (24, of the day `from` falls on), "day", "week" (7 days from the
// range's first day) or "month" (calendar months; from 0 = since the month of the first play, at most the last 120).
// Each {label ("Sat, Mar 16", "Mar 3 – Mar 9", "Mar 2024", "8 PM"), short (for the axis), from, to (Unix seconds, cut to
// the range), ms, today (the bar holding now)}.
QVariantList barRows(const BarsData& d, qlonglong from, qlonglong end, const QString& unit) {
    const QDate today = QDate::currentDate();
    const qlonglong now = QDateTime::currentSecsSinceEpoch();
    QHash<QDate, qlonglong> byDay;
    for (const auto& x : d.days) {
        byDay.insert(QDate::fromString(QString::fromStdString(x.day), Qt::ISODate), ll(x.listeningMs));
    }
    QVariantList out;
    auto bar = [&](const QString& label, const QString& shortLabel, qlonglong a, qlonglong b, qlonglong ms) {
        a = std::max(a, from);
        b = std::min(b, end);
        out << map({{"label", label}, {"short", shortLabel}, {"from", a}, {"to", b}, {"ms", ms}, {"today", a <= now && now < b}});
    };
    const QLocale locale;
    auto dayText = [&](const QDate& day, bool weekday) {
        QString f = weekday ? QStringLiteral("ddd, MMM d") : QStringLiteral("MMM d");
        if (day.year() != today.year()) f += QStringLiteral(", yyyy");
        return locale.toString(day, f);
    };
    auto secs = [](const QDate& day) { return ll(day.startOfDay().toSecsSinceEpoch()); };
    const QDate first = QDateTime::fromSecsSinceEpoch(from).date();
    const QDate last = QDateTime::fromSecsSinceEpoch(std::max(from, end - 1)).date();
    if (unit == QLatin1String("hour")) {
        for (int h = 0; h < 24; ++h) {
            const qlonglong a = ll(QDateTime(first, QTime(h, 0)).toSecsSinceEpoch());
            const qlonglong b = h < 23 ? ll(QDateTime(first, QTime(h + 1, 0)).toSecsSinceEpoch()) : secs(first.addDays(1));
            const QString name = locale.toString(QTime(h, 0), QStringLiteral("h AP"));
            bar(name, name, a, b, ll(d.hours[static_cast<std::size_t>(h)]));
        }
    } else if (unit == QLatin1String("day")) {
        for (QDate day = first; day <= last; day = day.addDays(1)) {
            bar(dayText(day, true), dayText(day, false), secs(day), secs(day.addDays(1)), byDay.value(day));
        }
    } else if (unit == QLatin1String("week")) {
        for (QDate start = first; start <= last; start = start.addDays(7)) {
            const QDate stop = std::min(start.addDays(6), last);
            qlonglong ms = 0;
            for (QDate day = start; day <= stop; day = day.addDays(1)) {
                ms += byDay.value(day);
            }
            bar(dayText(start, false) + QStringLiteral(" – ") + dayText(stop, false), dayText(start, false), secs(start), secs(stop.addDays(1)), ms);
        }
    } else {
        QDate month = from > 0 ? first : (d.firstPlayAt > 0 ? QDateTime::fromSecsSinceEpoch(d.firstPlayAt).date() : today);
        month = QDate(month.year(), month.month(), 1);
        const QDate lastMonth(last.year(), last.month(), 1);
        if (month.addMonths(119) < lastMonth) {
            month = lastMonth.addMonths(-119);
        }
        QHash<int, qlonglong> byMonth;  // year * 12 + month
        for (auto it = byDay.cbegin(); it != byDay.cend(); ++it) {
            byMonth[it.key().year() * 12 + it.key().month()] += it.value();
        }
        for (; month <= lastMonth; month = month.addMonths(1)) {
            const QString name = locale.toString(month, QStringLiteral("MMM yyyy"));
            bar(name, name, secs(month), secs(month.addMonths(1)), byMonth.value(month.year() * 12 + month.month()));
        }
    }
    return out;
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

namespace {

StatsData computeStats(core::library::History& h, const ChosenPeriod& c) {
    const core::library::Period& p = c.period;
    StatsData d;
    d.firstPlayAt = h.firstPlayAt();
    d.totals = h.totals(p);
    if (c.previousFrom > 0 && c.previousFrom < p.from) {
        d.previous = h.totals({c.previousFrom, p.from});
    }
    d.streak = h.longestStreak(p);
    d.hours = h.listeningByHour(p);
    d.weekdays = h.listeningByWeekday(p);
    if (!c.picked) {
        d.days = h.listeningByDay(p);  // the old per-period timeline; a picked range is shown on the month bars
    }
    d.artists = h.topArtists(p, 8);
    d.albums = h.topAlbums(p, 8);   // the page shows 6-8, one row, by width
    d.tracks = h.topTracks(p, 24);  // tracksByIds leaves out missing files: more than the 8 or 12 shown
    d.genres = h.topGenres(p, 8);
    d.works = h.topWorks(p, 8);
    return d;
}

HourData computeHours(core::library::History& h, const ChosenPeriod& c, int hourFrom, int hourTo) {
    core::library::Period p = c.period;
    p.hourFrom = hourFrom;
    p.hourTo = hourTo;
    HourData d;
    d.all = h.totals(c.period);
    d.totals = h.totals(p);
    d.artists = h.topArtists(p, 5);
    d.tracks = h.topTracks(p, 12);
    d.genres = h.topGenres(p, 4);
    return d;
}

// The stats thread's own connection and store, opened on first use (one thread: statsPool_ runs one job at a time).
core::library::History& statsHistory(const std::filesystem::path& file) {
    thread_local std::unique_ptr<core::library::Database> db;
    thread_local std::unique_ptr<core::library::History> history;
    if (!history) {
        db = std::make_unique<core::library::Database>(file);
        history = std::make_unique<core::library::History>(*db);
    }
    return *history;
}

}  // namespace

QVariantMap LibraryController::statsMap(const StatsData& d, const ChosenPeriod& c, const QString& period) {
    const core::library::Period& p = c.period;
    QVariantMap out;
    out.insert(QStringLiteral("period"), c.picked ? QStringLiteral("range") : c.days > 0 ? period : QStringLiteral("all"));
    out.insert(QStringLiteral("from"), ll(p.from));
    out.insert(QStringLiteral("to"), ll(p.to));
    out.insert(QStringLiteral("days"), c.days);
    out.insert(QStringLiteral("firstPlayAt"), ll(d.firstPlayAt));

    const auto& t = d.totals;
    out.insert(QStringLiteral("totals"), map({{"listeningMs", ll(t.listeningMs)},
                                              {"plays", ll(t.plays)},
                                              {"completed", ll(t.completed)},
                                              {"artists", ll(t.artists)},
                                              {"newArtists", ll(t.newArtists)},
                                              {"days", ll(t.days)},
                                              {"externalPlays", ll(t.externalPlays)},
                                              {"externalMs", ll(t.externalMs)}}));
    if (d.previous) {
        out.insert(QStringLiteral("previous"), map({{"listeningMs", ll(d.previous->listeningMs)}, {"plays", ll(d.previous->plays)}}));
    }
    out.insert(QStringLiteral("streak"), map({{"days", ll(d.streak.days)},
                                              {"first", fromUtf8(d.streak.first)},
                                              {"last", fromUtf8(d.streak.last)}}));
    QVariantList hours;
    for (const std::int64_t ms : d.hours) {
        hours << ll(ms);
    }
    out.insert(QStringLiteral("hours"), hours);
    QVariantList weekdays;
    for (const std::int64_t ms : d.weekdays) {
        weekdays << ll(ms);
    }
    out.insert(QStringLiteral("weekdays"), weekdays);
    out.insert(QStringLiteral("timeline"), c.picked ? QVariantList() : timelineRows(d.days, c, d.firstPlayAt));
    out.insert(QStringLiteral("timelineUnit"), c.days > 31 ? QStringLiteral("week") : c.days > 0 ? QStringLiteral("day") : QStringLiteral("month"));

    out.insert(QStringLiteral("artists"), artistRows(d.artists));

    QVariantList albums;
    for (const auto& a : d.albums) {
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
    out.insert(QStringLiteral("tracks"), rankedTrackRows(d.tracks, 12));  // the page shows 8 (two columns) or 12 (three)
    // Genres: share of the period's listening time in the library (the genre times add up to it, D66). Listening
    // elsewhere has no genre tag and is left out of both sides.
    out.insert(QStringLiteral("genres"), genreRows(d.genres, t.listeningMs - t.externalMs));

    QVariantList works;
    for (const auto& w : d.works) {
        works << map({{"id", ll(w.id)},
                      {"title", fromUtf8(w.title)},
                      {"catalog", fromUtf8(w.catalog)},
                      {"composer", fromUtf8(w.composer)},
                      {"listens", ll(w.listens)},
                      {"plays", ll(w.plays)},
                      {"listeningMs", ll(w.listeningMs)},
                      {"albumId", ll(w.albumId)},
                      {"artHash", fromUtf8(w.artHash)}});
    }
    out.insert(QStringLiteral("works"), works);
    return out;
}

QVariantMap LibraryController::hourMap(const HourData& d, int hourFrom, int hourTo) {
    QVariantMap out;
    const auto& t = d.totals;
    out.insert(QStringLiteral("hourFrom"), hourFrom);
    out.insert(QStringLiteral("hourTo"), hourTo);
    out.insert(QStringLiteral("totals"), map({{"listeningMs", ll(t.listeningMs)},
                                              {"plays", ll(t.plays)},
                                              {"artists", ll(t.artists)},
                                              {"days", ll(t.days)},
                                              {"externalPlays", ll(t.externalPlays)}}));
    out.insert(QStringLiteral("share"), d.all.listeningMs > 0 ? static_cast<double>(t.listeningMs) / static_cast<double>(d.all.listeningMs) : 0.0);
    out.insert(QStringLiteral("artists"), artistRows(d.artists));
    out.insert(QStringLiteral("tracks"), rankedTrackRows(d.tracks, 5));
    out.insert(QStringLiteral("genres"), genreRows(d.genres, t.listeningMs - t.externalMs));
    return out;
}

QVariantMap LibraryController::stats(const QString& period) {
    if (!historyStore_) {
        return {};
    }
    const ChosenPeriod c = choose(period);
    try {
        return statsMap(computeStats(*historyStore_, c), c, period);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return {};
    }
}

QVariantMap LibraryController::hourStats(const QString& period, int hourFrom, int hourTo) {
    if (!historyStore_) {
        return {};
    }
    const ChosenPeriod c = choose(period);
    if (!core::library::Period{0, 0, hourFrom, hourTo}.hasHours()) {
        return {};
    }
    try {
        return hourMap(computeHours(*historyStore_, c, hourFrom, hourTo), hourFrom, hourTo);
    } catch (const std::exception& e) {
        setError(QString::fromUtf8(e.what()));
        return {};
    }
}

// ---- off the UI thread -------------------------------------------------------------------------------------------------

QString LibraryController::statsStamp() const {
    return QStringLiteral("%1|%2|%3|%4").arg(historyRevision_).arg(revision_).arg(includeExternal_ ? 1 : 0).arg(QDate::currentDate().toJulianDay());
}

bool LibraryController::cachedStats(const QString& key, QVariantMap& out) {
    const QString stamp = statsStamp();
    if (stamp != statsCacheStamp_) {
        statsCache_.clear();
        statsCacheStamp_ = stamp;
        return false;
    }
    const auto it = statsCache_.constFind(key);
    if (it == statsCache_.constEnd()) {
        return false;
    }
    out = it.value();
    return true;
}

void LibraryController::rememberStats(const QString& key, const QString& stamp, const QVariantMap& result) {
    if (stamp != statsStamp() || result.isEmpty()) {
        return;  // the history changed while the queries ran: this answer is already old
    }
    if (statsCacheStamp_ != stamp) {
        statsCache_.clear();
        statsCacheStamp_ = stamp;
    }
    if (statsCache_.size() >= 64) {
        statsCache_.clear();  // hour ranges are many; a page never needs more than a few at once
    }
    statsCache_.insert(key, result);
}

int LibraryController::requestStats(const QString& period) {
    return startStats(choose(period), QStringLiteral("p|") + period, period);
}

int LibraryController::requestRangeStats(qlonglong from, qlonglong to, qlonglong previousFrom) {
    const ChosenPeriod c = chooseRange(from, to, previousFrom);
    return startStats(c, QStringLiteral("r|%1|%2|%3").arg(c.period.from).arg(c.period.to).arg(c.previousFrom), QStringLiteral("range"));
}

int LibraryController::requestHourStats(const QString& period, int hourFrom, int hourTo) {
    return startHourStats(choose(period), QStringLiteral("h|%1|%2|%3").arg(period).arg(hourFrom).arg(hourTo), hourFrom, hourTo);
}

int LibraryController::requestRangeHourStats(qlonglong from, qlonglong to, int hourFrom, int hourTo) {
    const ChosenPeriod c = chooseRange(from, to, 0);
    return startHourStats(c, QStringLiteral("rh|%1|%2|%3|%4").arg(c.period.from).arg(c.period.to).arg(hourFrom).arg(hourTo), hourFrom, hourTo);
}

int LibraryController::startStats(const ChosenPeriod& c, const QString& key, const QString& period) {
    const int request = ++statsRequest_;
    QVariantMap cached;
    if (!library_ || cachedStats(key, cached)) {
        QMetaObject::invokeMethod(this, [this, request, cached] { emit statsReady(request, cached); }, Qt::QueuedConnection);
        return request;
    }
    const std::filesystem::path file = library_->dbFile();
    const bool external = includeExternal_;
    const QString stamp = statsStamp();
    statsPool_.start([this, request, c, file, external, period, key, stamp] {
        auto data = std::make_shared<StatsData>();
        QString error;
        try {
            auto& h = statsHistory(file);
            h.setIncludeExternal(external);
            *data = computeStats(h, c);
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(this, [this, request, c, data, error, period, key, stamp] {
            if (!error.isEmpty()) {
                setError(error);
                emit statsReady(request, {});
                return;
            }
            const QVariantMap result = statsMap(*data, c, period);
            rememberStats(key, stamp, result);
            emit statsReady(request, result);
        }, Qt::QueuedConnection);
    });
    return request;
}

int LibraryController::startHourStats(const ChosenPeriod& c, const QString& key, int hourFrom, int hourTo) {
    const int request = ++statsRequest_;
    QVariantMap cached;
    if (!library_ || !core::library::Period{0, 0, hourFrom, hourTo}.hasHours() || cachedStats(key, cached)) {
        QMetaObject::invokeMethod(this, [this, request, cached] { emit hourStatsReady(request, cached); }, Qt::QueuedConnection);
        return request;
    }
    const std::filesystem::path file = library_->dbFile();
    const bool external = includeExternal_;
    const QString stamp = statsStamp();
    statsPool_.start([this, request, c, file, external, hourFrom, hourTo, key, stamp] {
        auto data = std::make_shared<HourData>();
        QString error;
        try {
            auto& h = statsHistory(file);
            h.setIncludeExternal(external);
            *data = computeHours(h, c, hourFrom, hourTo);
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(this, [this, request, data, error, hourFrom, hourTo, key, stamp] {
            if (!error.isEmpty()) {
                setError(error);
                emit hourStatsReady(request, {});
                return;
            }
            const QVariantMap result = hourMap(*data, hourFrom, hourTo);
            rememberStats(key, stamp, result);
            emit hourStatsReady(request, result);
        }, Qt::QueuedConnection);
    });
    return request;
}

int LibraryController::requestBars(qlonglong from, qlonglong to, const QString& unit) {
    const int request = ++statsRequest_;
    const qlonglong end = std::min<qlonglong>(to, QDate::currentDate().addDays(1).startOfDay().toSecsSinceEpoch());
    const QString key = QStringLiteral("b|%1|%2|%3").arg(from).arg(end).arg(unit);
    QVariantMap cached;
    if (!library_ || end <= from || cachedStats(key, cached)) {
        QMetaObject::invokeMethod(this, [this, request, cached] { emit statsReady(request, cached); }, Qt::QueuedConnection);
        return request;
    }
    const std::filesystem::path file = library_->dbFile();
    const bool external = includeExternal_;
    const QString stamp = statsStamp();
    const bool hours = unit == QLatin1String("hour");
    statsPool_.start([this, request, file, external, from, end, hours, unit, key, stamp] {
        auto data = std::make_shared<BarsData>();
        QString error;
        try {
            auto& h = statsHistory(file);
            h.setIncludeExternal(external);
            data->firstPlayAt = h.firstPlayAt();
            if (hours) {
                data->hours = h.listeningByHour({from, end});
            } else {
                data->days = h.listeningByDay({from, end});
            }
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(this, [this, request, data, error, from, end, unit, key, stamp] {
            if (!error.isEmpty()) {
                setError(error);
                emit statsReady(request, {});
                return;
            }
            QVariantMap result;
            result.insert(QStringLiteral("bars"), barRows(*data, from, end, unit));
            result.insert(QStringLiteral("unit"), unit);
            result.insert(QStringLiteral("firstPlayAt"), ll(data->firstPlayAt));
            rememberStats(key, stamp, result);
            emit statsReady(request, result);
        }, Qt::QueuedConnection);
    });
    return request;
}

}  // namespace mp::app
