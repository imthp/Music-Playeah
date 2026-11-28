#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QNetworkAccessManager>
#include <QList>
#include <QObject>
#include <QPair>
#include <QQueue>
#include <QString>
#include <QUrl>

#include <functional>

#include "core/library/online_cache.hpp"

namespace mp::app {

// HTTP GET for the online metadata services (SPEC §7): MusicBrainz, Cover Art Archive, Discogs (M7b).
//  - Every request names the app in its User-Agent, as MusicBrainz requires.
//  - One lane per service: requests of a service go one at a time, with a minimum gap (MusicBrainz asks for at most one
//    a second), so two quick clicks never become two requests at once. Lanes do not slow each other.
//  - JSON answers are kept in the database (OnlineCache) for `ttlSeconds`: asking again costs nothing.
// Callbacks run on the UI thread, never before the call returns. Everything lives on the UI thread.
class OnlineClient : public QObject {
    Q_OBJECT

public:
    struct Reply {
        bool ok = false;
        int status = 0;         // HTTP status, 0 if the request never got an answer
        QByteArray body;
        QString error;          // plain language, "" when ok
        bool fromCache = false;
    };
    using Callback = std::function<void(const Reply&)>;
    // Extra request headers (Discogs' "Authorization: Discogs token=…"). Not part of the cache key.
    using Headers = QList<QPair<QByteArray, QByteArray>>;

    // `cache` may be null (no caching). It must outlive the client.
    explicit OnlineClient(core::library::OnlineCache* cache, QObject* parent = nullptr);

    // A JSON answer, from the cache if it is younger than `ttlSeconds`, else from the network (and then cached).
    void getJson(const QString& service, const QUrl& url, qint64 ttlSeconds, Callback done, Headers headers = {});
    // Image bytes (or anything else): never cached here.
    void getBytes(const QString& service, const QUrl& url, Callback done, Headers headers = {});

    // The text a request error should show: "MusicBrainz is busy, try again in a moment." and the like.
    static QString describe(const QString& service, int status, const QString& networkError);

private:
    struct Job {
        QUrl url;
        qint64 ttl = 0;
        bool json = true;
        Callback done;
        Headers headers;
        int attempts = 0;   // tries made so far; 503 / 429 are retried after a pause
    };
    struct Lane {
        QQueue<Job> queue;
        QElapsedTimer sinceLast;
        bool hasSent = false;
        bool busy = false;       // a request is in flight
        bool waiting = false;    // a timer will pump this lane
    };

    void enqueue(const QString& service, Job job);
    void pump(const QString& service);
    void send(const QString& service, Job job);
    static int gapMs(const QString& service);

    core::library::OnlineCache* cache_;
    QNetworkAccessManager nam_;
    QHash<QString, Lane> lanes_;
};

}  // namespace mp::app
