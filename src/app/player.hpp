#pragma once

#include <QAbstractItemModel>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QHash>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <memory>
#include <optional>

#include <vector>

#include "core/audio/engine.hpp"
#include "core/playback/play_queue.hpp"
#include "core/playback/play_tracker.hpp"
#include "queue_model.hpp"

namespace mp::app {

// Exposed to QML as the singleton `Player`.
// Bridges the Qt-free engine to QML: commands go straight to the engine (they never block),
// engine events are re-posted to the UI thread, and the position is polled 10 times a second.
// Milestone 5: the list being played is a core::playback::PlayQueue (shuffle that keeps works whole, repeat, play next,
// add to queue, reorder; the end of the queue is a stop, D20). The engine only ever knows the current and the next track
// (D24); this class asks the queue for the next one every time something changes.
// `items`, `trackNames` and `currentIndex` describe the queue in play order (what plays next is what follows currentIndex).
// Milestone 6: a core::playback::PlayTracker adds up how long each library track was heard; when it stops being the
// audible track, a play that counts is announced with playFinished() (main.cpp hands it to Library.logPlay, D63).
class Player : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool playing READ playing NOTIFY stateChanged)
    Q_PROPERTY(bool paused READ paused NOTIFY stateChanged)
    Q_PROPERTY(QString folder READ folder NOTIFY trackListChanged)
    Q_PROPERTY(QStringList trackNames READ trackNames NOTIFY trackListChanged)
    Q_PROPERTY(int currentIndex READ currentIndex NOTIFY currentChanged)
    Q_PROPERTY(QString title READ title NOTIFY currentChanged)
    // Milestone 4: the playing track's map as given to playTracks() (artist, albumTitle, albumId, albumArtHash, albumYear, workId, ...).
    // Empty when nothing plays or the track came from openPath().
    Q_PROPERTY(QVariantMap current READ current NOTIFY currentChanged)
    // Milestone 4 (Now Playing): the whole list given to playTracks() (maps; empty for folder playback).
    Q_PROPERTY(QVariantList items READ items NOTIFY trackListChanged)
    // The queue after the playing track as a list model (the queue panel); `items` is the whole queue for the code that needs it all.
    Q_PROPERTY(QAbstractItemModel* upNext READ upNext CONSTANT)
    // Signal path card: lines {label, value} for Source / ReplayGain / Resample / Output / Result of the audible track.
    // M11: rebuilt whenever any of it changes (device reopened, volume to or from 100 %, ReplayGain setting).
    Q_PROPERTY(QVariantList signalPath READ signalPath NOTIFY signalPathChanged)
    // M11 (SPEC §5): true while nothing alters the samples on their way to the DAC (engine's PathVerdict).
    Q_PROPERTY(bool bitPerfect READ bitPerfect NOTIFY signalPathChanged)
    Q_PROPERTY(QString badge READ badge NOTIFY currentChanged)
    Q_PROPERTY(qint64 positionMs READ positionMs NOTIFY positionChanged)
    Q_PROPERTY(qint64 durationMs READ durationMs NOTIFY positionChanged)
    Q_PROPERTY(QString positionText READ positionText NOTIFY positionChanged)
    Q_PROPERTY(QString durationText READ durationText NOTIFY positionChanged)
    // `volume` is the level of the volume line (0..1), remembered between runs. Setting it also unmutes.
    Q_PROPERTY(qreal volume READ volume WRITE setVolume NOTIFY volumeChanged)
    // Muted: the engine plays at 0 (with the usual short ramp, so no click) while `volume` keeps the level to return to.
    // Every run starts unmuted.
    Q_PROPERTY(bool muted READ muted WRITE setMuted NOTIFY mutedChanged)
    Q_PROPERTY(int underruns READ underruns NOTIFY positionChanged)
    Q_PROPERTY(QString deviceText READ deviceText NOTIFY outputChanged)
    // ---- M11: output and ReplayGain settings (Settings → Playback), remembered between runs.
    // Playback devices [{id, name, isDefault}], the system default first; filled by refreshDevices() (in the background).
    Q_PROPERTY(QVariantList outputDevices READ outputDevices NOTIFY outputDevicesChanged)
    // The chosen device's id ("" = follow the system default).
    Q_PROPERTY(QString outputDevice READ outputDevice WRITE setOutputDevice NOTIFY outputChanged)
    Q_PROPERTY(bool exclusiveAvailable READ exclusiveAvailable CONSTANT)
    Q_PROPERTY(bool exclusive READ exclusive WRITE setExclusive NOTIFY outputChanged)
    Q_PROPERTY(bool dop READ dop WRITE setDop NOTIFY outputChanged)
    // Why the output is not what was asked for ("Exclusive mode not available (…)"), else "".
    Q_PROPERTY(QString outputNote READ outputNote NOTIFY outputChanged)
    // "off", "track", "album" or "auto" (album gain unless shuffle is on, D108).
    Q_PROPERTY(QString replayGain READ replayGain WRITE setReplayGain NOTIFY replayGainChanged)
    Q_PROPERTY(qreal preampDb READ preampDb WRITE setPreampDb NOTIFY replayGainChanged)
    Q_PROPERTY(qreal untaggedDb READ untaggedDb WRITE setUntaggedDb NOTIFY replayGainChanged)
    Q_PROPERTY(bool preventClipping READ preventClipping WRITE setPreventClipping NOTIFY replayGainChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY errorTextChanged)
    // Milestone 5.
    Q_PROPERTY(bool shuffle READ shuffle WRITE setShuffle NOTIFY shuffleChanged)
    // "off", "all" or "one".
    Q_PROPERTY(QString repeatMode READ repeatMode WRITE setRepeatMode NOTIFY repeatChanged)
    // Milestone 9 (SPEC §9, D20, D92): "Continue with similar music". When on and the queue is about to run out (repeat off),
    // the player asks for a few library tracks that sound like what was just played (autoplayWanted) and adds what comes back
    // (addAutoplay), labelled "Autoplay · similar to X". Off by default; remembered.
    Q_PROPERTY(bool autoplay READ autoplay WRITE setAutoplay NOTIFY autoplayChanged)

public:
    explicit Player(QObject* parent = nullptr);
    ~Player() override;

    bool playing() const { return state_ == core::audio::PlaybackState::Playing; }
    bool paused() const { return state_ == core::audio::PlaybackState::Paused; }
    QString folder() const { return folder_; }
    QStringList trackNames() const { return names_; }
    int currentIndex() const { return currentIndex_; }
    QString title() const;
    QVariantMap current() const;
    QVariantList items() const { return items_; }
    QAbstractItemModel* upNext() const { return upNext_; }
    QVariantList signalPath() const { return signalPath_; }
    QString badge() const { return badge_; }
    qint64 positionMs() const { return positionMs_; }
    qint64 durationMs() const { return durationMs_; }
    QString positionText() const;
    QString durationText() const;
    qreal volume() const { return volume_; }
    void setVolume(qreal volume);
    bool muted() const { return muted_; }
    void setMuted(bool muted);
    Q_INVOKABLE void toggleMute() { setMuted(!muted_); }
    int underruns() const { return static_cast<int>(underruns_); }
    QString deviceText() const { return deviceText_; }
    bool bitPerfect() const { return bitPerfect_; }
    QVariantList outputDevices() const { return outputDevices_; }
    QString outputDevice() const { return QString::fromStdString(output_.deviceId); }
    void setOutputDevice(const QString& id);
    bool exclusiveAvailable() const;
    bool exclusive() const { return output_.exclusive; }
    void setExclusive(bool on);
    bool dop() const { return output_.dop; }
    void setDop(bool on);
    QString outputNote() const { return outputNote_; }
    QString replayGain() const;
    void setReplayGain(const QString& mode);
    qreal preampDb() const { return rg_.preampDb; }
    void setPreampDb(qreal db);
    qreal untaggedDb() const { return rg_.untaggedDb; }
    void setUntaggedDb(qreal db);
    bool preventClipping() const { return rg_.preventClipping; }
    void setPreventClipping(bool on);
    // Lists the playback devices again (Settings → Playback opens it; also after plugging in a DAC).
    Q_INVOKABLE void refreshDevices();
    QString errorText() const { return errorText_; }
    bool shuffle() const { return queue_.shuffle(); }
    void setShuffle(bool on);
    QString repeatMode() const;
    void setRepeatMode(const QString& mode);
    bool autoplay() const { return autoplay_; }
    void setAutoplay(bool on);

    // A folder (plays from the first file) or a single file (plays its folder from that file).
    Q_INVOKABLE void openPath(const QString& path);
    Q_INVOKABLE void openUrl(const QUrl& url);
    // Milestone 3b test aid: plays library tracks, `items` being maps with "path" and "title" (what
    // Library.albumTracks() / Library.workTracks() return), starting at index `start`. `label` names the list.
    Q_INVOKABLE void playTracks(const QVariantList& items, int start, const QString& label);
    Q_INVOKABLE void playIndex(int index);
    Q_INVOKABLE void playPause();
    Q_INVOKABLE void next();
    Q_INVOKABLE void previous();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void seek(qint64 ms);
    Q_INVOKABLE void seekBy(qint64 deltaMs);

    // ---- Milestone 5: the queue. `items` are track maps as Library.albumTracks() returns them (path, title, id, ...).
    // Inserts after what is playing (after the whole work when a work is playing); starts playing when nothing is loaded.
    Q_INVOKABLE void playNext(const QVariantList& items);
    // Appends at the end of the queue; starts playing when nothing is loaded or the queue had finished.
    Q_INVOKABLE void addToQueue(const QVariantList& items);
    // `index` is a position in `items` (play order). The playing track cannot be removed.
    Q_INVOKABLE void removeFromQueue(int index);
    // Moves an upcoming track (positions in `items`); dragging in the queue panel.
    Q_INVOKABLE void moveInQueue(int from, int to);
    // Drops everything after the playing track.
    Q_INVOKABLE void clearQueue();
    // Moves `count` upcoming tracks starting at `from` (positions in `items`) as one block, so that it lands in front of the
    // track now at `before` (`before` = items.length: the end). The queue panel drags a whole work this way.
    Q_INVOKABLE void moveBlockInQueue(int from, int count, int before);
    Q_INVOKABLE void toggleShuffle();
    // Milestone 9: the answer to autoplayWanted(). `items` are track maps (Library.requestAutoplay builds them, each with an
    // `autoplayLabel`). Dropped when `token` is not the latest request or the queue is no longer about to end.
    Q_INVOKABLE void addAutoplay(const QVariantList& items, int token);
    // off -> all -> one -> off
    Q_INVOKABLE void cycleRepeat();

signals:
    void stateChanged();
    void trackListChanged();
    void currentChanged();
    void positionChanged();
    void volumeChanged();
    void mutedChanged();
    void errorTextChanged();
    void shuffleChanged();
    void repeatChanged();
    void autoplayChanged();
    void signalPathChanged();
    void outputChanged();
    void outputDevicesChanged();
    void replayGainChanged();
    // The playing track is the last one of the queue and Autoplay is on: `recentTrackIds` are the library tracks played last,
    // newest first (at most 5). main.cpp hands this to Library.requestAutoplay and the answer comes back to addAutoplay.
    void autoplayWanted(const QVariantList& recentTrackIds, int token);
    // A library track stopped being audible after enough of it was heard to count as a play (D63). `startedAt` is
    // Unix seconds, `playedMs` the time heard; `completed` = it reached its end by itself (not skipped or stopped).
    void playFinished(qlonglong trackId, qlonglong startedAt, qlonglong playedMs, bool completed);
    // A library track became the audible one (M8a: Last.fm "now playing"). Not sent for files outside the library.
    void trackAudible(qlonglong trackId);

private:
    class Listener;

    struct Entry {
        QString path;
        QString name;
        QVariantMap item;  // empty for folder playback
    };

    // Engine events, already moved to the UI thread. `ticket` is the engine's track id (see request()).
    void handleTrackStarted(std::uint64_t ticket);
    void handleStateChanged(core::audio::PlaybackState state);
    void handleEndOfQueue();
    void handleError(std::uint64_t ticket, const QString& message);
    void handleOutputChanged();

    // M11 (player_output.cpp).
    void loadAudioSettings();
    void saveAudioSettings() const;
    void applyOutput();
    void applyReplayGain();
    // Rebuilds the signal path card and deviceText from the engine's status; emits only when something changed.
    void refreshSignalPath(const core::audio::EngineStatus& status);

    void poll();
    // Loads a new list into the queue and starts at `start`.
    void load(const QVariantList& items, int start, const QString& label);
    std::vector<core::playback::QueueItem> makeItems(const QVariantList& items);
    void playUid(std::uint64_t uid);
    // Tells the engine what follows the playing track (one track of look-ahead, D24); does nothing when it already knows.
    void refreshNext();
    // The queue's next item, skipping files that already failed to open.
    std::optional<core::playback::QueueItem> nextPlayable() const;
    // Rebuilds items_/names_/uids_ from the queue (play order) and recomputes currentIndex_.
    void rebuildLists();
    void pruneEntries();
    void setCurrentAudible(std::uint64_t uid);
    // Hands the model behind `upNext` the tracks after currentIndex_ (it works out what changed).
    void syncUpNext();
    void saveModes() const;
    core::audio::TrackRequest request(std::uint64_t uid, std::uint64_t* ticketOut);
    void setError(const QString& text);
    // Ends the tracked play (if any) and announces it when it counts.
    void finishPlay(bool completed);

    QString folder_;
    core::playback::PlayQueue queue_;
    core::playback::PlayTracker tracker_;  // the audible track's heard time (M6)
    QHash<std::uint64_t, Entry> entries_;  // by queue uid
    std::uint64_t nextUid_ = 1;
    // The engine's track ids are tickets, one per time a track is handed over, so the same queue item can be asked for
    // twice (repeat one) and an event for an item we have since replaced is recognised and dropped.
    std::uint64_t nextTicket_ = 1;
    QHash<std::uint64_t, std::uint64_t> tickets_;  // ticket -> uid
    std::uint64_t pendingTicket_ = 0;              // asked to play, not audible yet
    std::uint64_t queuedTicket_ = 0;               // handed to the engine as "next"
    std::uint64_t queuedUid_ = 0;
    std::uint64_t currentUid_ = 0;                 // the audible track; 0 = none yet
    std::vector<std::uint64_t> badUids_;           // failed to open: skipped as "next"
    int errorStreak_ = 0;
    bool atEnd_ = false;                           // the queue ran out and playback stopped
    bool autoplay_ = false;
    int autoplayToken_ = 0;                        // the latest request; an older answer is dropped
    std::uint64_t autoplayAskedUid_ = 0;           // the last track autoplay was asked for (once per track)
    QList<qlonglong> recentIds_;                   // library tracks played last, newest first (at most 5)
    void maybeAskAutoplay(std::uint64_t uid);
    // Cached views for QML, in play order.
    QStringList names_;
    QVariantList items_;
    std::vector<std::uint64_t> uids_;
    int currentIndex_ = -1;
    QueueModel* upNext_ = nullptr;  // owned by this object (Qt parent)
    QString badge_;
    QVariantList signalPath_;
    qint64 positionMs_ = 0;
    qint64 durationMs_ = 0;
    qreal volume_ = 0.8;
    bool muted_ = false;
    void applyVolume();  // the engine gets 0 while muted, else volume_
    void saveVolume() const;
    QTimer volumeSaveTimer_;  // saves the level once a drag settles, not on every step
    std::uint64_t underruns_ = 0;
    QString deviceText_;
    core::audio::OutputSettings output_;
    core::audio::ReplayGainSettings rg_;
    QVariantList outputDevices_;
    QString outputNote_;
    bool bitPerfect_ = false;
    QString pathKey_;  // what the card was last built from
    bool listingDevices_ = false;
    QString errorText_;
    core::audio::PlaybackState state_ = core::audio::PlaybackState::Stopped;
    QTimer pollTimer_;

    // Order matters: the engine is destroyed first (its thread stops), then the listener.
    std::unique_ptr<Listener> listener_;
    std::unique_ptr<core::audio::Engine> engine_;
};

}  // namespace mp::app
