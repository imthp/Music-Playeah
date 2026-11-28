#pragma once

#include <QObject>
#include <QString>
#include <QThread>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <vector>

namespace mp::app {

// Exposed to QML as the singleton `Waveforms` (M10, D15, D100): the playing track's waveform for the progress bar.
// A waveform is read from the `waveforms` table or, the first time a track plays, computed on one low-priority background
// thread (the whole file is decoded at 11 kHz mono: about a second for an album track) and stored. While none is ready,
// QML shows the plain bar. Only the newest request matters: starting another track cancels a computation in progress.
// Nothing is computed while the progress style is the plain bar (`enabled` false).
class WaveformController : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(Waveforms)
    QML_SINGLETON

    // kLevels values 0..1 for the playing track, empty while there is none.
    Q_PROPERTY(QVariantList levels READ levels NOTIFY levelsChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY levelsChanged)
    // True while a waveform is being computed for the playing track.
    Q_PROPERTY(bool working READ working NOTIFY workingChanged)

public:
    static constexpr int kLevels = 600;

    explicit WaveformController(QObject* parent = nullptr);
    ~WaveformController() override;

    QVariantList levels() const { return levels_; }
    bool ready() const { return !levels_.isEmpty(); }
    bool working() const { return working_; }

    // main.cpp: the library database, before any track plays.
    void setDatabase(const std::filesystem::path& file);
    // The audible track (0 / empty when nothing plays or the file is outside the library: no waveform is stored for it).
    void setTrack(qlonglong trackId, const QString& path);
    void setEnabled(bool on);

    // Settings → Appearance: "Forget waveforms" (they are made again as tracks play).
    Q_INVOKABLE void forgetAll();

signals:
    void levelsChanged();
    void workingChanged();

private:
    struct Job {
        qlonglong trackId = 0;
        std::string path;
        bool clearAll = false;
    };
    void run();
    void request();
    void deliver(qlonglong trackId, std::vector<float> levels);
    void setWorking(bool on);

    QVariantList levels_;
    qlonglong trackId_ = 0;
    QString path_;
    bool enabled_ = false;
    bool working_ = false;

    std::filesystem::path dbFile_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<Job> job_;
    bool stop_ = false;
    std::atomic<bool> cancel_{false};
    QThread* worker_ = nullptr;  // low priority, owned here
};

}  // namespace mp::app
