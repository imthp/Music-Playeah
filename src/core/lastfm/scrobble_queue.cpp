#include "core/lastfm/scrobble_queue.hpp"

namespace mp::core::lastfm {

std::int64_t ScrobbleQueue::add(const Scrobble& s) {
    {
        auto check = db_.prepare("SELECT 1 FROM scrobble_queue WHERE artist = ?1 AND track = ?2 AND started_at = ?3");
        check.bind(1, s.artist).bind(2, s.track).bind(3, s.startedAt);
        if (check.step()) {
            return 0;
        }
    }
    auto ins = db_.prepare(
        "INSERT INTO scrobble_queue(artist, track, album, album_artist, track_no, started_at, duration_s) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)");
    ins.bind(1, s.artist).bind(2, s.track).bind(3, s.album).bind(4, s.albumArtist).bind(5, s.trackNumber).bind(6, s.startedAt)
        .bind(7, s.durationS);
    ins.run();
    return db_.lastInsertRowId();
}

std::optional<Scrobble> ScrobbleQueue::forTrack(std::int64_t trackId, std::int64_t startedAt) {
    auto s = db_.prepare(
        "SELECT t.artist, t.title, COALESCE(al.title, t.album, ''), COALESCE(NULLIF(t.album_artist, ''), al.album_artist, ''), "
        "t.track_no, t.duration_ms FROM v_tracks t LEFT JOIN albums al ON al.id = t.album_id WHERE t.id = ?1");
    s.bind(1, trackId);
    if (!s.step()) {
        return std::nullopt;
    }
    Scrobble out;
    out.artist = s.getText(0);
    out.track = s.getText(1);
    out.album = s.getText(2);
    out.albumArtist = s.getText(3);
    out.trackNumber = static_cast<int>(s.getInt(4));
    out.durationS = static_cast<int>((s.getInt(5) + 500) / 1000);
    out.startedAt = startedAt;
    if (out.artist.empty() || out.track.empty()) {
        return std::nullopt;
    }
    return out;
}

std::vector<QueuedScrobble> ScrobbleQueue::peek(int limit) {
    std::vector<QueuedScrobble> out;
    auto s = db_.prepare(
        "SELECT id, artist, track, album, album_artist, track_no, started_at, duration_s, attempts FROM scrobble_queue "
        "ORDER BY started_at, id LIMIT ?1");
    s.bind(1, limit);
    while (s.step()) {
        QueuedScrobble q;
        q.id = s.getInt(0);
        q.scrobble.artist = s.getText(1);
        q.scrobble.track = s.getText(2);
        q.scrobble.album = s.getText(3);
        q.scrobble.albumArtist = s.getText(4);
        q.scrobble.trackNumber = static_cast<int>(s.getInt(5));
        q.scrobble.startedAt = s.getInt(6);
        q.scrobble.durationS = static_cast<int>(s.getInt(7));
        q.attempts = static_cast<int>(s.getInt(8));
        out.push_back(std::move(q));
    }
    return out;
}

void ScrobbleQueue::remove(const std::vector<std::int64_t>& ids) {
    library::Transaction tx(db_);
    auto s = db_.prepare("DELETE FROM scrobble_queue WHERE id = ?1");
    for (const std::int64_t id : ids) {
        s.bind(1, id);
        s.run();
    }
    tx.commit();
}

void ScrobbleQueue::countAttempt(const std::vector<std::int64_t>& ids) {
    library::Transaction tx(db_);
    auto s = db_.prepare("UPDATE scrobble_queue SET attempts = attempts + 1 WHERE id = ?1");
    for (const std::int64_t id : ids) {
        s.bind(1, id);
        s.run();
    }
    tx.commit();
}

std::int64_t ScrobbleQueue::size() { return db_.scalarInt("SELECT COUNT(*) FROM scrobble_queue"); }

int ScrobbleQueue::dropOlderThan(std::int64_t cutoff) {
    auto s = db_.prepare("DELETE FROM scrobble_queue WHERE started_at < ?1");
    s.bind(1, cutoff);
    s.run();
    return db_.changes();
}

void ScrobbleQueue::clear() { db_.exec("DELETE FROM scrobble_queue"); }

}  // namespace mp::core::lastfm
