#include "online_client.hpp"

#include <QDateTime>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimer>

#include <algorithm>

#include "core/version.hpp"

namespace mp::app {

namespace {

QString userAgent() {
    // MusicBrainz wants the app's name and version and a way to reach whoever runs it; the repository is that.
    return QStringLiteral("%1/%2 ( https://github.com/imthp/Music-Playeah )")
        .arg(QString::fromUtf8(core::kAppName.data(), static_cast<qsizetype>(core::kAppName.size())),
             QString::fromUtf8(core::kVersion.data(), static_cast<qsizetype>(core::kVersion.size())));
}

QString serviceName(const QString& service) {
    if (service == QLatin1String("musicbrainz")) return QStringLiteral("MusicBrainz");
    if (service == QLatin1String("coverartarchive")) return QStringLiteral("The Cover Art Archive");
    if (service == QLatin1String("discogs")) return QStringLiteral("Discogs");
    return service;
}

}  // namespace

OnlineClient::OnlineClient(core::library::OnlineCache* cache, QObject* parent) : QObject(parent), cache_(cache) {}

int OnlineClient::gapMs(const QString& service) {
    if (service == QLatin1String("musicbrainz")) return 1100;  // "no more than one request per second"
    if (service == QLatin1String("discogs")) return 1100;      // 60 a minute with a token
    return 300;
}

QString OnlineClient::describe(const QString& service, int status, const QString& networkError) {
    const QString name = serviceName(service);
    if (status == 503 || status == 429) return tr("%1 is busy right now (error %2). Try again in a minute.").arg(name).arg(status);
    if (status == 404) return tr("%1 has nothing for that.").arg(name);
    if (status == 401 && service == QLatin1String("discogs")) return tr("Discogs did not accept the token. Check it in Settings.");
    if (status == 400) return tr("%1 did not understand the request.").arg(name);
    if (status >= 500) return tr("%1 had a problem (%2). Try again later.").arg(name).arg(status);
    if (status >= 400) return tr("%1 refused the request (%2).").arg(name).arg(status);
    if (!networkError.isEmpty()) return tr("Could not reach %1: %2").arg(name, networkError);
    return tr("Could not reach %1.").arg(name);
}

void OnlineClient::getJson(const QString& service, const QUrl& url, qint64 ttlSeconds, Callback done, Headers headers) {
    if (cache_ != nullptr && ttlSeconds > 0) {
        const auto now = QDateTime::currentSecsSinceEpoch();
        try {
            if (const auto hit = cache_->get(service.toStdString(), url.toString().toStdString(), ttlSeconds, now)) {
                Reply reply;
                reply.ok = true;
                reply.status = 200;
                reply.fromCache = true;
                reply.body = QByteArray::fromStdString(*hit);
                QTimer::singleShot(0, this, [done = std::move(done), reply] { done(reply); });
                return;
            }
        } catch (const std::exception&) {
            // A cache that cannot be read is a cache miss.
        }
    }
    Job job;
    job.url = url;
    job.ttl = ttlSeconds;
    job.json = true;
    job.done = std::move(done);
    job.headers = std::move(headers);
    enqueue(service, std::move(job));
}

void OnlineClient::getBytes(const QString& service, const QUrl& url, Callback done, Headers headers) {
    Job job;
    job.url = url;
    job.json = false;
    job.done = std::move(done);
    job.headers = std::move(headers);
    enqueue(service, std::move(job));
}

void OnlineClient::enqueue(const QString& service, Job job) {
    lanes_[service].queue.enqueue(std::move(job));
    pump(service);
}

void OnlineClient::pump(const QString& service) {
    Lane& lane = lanes_[service];
    if (lane.busy || lane.waiting || lane.queue.isEmpty()) {
        return;
    }
    const int gap = gapMs(service);
    if (lane.hasSent) {
        const qint64 elapsed = lane.sinceLast.elapsed();
        if (elapsed < gap) {
            lane.waiting = true;
            QTimer::singleShot(static_cast<int>(gap - elapsed), this, [this, service] {
                lanes_[service].waiting = false;
                pump(service);
            });
            return;
        }
    }
    send(service, lane.queue.dequeue());
}

void OnlineClient::send(const QString& service, Job job) {
    Lane& lane = lanes_[service];
    lane.busy = true;
    lane.hasSent = true;
    lane.sinceLast.restart();

    QNetworkRequest request(job.url);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setRawHeader("Accept", job.json ? "application/json" : "image/*");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(20000);
    for (const auto& [name, value] : job.headers) {
        request.setRawHeader(name, value);
    }

    QNetworkReply* reply = nam_.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, service, job = std::move(job)]() mutable {
        Reply out;
        out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if ((out.status == 503 || out.status == 429) && job.attempts < 3) {
            // Rate limited or briefly overloaded: wait (Retry-After if given, else 2, 5, then 10 s) and try again.
            bool okSecs = false;
            int secs = reply->rawHeader("Retry-After").toInt(&okSecs);
            if (!okSecs || secs < 1) secs = job.attempts == 0 ? 2 : (job.attempts == 1 ? 5 : 10);
            secs = std::min(secs, 15);
            job.attempts += 1;
            reply->deleteLater();
            Lane& l = lanes_[service];
            l.busy = true;  // hold the lane during the pause
            QTimer::singleShot(secs * 1000, this, [this, service, job = std::move(job)]() mutable {
                Lane& l2 = lanes_[service];
                l2.busy = false;
                l2.queue.prepend(std::move(job));
                pump(service);
            });
            return;
        }
        out.body = reply->readAll();
        out.ok = reply->error() == QNetworkReply::NoError && out.status >= 200 && out.status < 300;
        if (!out.ok) {
            out.error = describe(service, out.status, reply->error() == QNetworkReply::NoError ? QString() : reply->errorString());
            out.body.clear();
        } else if (job.json && cache_ != nullptr && job.ttl > 0) {
            try {
                cache_->put(service.toStdString(), job.url.toString().toStdString(), out.body.toStdString(), QDateTime::currentSecsSinceEpoch());
            } catch (const std::exception&) {
                // Not caching is not an error.
            }
        }
        reply->deleteLater();
        Lane& lane = lanes_[service];
        lane.busy = false;
        lane.sinceLast.restart();  // the gap counts from the end of the last answer
        job.done(out);
        pump(service);
    });
}

}  // namespace mp::app
