#include "player.hpp"

#include <QCollator>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirListing>
#include <QFileInfo>
#include <QMetaObject>
#include <QSet>
#include <QSettings>

#include <algorithm>
#include <iterator>
#include <utility>

#include "core/format.hpp"

namespace mp::app {

using core::audio::PlaybackState;
using core::audio::TrackRequest;

namespace {

// Now Playing's signal path card (v1: WASAPI shared, float32, resampled to the device rate; SPEC §5).
QVariantList describeSignalPath(const core::audio::TrackInfo& info, int outputRate, const std::string& device) {
    auto line = [](const char* label, const QString& value) {
        return QVariantMap{{QStringLiteral("label"), QString::fromLatin1(label)}, {QStringLiteral("value"), value}};
    };
    const QString khz = QString::fromStdString(core::formatKilohertz(info.sampleRate));
    const QString outKhz = QString::fromStdString(core::formatKilohertz(outputRate));
    QStringList source{QString::fromStdString(info.codec)};
    if (info.dsd) {
        source << QStringLiteral("DSD%1").arg(info.sampleRate / 44'100);
    } else {
        if (info.bitDepth > 0) {
            source << QStringLiteral("%1-bit").arg(info.bitDepth);
        } else if (info.bitrateKbps > 0) {
            source << QStringLiteral("%1 kbps").arg(info.bitrateKbps);
        }
        source << khz + QStringLiteral(" kHz");
    }
    source << (info.channels == 1 ? QStringLiteral("mono") : info.channels == 2 ? QStringLiteral("stereo")
                                                                                 : QStringLiteral("%1 channels").arg(info.channels));
    QString resample;
    if (info.dsd) {
        resample = QStringLiteral("DSD → PCM %1 kHz").arg(outKhz);
    } else if (outputRate > 0 && info.sampleRate != outputRate) {
        resample = QStringLiteral("%1 → %2 kHz").arg(khz, outKhz);
    } else {
        resample = QStringLiteral("None");
    }
    return {line("Source", source.join(QStringLiteral(" · "))),
            line("Resample", resample),
#ifdef _WIN32
            line("Output", QString::fromStdString(device) + QStringLiteral(" · WASAPI shared · 32-bit float"))};
#else
            line("Output", QString::fromStdString(device) + QStringLiteral(" · shared · 32-bit float"))};
#endif
}

const QStringList kAudioPatterns = {"*.flac", "*.mp3", "*.m4a", "*.aac", "*.alac", "*.dsf", "*.dff",
                                    "*.wav",  "*.aif", "*.aiff", "*.ogg", "*.oga", "*.opus", "*.wv", "*.ape"};

// Audio files in `folder` and its subfolders (CD1/CD2...), in natural order ("2" before "10").
QStringList audioFilesIn(const QString& folder) {
    // QDirListing (Qt 6.8+) replaces the deprecated QDirIterator. Recursive goes into every
    // subfolder; the name filters only pick which files are returned.
    QStringList files;
    using F = QDirListing::IteratorFlag;
    for (const auto& entry : QDirListing(folder, kAudioPatterns, F::Recursive | F::FilesOnly)) {
        files << entry.filePath();
    }
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(files.begin(), files.end(),
              [&](const QString& a, const QString& b) { return collator.compare(a, b) < 0; });
    return files;
}

}  // namespace

// Receives engine events on the engine thread and re-posts them to the Player's (UI) thread.
// Qt drops a queued call whose context object was deleted, so nothing runs after ~Player.
class Player::Listener : public core::audio::EngineListener {
public:
    explicit Listener(Player* player) : player_(player) {}

    void onTrackStarted(std::uint64_t id) override {
        QMetaObject::invokeMethod(player_, [p = player_, id] { p->handleTrackStarted(id); }, Qt::QueuedConnection);
    }
    void onStateChanged(PlaybackState state) override {
        QMetaObject::invokeMethod(player_, [p = player_, state] { p->handleStateChanged(state); }, Qt::QueuedConnection);
    }
    void onEndOfQueue() override {
        QMetaObject::invokeMethod(player_, [p = player_] { p->handleEndOfQueue(); }, Qt::QueuedConnection);
    }
    void onError(std::uint64_t id, const std::string& message) override {
        const QString text = QString::fromStdString(message);
        QMetaObject::invokeMethod(player_, [p = player_, id, text] { p->handleError(id, text); }, Qt::QueuedConnection);
    }

private:
    Player* player_;
};

namespace {

// Items that share a non-zero unit stay together when the queue is shuffled: the movements of one recording of a work.
// The key is built from the work and the album, so two recordings of one work are two units (SPEC §7b).
std::uint64_t unitOf(const QVariantMap& item) {
    const auto workId = static_cast<std::uint64_t>(item.value(QStringLiteral("workId")).toLongLong());
    if (workId == 0) {
        return 0;
    }
    const auto albumId = static_cast<std::uint64_t>(item.value(QStringLiteral("albumId")).toLongLong());
    return (workId << 32) | (albumId & 0xFFFFFFFFu);
}

}  // namespace

Player::Player(QObject* parent)
    : QObject(parent),
      listener_(std::make_unique<Listener>(this)),
      engine_(std::make_unique<core::audio::Engine>(listener_.get())) {
    upNext_ = new QueueModel(this);
    {
        // The volume level is remembered between runs; mute is not (every run starts unmuted).
        QSettings settings;
        bool ok = false;
        const double saved = settings.value(QStringLiteral("player/volume")).toDouble(&ok);
        if (ok) {
            volume_ = std::clamp(saved, 0.0, 1.0);
        }
    }
    engine_->setVolume(static_cast<float>(volume_));
    volumeSaveTimer_.setSingleShot(true);
    volumeSaveTimer_.setInterval(500);
    connect(&volumeSaveTimer_, &QTimer::timeout, this, &Player::saveVolume);
    std::string error;
    if (engine_->start(error)) {
        deviceText_ = QStringLiteral("%1 · %2 kHz shared")
                          .arg(QString::fromStdString(engine_->deviceName()),
                               QString::fromStdString(core::formatKilohertz(engine_->outputRate())));
    } else {
        deviceText_ = QStringLiteral("No audio device");
        errorText_ = QString::fromStdString(error);
    }

    // Shuffle and repeat are remembered between runs (same "player" group as the time display, TransportBar.qml).
    QSettings settings;
    settings.beginGroup(QStringLiteral("player"));
    queue_.setShuffle(settings.value(QStringLiteral("shuffle"), false).toBool());
    setRepeatMode(settings.value(QStringLiteral("repeat"), QStringLiteral("off")).toString());
    autoplay_ = settings.value(QStringLiteral("autoplay"), false).toBool();

    pollTimer_.setInterval(100);  // SPEC §4: position updates ~10 per second
    connect(&pollTimer_, &QTimer::timeout, this, &Player::poll);
    pollTimer_.start();

    // Quitting in the middle of a track still logs it (while QML and the library are alive to receive it).
    if (auto* app = QCoreApplication::instance()) {
        connect(app, &QCoreApplication::aboutToQuit, this, [this] { finishPlay(false); });
    }
}

Player::~Player() {
    if (volumeSaveTimer_.isActive()) {
        saveVolume();  // a change in the last half second
    }
}

// ------------------------------------------------------------------ properties

QString Player::title() const {
    if (currentIndex_ < 0 || currentIndex_ >= names_.size()) {
        return {};
    }
    return names_.at(currentIndex_);
}

QVariantMap Player::current() const {
    if (currentIndex_ < 0 || currentIndex_ >= items_.size()) {
        return {};
    }
    return items_.at(currentIndex_).toMap();
}

QString Player::positionText() const { return QString::fromStdString(core::formatDuration(positionMs_)); }
QString Player::durationText() const { return QString::fromStdString(core::formatDuration(durationMs_)); }

void Player::setVolume(qreal volume) {
    volume = std::clamp(volume, 0.0, 1.0);
    // Dragging the line (or the wheel over it) while muted unmutes, even when the level does not change.
    setMuted(false);
    if (qFuzzyCompare(volume_ + 1.0, volume + 1.0)) {
        return;
    }
    volume_ = volume;
    applyVolume();
    volumeSaveTimer_.start();
    emit volumeChanged();
}

void Player::setMuted(bool muted) {
    if (muted == muted_) {
        return;
    }
    muted_ = muted;
    applyVolume();
    emit mutedChanged();
}

void Player::saveVolume() const {
    QSettings settings;
    settings.setValue(QStringLiteral("player/volume"), volume_);
}

void Player::applyVolume() {
    // The renderer ramps every gain change (renderer.hpp), so going to 0 and back never clicks.
    engine_->setVolume(muted_ ? 0.0f : static_cast<float>(volume_));
}

QString Player::repeatMode() const {
    switch (queue_.repeat()) {
        case core::playback::RepeatMode::All: return QStringLiteral("all");
        case core::playback::RepeatMode::One: return QStringLiteral("one");
        case core::playback::RepeatMode::Off: break;
    }
    return QStringLiteral("off");
}

void Player::setRepeatMode(const QString& mode) {
    using core::playback::RepeatMode;
    const RepeatMode next = mode == QLatin1String("all") ? RepeatMode::All : mode == QLatin1String("one") ? RepeatMode::One : RepeatMode::Off;
    if (next == queue_.repeat()) {
        return;
    }
    queue_.setRepeat(next);
    refreshNext();  // what follows the last track changed
    saveModes();
    emit repeatChanged();
}

void Player::setShuffle(bool on) {
    if (on == queue_.shuffle()) {
        return;
    }
    queue_.setShuffle(on);
    rebuildLists();
    refreshNext();
    saveModes();
    emit shuffleChanged();
}

void Player::toggleShuffle() { setShuffle(!queue_.shuffle()); }

void Player::cycleRepeat() {
    const QString mode = repeatMode();
    setRepeatMode(mode == QLatin1String("off") ? QStringLiteral("all") : mode == QLatin1String("all") ? QStringLiteral("one") : QStringLiteral("off"));
}

void Player::saveModes() const {
    QSettings settings;
    settings.beginGroup(QStringLiteral("player"));
    settings.setValue(QStringLiteral("shuffle"), queue_.shuffle());
    settings.setValue(QStringLiteral("repeat"), repeatMode());
    settings.setValue(QStringLiteral("autoplay"), autoplay_);
}

void Player::setAutoplay(bool on) {
    if (on == autoplay_) {
        return;
    }
    autoplay_ = on;
    saveModes();
    emit autoplayChanged();
    if (on && currentUid_ != 0) {
        autoplayAskedUid_ = 0;  // turned on while the last track plays: ask now
        maybeAskAutoplay(currentUid_);
    }
}

void Player::maybeAskAutoplay(std::uint64_t uid) {
    if (!autoplay_ || uid == 0 || autoplayAskedUid_ == uid || recentIds_.isEmpty()) {
        return;
    }
    if (queue_.repeat() != core::playback::RepeatMode::Off || queue_.peekNext()) {
        return;  // something follows
    }
    autoplayAskedUid_ = uid;
    QVariantList recent;
    for (const qlonglong id : recentIds_) {
        recent << id;
    }
    emit autoplayWanted(recent, ++autoplayToken_);
}

void Player::addAutoplay(const QVariantList& items, int token) {
    if (!autoplay_ || token != autoplayToken_ || items.isEmpty()) {
        return;
    }
    // Something else was queued meanwhile (or repeat was turned on): the user's own choice wins.
    if (!atEnd_ && (queue_.repeat() != core::playback::RepeatMode::Off || queue_.peekNext())) {
        return;
    }
    addToQueue(items);
}

// ------------------------------------------------------------------ loading a list

std::vector<core::playback::QueueItem> Player::makeItems(const QVariantList& items) {
    std::vector<core::playback::QueueItem> out;
    for (const QVariant& v : items) {
        const QVariantMap map = v.toMap();
        const QString path = map.value(QStringLiteral("path")).toString();
        if (path.isEmpty()) {
            continue;
        }
        const std::uint64_t uid = nextUid_++;
        entries_.insert(uid, Entry{path, map.value(QStringLiteral("title")).toString(), map});
        out.push_back({uid, unitOf(map)});
    }
    return out;
}

void Player::load(const QVariantList& items, int start, const QString& label) {
    entries_.clear();
    badUids_.clear();
    errorStreak_ = 0;
    folder_ = label;
    // `start` indexes the given list; makeItems skips entries without a path, so find the start entry by counting.
    int kept = 0;
    int startKept = 0;
    for (int i = 0; i < items.size(); ++i) {
        if (items.at(i).toMap().value(QStringLiteral("path")).toString().isEmpty()) {
            continue;
        }
        if (i == start) {
            startKept = kept;
        }
        ++kept;
    }
    auto list = makeItems(items);
    queue_.reset(std::move(list), static_cast<std::size_t>(startKept));
    currentUid_ = 0;
    rebuildLists();
    emit currentChanged();
    if (queue_.empty()) {
        setError(QStringLiteral("Nothing to play"));
        return;
    }
    setError({});
    playUid(queue_.current()->uid);
}

// ------------------------------------------------------------------ commands

void Player::openUrl(const QUrl& url) { openPath(url.toLocalFile()); }

void Player::openPath(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists()) {
        setError(QStringLiteral("Not found: %1").arg(path));
        return;
    }
    const QString folder = info.isDir() ? info.absoluteFilePath() : info.absolutePath();
    const QStringList files = audioFilesIn(folder);
    const QString nativeFolder = QDir::toNativeSeparators(folder);
    if (files.isEmpty()) {
        load({}, 0, nativeFolder);
        setError(QStringLiteral("No audio files in %1").arg(nativeFolder));
        return;
    }
    // Folder playback: maps with only a path and a title (the file name relative to the folder).
    QVariantList list;
    const QDir base(folder);
    for (const QString& p : files) {
        list << QVariantMap{{QStringLiteral("path"), p}, {QStringLiteral("title"), QDir::toNativeSeparators(base.relativeFilePath(p))}};
    }
    const int start = info.isDir() ? 0 : std::max(0, static_cast<int>(files.indexOf(info.absoluteFilePath())));
    load(list, start, nativeFolder);
    // Folder items carry no library data: `current` and `items` stay empty for them, as before milestone 5.
    for (auto& entry : entries_) {
        entry.item.clear();
    }
    rebuildLists();
}

void Player::playTracks(const QVariantList& items, int start, const QString& label) {
    load(items, std::clamp(start, 0, std::max(0, static_cast<int>(items.size()) - 1)), label);
}

void Player::playIndex(int index) {
    if (index < 0 || index >= static_cast<int>(uids_.size())) {
        return;
    }
    playUid(uids_[static_cast<std::size_t>(index)]);
}

void Player::playUid(std::uint64_t uid) {
    if (!entries_.contains(uid)) {
        return;
    }
    finishPlay(false);  // whatever was audible was cut short by this "play now"
    queue_.jumpTo(uid);
    atEnd_ = false;
    tickets_.clear();  // events of whatever played before are of no interest now
    queuedTicket_ = 0;
    queuedUid_ = 0;
    std::uint64_t ticket = 0;
    const auto req = request(uid, &ticket);
    pendingTicket_ = ticket;
    engine_->play(req);
    refreshNext();
}

void Player::playPause() {
    switch (state_) {
        case PlaybackState::Playing: engine_->pause(); break;
        case PlaybackState::Paused: engine_->resume(); break;
        case PlaybackState::Stopped:
            if (queue_.empty()) {
                break;
            }
            if (atEnd_ || !queue_.current()) {
                playUid(queue_.items().front().uid);  // the queue ran out: start it again
            } else {
                playUid(queue_.current()->uid);
            }
            break;
    }
}

void Player::next() {
    if (queue_.empty()) {
        return;
    }
    if (const auto n = queue_.advance(false)) {
        playUid(n->uid);
    } else {
        finishPlay(false);
        engine_->stop();  // end of the queue is a stop (D20)
        atEnd_ = true;
    }
}

void Player::previous() {
    // Like most players: the first press restarts the track, a quick second press goes back.
    if (positionMs_ > 3000) {
        seek(0);
    } else if (const auto p = queue_.previous()) {
        playUid(p->uid);
    } else {
        seek(0);
    }
}

void Player::stop() {
    finishPlay(false);
    engine_->stop();
}

void Player::seek(qint64 ms) {
    engine_->seek(ms);
    tracker_.seeked();
    positionMs_ = std::clamp<qint64>(ms, 0, durationMs_ > 0 ? durationMs_ : ms);  // instant feedback
    emit positionChanged();
}

void Player::seekBy(qint64 deltaMs) { seek(positionMs_ + deltaMs); }

// ------------------------------------------------------------------ the queue

void Player::playNext(const QVariantList& items) {
    auto list = makeItems(items);
    if (list.empty()) {
        return;
    }
    if (queue_.empty()) {
        QVariantList copy = items;
        entries_.clear();  // makeItems added them; load() starts over with the same maps
        load(copy, 0, QStringLiteral("Queue"));
        return;
    }
    queue_.playNext(list);
    rebuildLists();
    refreshNext();
    if (atEnd_) {  // the queue had finished: what was added plays now
        playUid(list.front().uid);
    }
}

void Player::addToQueue(const QVariantList& items) {
    auto list = makeItems(items);
    if (list.empty()) {
        return;
    }
    if (queue_.empty()) {
        QVariantList copy = items;
        entries_.clear();
        load(copy, 0, QStringLiteral("Queue"));
        return;
    }
    queue_.append(list);
    rebuildLists();
    refreshNext();
    if (atEnd_) {
        playUid(list.front().uid);
    }
}

void Player::removeFromQueue(int index) {
    if (index < 0 || index >= static_cast<int>(uids_.size())) {
        return;
    }
    if (queue_.remove(uids_[static_cast<std::size_t>(index)])) {
        pruneEntries();
        rebuildLists();
        refreshNext();
    }
}

void Player::moveInQueue(int from, int to) {
    if (from < 0 || from >= static_cast<int>(uids_.size()) || to < 0) {
        return;
    }
    if (queue_.moveUpcoming(uids_[static_cast<std::size_t>(from)], static_cast<std::size_t>(to))) {
        rebuildLists();
        refreshNext();
    }
}

void Player::moveBlockInQueue(int from, int count, int before) {
    if (from < 0 || count <= 0 || from + count > static_cast<int>(uids_.size()) || before < 0) {
        return;
    }
    if (queue_.moveUpcomingBlock(uids_[static_cast<std::size_t>(from)], static_cast<std::size_t>(count), static_cast<std::size_t>(before))) {
        rebuildLists();
        refreshNext();
    }
}

void Player::clearQueue() {
    queue_.clearUpcoming();
    pruneEntries();
    rebuildLists();
    refreshNext();
}

void Player::pruneEntries() {
    QSet<std::uint64_t> keep;
    for (const auto& item : queue_.items()) {
        keep.insert(item.uid);
    }
    for (auto it = entries_.begin(); it != entries_.end();) {
        it = keep.contains(it.key()) ? std::next(it) : entries_.erase(it);
    }
}

void Player::rebuildLists() {
    names_.clear();
    items_.clear();
    uids_.clear();
    for (const auto& item : queue_.items()) {
        const auto it = entries_.constFind(item.uid);
        names_ << (it != entries_.constEnd() ? it->name : QString());
        items_ << (it != entries_.constEnd() ? QVariant(it->item) : QVariant(QVariantMap()));
        uids_.push_back(item.uid);
    }
    const auto at = currentUid_ != 0 ? queue_.indexOf(currentUid_) : std::nullopt;
    currentIndex_ = at ? static_cast<int>(*at) : -1;
    syncUpNext();
    emit trackListChanged();
    emit currentChanged();
}

void Player::syncUpNext() {
    std::vector<QueueModel::Row> rows;
    const auto first = static_cast<std::size_t>(currentIndex_ + 1);  // currentIndex_ -1 (nothing audible yet): the whole queue is up next
    for (std::size_t i = first; i < uids_.size(); ++i) {
        const auto it = entries_.constFind(uids_[i]);
        rows.push_back({uids_[i], it != entries_.constEnd() ? it->item : QVariantMap()});
    }
    upNext_->setRows(std::move(rows));
}

// ------------------------------------------------------------------ engine events

void Player::setCurrentAudible(std::uint64_t uid) {
    currentUid_ = uid;
    const auto at = queue_.indexOf(uid);
    currentIndex_ = at ? static_cast<int>(*at) : -1;
    syncUpNext();
}

void Player::handleTrackStarted(std::uint64_t ticket) {
    const auto found = tickets_.constFind(ticket);
    if (found == tickets_.constEnd()) {
        return;  // a track we have already replaced
    }
    const std::uint64_t uid = found.value();
    if (!entries_.contains(uid)) {
        return;
    }
    // The track before this one is over: it ran into this one by itself (the gapless hand-over) or was replaced.
    if (tracker_.active() && tracker_.ticket() != ticket) {
        finishPlay(ticket == queuedTicket_);
    }
    if (ticket == queuedTicket_) {
        // Playback crossed into the track we gave the engine as "next": the queue moves on to it. Items skipped
        // because they could not be opened sit in between, so step until the queue is there.
        queuedTicket_ = 0;
        queuedUid_ = 0;
        if (!queue_.current() || queue_.current()->uid != uid) {
            bool reached = false;
            for (std::size_t i = 0; i <= queue_.size() && !reached; ++i) {
                const auto n = queue_.advance(true);
                reached = n && n->uid == uid;
            }
            if (!reached) {
                queue_.jumpTo(uid);
            }
        }
    }
    if (ticket == pendingTicket_) {
        pendingTicket_ = 0;
    }
    errorStreak_ = 0;
    atEnd_ = false;
    const auto before = uids_;
    std::vector<std::uint64_t> now;
    for (const auto& item : queue_.items()) {
        now.push_back(item.uid);
    }
    setCurrentAudible(uid);
    if (now != before) {  // a new lap with shuffle on reorders the queue
        rebuildLists();
    }

    const auto status = engine_->status();
    const bool known = status.hasTrack && status.trackId == ticket;
    badge_ = known ? QString::fromStdString(core::formatBadge(status.info)) : QString();
    signalPath_ = known ? describeSignalPath(status.info, engine_->outputRate(), engine_->deviceName()) : QVariantList{};
    if (tracker_.ticket() != ticket) {
        const QVariantMap& item = entries_.value(uid).item;  // empty for folder playback: not tracked
        qint64 duration = item.value(QStringLiteral("durationMs")).toLongLong();
        if (duration <= 0 && known) {
            duration = status.durationMs;
        }
        const qlonglong libraryId = item.value(QStringLiteral("id")).toLongLong();
        tracker_.start(ticket, libraryId, duration, QDateTime::currentSecsSinceEpoch(), known ? status.positionMs : 0);
        if (libraryId > 0) {
            recentIds_.removeAll(libraryId);
            recentIds_.prepend(libraryId);
            while (recentIds_.size() > 5) {
                recentIds_.removeLast();
            }
            emit trackAudible(libraryId);
        }
    }
    emit currentChanged();
    refreshNext();  // keeps one track of look-ahead for gapless playback
    maybeAskAutoplay(uid);  // the last track of the queue is audible: Autoplay (M9) lines up what comes next
}

void Player::handleStateChanged(PlaybackState state) {
    state_ = state;
    emit stateChanged();
}

void Player::handleEndOfQueue() {
    // The event travelled from the engine thread: only believe it if nothing was started since.
    atEnd_ = engine_->status().state == PlaybackState::Stopped;
    if (atEnd_) {
        finishPlay(true);  // the last track played to its end
    }
    poll();
}

void Player::handleError(std::uint64_t ticket, const QString& message) {
    const auto found = tickets_.constFind(ticket);
    if (found == tickets_.constEnd()) {
        return;
    }
    const std::uint64_t uid = found.value();
    const QString name = entries_.contains(uid) ? entries_.value(uid).name : QString();
    setError(QStringLiteral("%1: %2").arg(name, message));
    badUids_.push_back(uid);
    ++errorStreak_;

    if (ticket == pendingTicket_) {
        // The track we asked to play now: try the one after it. Bounded, so a queue of unreadable files with repeat on stops.
        pendingTicket_ = 0;
        if (errorStreak_ > static_cast<int>(queue_.size())) {
            engine_->stop();
            return;
        }
        if (const auto n = queue_.advance(false)) {
            playUid(n->uid);
        } else {
            engine_->stop();
            atEnd_ = true;
        }
    } else if (ticket == queuedTicket_) {
        // The pre-opened next track: leave it out and hand the engine the one after it.
        queuedTicket_ = 0;
        queuedUid_ = 0;
        refreshNext();
    }
}

// ------------------------------------------------------------------ helpers

void Player::poll() {
    const auto s = engine_->status();
    if (s.hasTrack) {
        tracker_.tick(s.trackId, s.positionMs, s.state == PlaybackState::Playing);
    }
    if (s.state != state_) {
        state_ = s.state;
        emit stateChanged();
    }
    if (s.positionMs != positionMs_ || s.durationMs != durationMs_ || s.underruns != underruns_) {
        positionMs_ = s.positionMs;
        durationMs_ = s.durationMs;
        underruns_ = s.underruns;
        emit positionChanged();
    }
}

std::optional<core::playback::QueueItem> Player::nextPlayable() const {
    auto isBad = [this](std::uint64_t uid) { return std::find(badUids_.begin(), badUids_.end(), uid) != badUids_.end(); };
    auto next = queue_.peekNext();
    if (!next || !isBad(next->uid)) {
        return next;
    }
    // Look further ahead on a copy; the real queue only moves when playback gets there.
    core::playback::PlayQueue probe = queue_;
    for (std::size_t i = 0; i <= probe.size(); ++i) {
        probe.advance(true);
        next = probe.peekNext();
        if (!next) {
            return std::nullopt;
        }
        if (!isBad(next->uid)) {
            return next;
        }
    }
    return std::nullopt;
}

void Player::refreshNext() {
    const auto next = nextPlayable();
    if (!next || !entries_.contains(next->uid)) {
        if (queuedTicket_ != 0 || queuedUid_ != 0) {
            engine_->setNext(std::nullopt);
            queuedTicket_ = 0;
            queuedUid_ = 0;
        }
        return;
    }
    if (queuedTicket_ != 0 && queuedUid_ == next->uid) {
        return;  // the engine already has it
    }
    std::uint64_t ticket = 0;
    const auto req = request(next->uid, &ticket);
    queuedTicket_ = ticket;
    queuedUid_ = next->uid;
    engine_->setNext(req);
}

TrackRequest Player::request(std::uint64_t uid, std::uint64_t* ticketOut) {
    const std::uint64_t ticket = nextTicket_++;
    tickets_.insert(ticket, uid);
    // Only the audible, the pending and the queued tickets matter; forget the rest.
    for (auto it = tickets_.begin(); it != tickets_.end();) {
        const bool keep = it.key() == ticket || it.key() == pendingTicket_ || it.key() == queuedTicket_;
        it = keep ? std::next(it) : tickets_.erase(it);
    }
    if (ticketOut) {
        *ticketOut = ticket;
    }
    return TrackRequest{ticket, entries_.value(uid).path.toUtf8().toStdString()};
}

void Player::finishPlay(bool completed) {
    if (const auto play = tracker_.finish(completed)) {
        emit playFinished(play->trackId, play->startedAt, play->playedMs, play->completed);
    }
}

void Player::setError(const QString& text) {
    if (text != errorText_) {
        errorText_ = text;
        emit errorTextChanged();
    }
}

}  // namespace mp::app
