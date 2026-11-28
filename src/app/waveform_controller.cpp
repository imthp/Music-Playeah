#include "waveform_controller.hpp"

#include <QDateTime>
#include <QDebug>
#include <QMetaObject>
#include <QPointer>

#include "core/audio/waveform.hpp"
#include "core/library/database.hpp"

namespace mp::app {

WaveformController::WaveformController(QObject* parent) : QObject(parent) {
    worker_ = QThread::create([this] { run(); });
    worker_->setObjectName(QStringLiteral("waveforms"));
    worker_->start(QThread::LowestPriority);
}

WaveformController::~WaveformController() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
        cancel_ = true;
    }
    wake_.notify_all();
    worker_->wait();
    delete worker_;
}

void WaveformController::setDatabase(const std::filesystem::path& file) {
    {
        std::lock_guard lock(mutex_);
        dbFile_ = file;
    }
    request();
}

void WaveformController::setTrack(qlonglong trackId, const QString& path) {
    if (trackId == trackId_ && path == path_) {
        return;
    }
    trackId_ = trackId;
    path_ = path;
    if (!levels_.isEmpty()) {
        levels_.clear();
        emit levelsChanged();
    }
    request();
}

void WaveformController::setEnabled(bool on) {
    if (on == enabled_) {
        return;
    }
    enabled_ = on;
    request();
}

void WaveformController::forgetAll() {
    {
        std::lock_guard lock(mutex_);
        cancel_ = true;
        job_ = Job{0, {}, true};
    }
    wake_.notify_all();
    if (!levels_.isEmpty()) {
        levels_.clear();
        emit levelsChanged();
    }
    // The playing track's waveform is made again once the table is empty (run() asks for it).
}

void WaveformController::request() {
    {
        std::lock_guard lock(mutex_);
        if (job_ && job_->clearAll) {
            return;  // forgetAll() asks again once that has run
        }
        cancel_ = true;  // whatever runs now is for another track
        if (!enabled_ || trackId_ <= 0 || path_.isEmpty() || dbFile_.empty()) {
            job_.reset();
        } else {
            job_ = Job{trackId_, path_.toUtf8().toStdString(), false};
        }
    }
    wake_.notify_all();
    if (!enabled_ || trackId_ <= 0) {
        setWorking(false);
    }
}

void WaveformController::setWorking(bool on) {
    if (on != working_) {
        working_ = on;
        emit workingChanged();
    }
}

void WaveformController::deliver(qlonglong trackId, std::vector<float> levels) {
    if (trackId != trackId_) {
        return;  // an answer for a track that is no longer playing
    }
    setWorking(false);
    QVariantList out;
    out.reserve(static_cast<qsizetype>(levels.size()));
    for (const float v : levels) {
        out << static_cast<double>(v);
    }
    levels_ = out;
    emit levelsChanged();
}

void WaveformController::run() {
    std::optional<core::library::Database> db;
    std::filesystem::path opened;
    while (true) {
        Job job;
        std::filesystem::path file;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stop_ || job_.has_value(); });
            if (stop_) {
                return;
            }
            job = *job_;
            job_.reset();
            cancel_ = false;
            file = dbFile_;
        }
        try {
            if (!db || opened != file) {
                db.emplace(file);  // its own connection (WAL: never blocks the library's writer)
                opened = file;
            }
            core::audio::WaveformStore store(*db);
            if (job.clearAll) {
                const int n = store.clear();
                qInfo() << "Forgot" << n << "waveforms";
                QMetaObject::invokeMethod(this, [this] { request(); }, Qt::QueuedConnection);
                continue;
            }
            auto bins = store.get(job.trackId);
            if (!bins) {
                QMetaObject::invokeMethod(this, [this, id = job.trackId] { if (id == trackId_) setWorking(true); }, Qt::QueuedConnection);
                std::string error;
                bins = core::audio::computeWaveform(job.path, cancel_, error);
                if (!bins) {
                    if (error != "cancelled") {
                        qWarning() << "No waveform for" << QString::fromStdString(job.path) << ":" << QString::fromStdString(error);
                        QMetaObject::invokeMethod(this, [this, id = job.trackId] { if (id == trackId_) setWorking(false); }, Qt::QueuedConnection);
                    }
                    continue;
                }
                store.put(job.trackId, *bins, QDateTime::currentSecsSinceEpoch());
            }
            auto levels = core::audio::waveformLevels(*bins, kLevels);
            QMetaObject::invokeMethod(
                this, [this, id = job.trackId, levels = std::move(levels)]() mutable { deliver(id, std::move(levels)); },
                Qt::QueuedConnection);
        } catch (const std::exception& e) {
            qWarning() << "Waveform:" << e.what();
            db.reset();
            QMetaObject::invokeMethod(this, [this] { setWorking(false); }, Qt::QueuedConnection);
        }
    }
}

}  // namespace mp::app
