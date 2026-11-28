#pragma once

#include <QHash>
#include <QThreadPool>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <deque>
#include <QSet>
#include <memory>
#include <optional>
#include <vector>

#include "core/library/artist_info.hpp"
#include "core/library/history.hpp"
#include "core/library/library.hpp"
#include "core/library/likes.hpp"
#include "core/library/online_cache.hpp"
#include "core/library/overrides.hpp"
#include "core/library/playlists.hpp"
#include "core/library/release.hpp"
#include "core/library/release_match.hpp"
#include "core/library/scanner.hpp"
#include "core/library/search.hpp"
#include "core/library/search_load.hpp"
#include "core/library/work_edits.hpp"
#include "core/library/work_tree.hpp"
#include "online_client.hpp"

namespace mp::app {

// The stats page's data on its way from the stats thread to QML (library_controller_history.cpp).
namespace stats_detail {
struct ChosenPeriod;
struct StatsData;
struct HourData;
struct BarsData;
}  // namespace stats_detail

// Milestone 3a test controller, exposed to QML as the singleton `Library`.
// Bridges the Qt-free core::library::Library (database, watched folders, counts) and Scanner
// (own threads) to QML. Scanner callbacks arrive on scanner threads and are re-posted to the UI
// thread; all database access from here happens on the UI thread (the scanner has its own connections).
// The real library models (albums, artists, songs) come in milestone 4.
class LibraryController : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(Library)
    QML_SINGLETON

    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(QString databasePath READ databasePath CONSTANT)
    Q_PROPERTY(QStringList folders READ folders NOTIFY foldersChanged)
    Q_PROPERTY(bool scanning READ scanning NOTIFY scanningChanged)
    Q_PROPERTY(bool indeterminate READ indeterminate NOTIFY progressChanged)
    Q_PROPERTY(qreal progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString progressText READ progressText NOTIFY progressChanged)
    Q_PROPERTY(int trackCount READ trackCount NOTIFY countsChanged)
    Q_PROPERTY(int albumCount READ albumCount NOTIFY countsChanged)
    Q_PROPERTY(int artistCount READ artistCount NOTIFY countsChanged)
    Q_PROPERTY(int missingCount READ missingCount NOTIFY countsChanged)
    Q_PROPERTY(QString summaryText READ summaryText NOTIFY summaryChanged)
    Q_PROPERTY(QStringList problems READ problems NOTIFY summaryChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY errorTextChanged)
    // Milestone 3b: bumps whenever the database content changed (scan finished, folder removed), so QML
    // bindings that read `revision` re-run their queries.
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)
    Q_PROPERTY(QString worksSummary READ worksSummary NOTIFY revisionChanged)
    // Milestone 4b: bumps whenever a like is added or removed (or the likes were reloaded after a scan), so QML
    // bindings that read `likesRevision` re-ask isLiked(). See LikeState.qml.
    Q_PROPERTY(int likesRevision READ likesRevision NOTIFY likesChanged)
    // Milestone 5: bumps whenever a playlist is created, renamed, deleted or its tracks change.
    Q_PROPERTY(int playlistsRevision READ playlistsRevision NOTIFY playlistsChanged)
    // Milestone 6: bumps whenever a play is logged or taken out of the history.
    Q_PROPERTY(int historyRevision READ historyRevision NOTIFY historyChanged)
    // Milestone 8b (D69): listening done outside this app, read back from Last.fm. `externalPlays` = how many such plays are
    // stored (matched ones are ordinary plays); `includeExternal` = the stats page counts them (a setting, on by default).
    Q_PROPERTY(bool includeExternal READ includeExternal WRITE setIncludeExternal NOTIFY externalChanged)
    Q_PROPERTY(int externalPlays READ externalPlays NOTIFY externalChanged)
    // Milestone 9 (D92-D94): online info on artist / composer pages (a setting, on by default; off = no requests at all) and the
    // For You page: `forYou` = {albums, tracks, discover, offline, noSeeds, status, builtAt}.
    Q_PROPERTY(bool onlineInfo READ onlineInfo WRITE setOnlineInfo NOTIFY onlineInfoChanged)
    Q_PROPERTY(QVariantMap forYou READ forYou NOTIFY forYouChanged)
    Q_PROPERTY(bool forYouBusy READ forYouBusy NOTIFY forYouChanged)
    Q_PROPERTY(QString forYouStatus READ forYouStatus NOTIFY forYouChanged)
    // Milestone 7a: true while a MusicBrainz / Cover Art Archive request of the fix-metadata dialog is under way.
    Q_PROPERTY(bool metadataBusy READ metadataBusy NOTIFY metadataBusyChanged)
    // Milestone 7b: a Discogs personal token is stored (QSettings, never in the database or the cache).
    Q_PROPERTY(bool discogsTokenSet READ discogsTokenSet NOTIFY discogsChanged)
    // Milestone 7b: MusicBrainz collections are being looked up in the background; the text says how far.
    Q_PROPERTY(bool collectionsBusy READ collectionsBusy NOTIFY collectionsChanged)
    Q_PROPERTY(QString collectionsText READ collectionsText NOTIFY collectionsChanged)

public:
    explicit LibraryController(QObject* parent = nullptr);
    ~LibraryController() override;

    bool available() const { return library_ != nullptr; }
    QString databasePath() const { return databasePath_; }
    QStringList folders() const { return folders_; }
    bool scanning() const { return scanning_; }
    bool indeterminate() const { return indeterminate_; }
    qreal progress() const { return progress_; }
    QString progressText() const { return progressText_; }
    int trackCount() const { return trackCount_; }
    int albumCount() const { return albumCount_; }
    int artistCount() const { return artistCount_; }
    int missingCount() const { return missingCount_; }
    QString summaryText() const { return summaryText_; }
    QStringList problems() const { return problems_; }
    QString errorText() const { return errorText_; }
    int revision() const { return revision_; }
    QString worksSummary() const { return worksSummary_; }
    int likesRevision() const { return likesRevision_; }
    int playlistsRevision() const { return playlistsRevision_; }
    int historyRevision() const { return historyRevision_; }
    bool includeExternal() const { return includeExternal_; }
    int externalPlays() const { return externalPlays_; }
    void setIncludeExternal(bool on);
    bool metadataBusy() const { return metadataBusy_ > 0; }
    bool discogsTokenSet() const { return !discogsToken().isEmpty(); }
    bool collectionsBusy() const { return collectionsRunning_; }
    QString collectionsText() const { return collectionsText_; }

    // Adds a music folder (from a FolderDialog) and scans it.
    Q_INVOKABLE void addFolder(const QUrl& folder);
    // Stops watching a folder (path as listed in `folders`). Its tracks are kept, marked missing.
    Q_INVOKABLE void removeFolder(const QString& path);
    // Scans all watched folders (incremental).
    Q_INVOKABLE void scan();
    Q_INVOKABLE void cancelScan();

    // ---- Milestone 3b test queries (UI thread). Plain lists of maps; the real models come in milestone 4.
    // Albums with at least one existing track: id, title, artist, year, artHash ("" = no cover; user
    // override first), tracks, works, instruments, hiRes (any track 24-bit+, above 48 kHz or DSD),
    // composers (newline-separated).
    Q_INVOKABLE QVariantList albums();
    // Milestone 4: one album for the Album page: id, title, artist, year, artHash, tracks, durationMs, works,
    // instruments, plays, genre (most common), composers (most tracks first), format ("FLAC · 24-bit / 96 kHz").
    // Empty map if there is no such album.
    Q_INVOKABLE QVariantMap album(qlonglong albumId);
    // Every cover hash of albums with existing tracks (override first), in album sort order: what the art
    // provider pre-makes thumbnails for after a scan.
    QStringList artHashes();
    // Tracks of one album in disc/track order: id, path, title, artist, movementNo, movementName,
    // workTitle, workId, durationMs, codec, discNo, trackNo, composer, catalog, plays, workRecordings (albums that
    // have this work), format. `path` and `title` are what Player.playTracks() wants.
    Q_INVOKABLE QVariantList albumTracks(qlonglong albumId);
    // Works with existing tracks: id, title, catalog, composer, recordings (albums), tracks.
    Q_INVOKABLE QVariantList works();
    // The same works as a tree (D38): composers [{name, workCount, families}], each family {label, catalogRange, works}
    // where works are maps as in works(). A family with an empty label holds one work standing alone.
    Q_INVOKABLE QVariantList worksByComposer();
    // All movements of a work over all recordings: albumId, albumTitle, albumArtist, trackId, movementNo,
    // movementName, title, path, albumArtHash, albumYear, workId.
    Q_INVOKABLE QVariantList workMovements(qlonglong workId);
    // The tracks of one recording of a work (work + album), in movement order, for Player.playTracks().
    Q_INVOKABLE QVariantList workTracks(qlonglong workId, qlonglong albumId);
    // Albums with composer-tagged tracks that got no work: albumId, albumTitle, albumArtist, tracks, composer,
    // sampleTitle. The "wrong or missed" list that milestone 7 (metadata fixes) works from.
    Q_INVOKABLE QVariantList undetectedClassical();

    // ---- Milestone 4b (library_controller_browse.cpp) -------------------------------------------------------
    // Likes (SPEC §8b3, D42). `kind` is "track", "album", "artist", "composer" or "work"; `id` the matching row id
    // (for a composer: `person().id`, D49). The heart changes at once (optimistic) and the write follows; if the
    // write fails the heart goes back and errorText says why.
    Q_INVOKABLE bool isLiked(const QString& kind, qlonglong id) const;
    Q_INVOKABLE bool setLiked(const QString& kind, qlonglong id, bool liked);  // returns the state afterwards
    Q_INVOKABLE bool toggleLike(const QString& kind, qlonglong id);            // returns the state afterwards
    // How many items of each kind are liked (existing items only): {track, album, artist, composer, work}.
    Q_INVOKABLE QVariantMap likedCounts();
    // The liked items of one kind, newest like first, each with `likedAt` (Unix seconds).
    // track: maps as albumTracks() · album: maps as albums() · artist: {id, name, albums, tracks} ·
    // composer: {id, name, works, recordings} · work: maps as works().
    Q_INVOKABLE QVariantList liked(const QString& kind);

    // Tracks by id, in the order given (for playing search results). Maps as albumTracks().
    Q_INVOKABLE QVariantList tracksByIds(const QVariantList& ids);
    // Whole albums back to back, in the order given (Liked "Play all"). One query.
    Q_INVOKABLE QVariantList tracksOfAlbums(const QVariantList& albumIds);
    // For each work, in the order given, its movements from the first recording you own (album order, as
    // workRecordings()). One query (Composer "Play works", Liked works).
    Q_INVOKABLE QVariantList tracksOfWorks(const QVariantList& workIds);

    // A person page's header. kind "artist": {kind, id (0 = unknown name), name, albums (led), appearances, tracks,
    // plays}. kind "composer": {kind, id, name (longest spelling), works, recordings, albums}. `name` may be any
    // spelling the tags use (D49). An unknown name gives id 0.
    Q_INVOKABLE QVariantMap person(const QString& kind, const QString& name);
    // Albums the artist leads (album artist) / appears on (performs on a track of an album led by someone else).
    Q_INVOKABLE QVariantList artistAlbums(qlonglong artistId, bool appearsOn);
    // The artist's tracks, most played first (then album order); limit 0 = all. Maps as albumTracks().
    Q_INVOKABLE QVariantList artistTracks(qlonglong artistId, int limit);
    // A composer's works as families (D38): [{label, catalogRange, works: [{id, title, catalog, recordings, tracks,
    // form, instrument}]}], in the order of Browse → Works. `form` / `instrument` ("suite", "cello"; "" = unknown)
    // feed the page's filter chips.
    Q_INVOKABLE QVariantList composerWorks(const QString& name);
    // Albums with tracks tagged with this composer: the fallback for a composer without detected works.
    Q_INVOKABLE QVariantList composerAlbums(const QString& name);
    // Every recording (album) of a work you own: albumId, albumTitle, albumArtist, artHash, year, durationMs, tracks.
    // Albums holding a work: {albumId, albumTitle, albumArtist, artHash, year, durationMs, tracks, plays, lastPlayed
    // (Unix seconds, 0 = never), instruments ("guitar, lute")}, in album order.
    Q_INVOKABLE QVariantList workRecordings(qlonglong workId);
    // One work for the Work page: {id, title, catalog, composer, recordings, tracks}; empty map if it has no tracks.
    Q_INVOKABLE QVariantMap work(qlonglong workId);

    // Search (SPEC §10). `kind`: "" = all kinds, 6 hits each; "song", "album", "artist", "composer" or "work" = that
    // kind only, up to 100 hits. Result: {query, top (map or null), song, album, artist, composer, work (lists of
    // {kind, id, title, subtitle, detail, albumId, artHash, durationMs, count1, count2}), totals {kind: matches}}.
    // The index is built from the database on the first search after a change; a search takes a few milliseconds.
    Q_INVOKABLE QVariantMap search(const QString& query, const QString& kind = QString());

    // ---- Milestone 5 (library_controller_playlists.cpp): playlists (SPEC §6, D56). Stored in the database; files only through import / export (D57).
    // Every playlist, A-Z: {id, name, tracks (rows, missing files included)}.
    Q_INVOKABLE QVariantList playlists();
    // One playlist: {id, name, tracks (playable), unavailable (rows whose file is missing), durationMs, createdAt, updatedAt};
    // empty map if there is no such playlist.
    Q_INVOKABLE QVariantMap playlist(qlonglong id);
    // The playable rows in order, maps as albumTracks() plus `itemId` (the row; one track may be in a list twice) and
    // `position`. Rows whose file is missing are left out (they stay in the list and come back with the file, D28).
    Q_INVOKABLE QVariantList playlistTracks(qlonglong id);
    // Creates a playlist, optionally with tracks. An empty name picks "New playlist", "New playlist 2", ... Returns its id, 0 on failure.
    Q_INVOKABLE qlonglong createPlaylist(const QString& name, const QVariantList& trackIds);
    Q_INVOKABLE bool renamePlaylist(qlonglong id, const QString& name);
    Q_INVOKABLE bool deletePlaylist(qlonglong id);
    // Appends tracks; returns how many were added.
    Q_INVOKABLE int addToPlaylist(qlonglong id, const QVariantList& trackIds);
    Q_INVOKABLE bool removeFromPlaylist(qlonglong id, qlonglong itemId);
    Q_INVOKABLE bool movePlaylistItem(qlonglong id, qlonglong itemId, int toPosition);
    // Playlist files (D57). importPlaylist reads an .m3u / .m3u8 and makes a playlist of the tracks it names that are already
    // in the library: {ok, id, name, added, total, skipped, message}; no playlist is made when nothing matches.
    // exportPlaylist writes the playlist as UTF-8 .m3u8, paths relative to the file's folder where possible: {ok, message}.
    Q_INVOKABLE QVariantMap importPlaylist(const QUrl& file);
    Q_INVOKABLE QVariantMap exportPlaylist(qlonglong id, const QUrl& file);

    // ---- Milestone 6 (library_controller_history.cpp): play history and stats (SPEC §2, D63, D64).
    // Writes one play (Player.playFinished, connected in main.cpp). Bumps historyRevision.
    Q_INVOKABLE void logPlay(qlonglong trackId, qlonglong startedAt, qlonglong playedMs, bool completed);
    // Takes one play out of the history (an external play by its id from recentPlays). Bumps historyRevision.
    Q_INVOKABLE bool removePlay(qlonglong playId);
    // The history, newest first, `limit` rows after the row (beforeStartedAt, beforePlayId); 0, 0 = from the newest.
    // Rows: {playId, trackId, startedAt, playedMs, completed, title, artist, album, albumId, artHash, durationMs, workId,
    // missing, external, imageUrl}. Missing files stay in the history (D28). An external row (M8b, only while includeExternal)
    // has trackId 0 and albumId 0, the cover is `imageUrl` (a Last.fm picture, may be empty), the play is not playable.
    Q_INVOKABLE QVariantList recentPlays(int limit, qlonglong beforeStartedAt, qlonglong beforePlayId);
    // Everything the stats part of the page shows, for `period` "week" (the last 7 days, today included), "month" (30),
    // "year" (365) or "all". Days start at local midnight. Result: {period, from, to, days, firstPlayAt, totals {listeningMs,
    // plays, completed, artists, newArtists, days, externalPlays, externalMs}, previous {listeningMs, plays} (the period of the same length just
    // before; absent for "all"), streak {days, first, last ("YYYY-MM-DD")}, hours [24 × listening ms], weekdays [7 × listening ms, Monday first], artists [{id, name,
    // plays, listeningMs, external}], albums [{id, title, artist, artHash, plays, listeningMs, external, imageUrl}], tracks
    // [maps as albumTracks() with periodPlays, periodMs; an external one (M8b) is {id: 0, external: true, title, artist, album,
    // imageUrl, periodPlays, periodMs}], works [{id, title, catalog, composer, listens, plays, listeningMs, albumId, artHash (the recording heard most)}], genres [{name, untagged,
    // plays, listeningMs, share (0..1 of the period's listening time in the library: genres leave out external listening)}], timeline [{label, ms, today}] (listening time per
    // day for week / month, per 7 days for year, per month for all time), timelineUnit ("day" / "week" / "month")}.
    Q_INVOKABLE QVariantMap stats(const QString& period);
    // The same period narrowed to plays that started between two local hours, both inclusive (20, 20 = 8-9 PM; 18, 23 =
    // evening): {hourFrom, hourTo, totals {listeningMs, plays, artists, days}, share (of the whole period's listening
    // time), artists (5), tracks (5, maps as in stats()), genres (4)}. Empty map for an invalid range. (D67)
    Q_INVOKABLE QVariantMap hourStats(const QString& period, int hourFrom, int hourTo);
    // The same two, without holding up the UI: the queries run on a stats thread with its own connection, and the result
    // comes back by statsReady / hourStatsReady with the number returned here (only the newest request matters; an
    // empty map = failed, keep what is shown). Results are kept until the history, the library or the day changes, so
    // switching back to a period is instant.
    Q_INVOKABLE int requestStats(const QString& period);
    Q_INVOKABLE int requestHourStats(const QString& period, int hourFrom, int hourTo);
    // A range picked on the page's month bars: [from, to) in Unix seconds (cut at the end of today), compared with
    // [previousFrom, from) (<= 0: the same length just before). The result is as stats() with period "range", no timeline.
    Q_INVOKABLE int requestRangeStats(qlonglong from, qlonglong to, qlonglong previousFrom);
    Q_INVOKABLE int requestRangeHourStats(qlonglong from, qlonglong to, int hourFrom, int hourTo);
    // The page's bars: listening across [from, to) (from 0 = since the first play; cut at the end of today) per `unit`
    // "hour" (the 24 hours of the day `from` is in), "day", "week" or "month", by statsReady: {bars [{label, short, from,
    // to, ms, today}], unit, firstPlayAt}.
    Q_INVOKABLE int requestBars(qlonglong from, qlonglong to, const QString& unit);

    // ---- Milestone 7a (library_controller_metadata.cpp): metadata fixes (SPEC §7, D18, D71). Corrections are stored
    // in the database, never in the files; every call that changes something bumps `revision`, so pages reload.
    // Nothing here runs while a scan is running (the scanner writes the same tables): the call answers with an
    // error text instead.

    // What has been corrected on an album: {tracks, correctedTracks, corrections, source ("musicbrainz" / "manual" / ""),
    // sourceId (release id or ""), hasCoverOverride}.
    Q_INVOKABLE QVariantMap albumCorrections(qlonglong albumId);
    // The values the album form starts from: {album, album_artist, year, genre, composer}, each {value, mixed}; `mixed`
    // is true when the tracks differ (value is ""). Effective values, corrections applied.
    Q_INVOKABLE QVariantMap albumFields(qlonglong albumId);
    // Which fields of which tracks carry a correction: {trackId: ["title", ...]} (only tracks that have one).
    Q_INVOKABLE QVariantMap correctedFields(qlonglong albumId);
    // Saves a manual edit. `albumValues`: field -> text for album, album_artist, year, genre, composer, written to every
    // track of the album. `trackEdits`: [{id, title?, artist?, composer?, disc_no?, track_no?}] for single tracks. Only
    // fields that are present are touched. A value equal to the file's own tag removes its correction. Returns {ok,
    // written, removed, rejected, albumId (the album may have changed id when it merged into another), message}.
    Q_INVOKABLE QVariantMap saveAlbumEdits(qlonglong albumId, const QVariantMap& albumValues, const QVariantList& trackEdits);
    // Removes every correction of an album / a track: back to what the files say.
    Q_INVOKABLE bool revertAlbumCorrections(qlonglong albumId);
    Q_INVOKABLE bool revertTrackCorrections(qlonglong trackId);

    // MusicBrainz. searchReleases() answers by `releasesFound`; previewRelease() by `releasePreview`; both are
    // asynchronous (the first search may wait a second behind another request) and answers for an older request are dropped.
    // `releases`: [{id, title, artist, year, country, label, format, trackCount, match (0..100), best}] best first.
    // `source`: "musicbrainz" (default) or "discogs" (M7b; needs the token, see setDiscogsToken). Each release map also
    // carries its `source`.
    Q_INVOKABLE void searchReleases(qlonglong albumId, const QString& album, const QString& artist,
                                    const QString& source = QStringLiteral("musicbrainz"));
    // `preview`: {releaseId, title, artist, year, trackCount, confidence (0..100), rows: [{index, scope ("album" / "track"),
    // trackId, track (label of the track), field, label, current, proposed, selected}], unmatched [{id, title}],
    // unmatchedRelease, coverUrl, source}. M7b: a row with field "credits" carries the performers and instruments (summaries in
    // current / proposed); an artist row with `fromPerformers` was built from them because the source credits the composer.
    Q_INVOKABLE void previewRelease(qlonglong albumId, const QString& releaseId, const QString& source = QStringLiteral("musicbrainz"));
    // Applies the rows of the last preview whose `index` is in `rowIndexes`; `withCover` also takes the release's front
    // cover from the Cover Art Archive (answers later by `coverChanged`). Result as saveAlbumEdits().
    Q_INVOKABLE QVariantMap applyRelease(qlonglong albumId, const QVariantList& rowIndexes, bool withCover);

    // Free-form album tags (SPEC §8b2): player-only, shown as chips next to the instruments.
    Q_INVOKABLE QStringList userTags(qlonglong albumId);
    Q_INVOKABLE QStringList allUserTags();  // every tag in use, most used first: suggestions for the add field
    Q_INVOKABLE bool addUserTag(qlonglong albumId, const QString& tag);
    Q_INVOKABLE bool removeUserTag(qlonglong albumId, const QString& tag);

    // Covers (SPEC §6, D25). The chosen image is copied into the app data folder; the file stays where it is.
    // setAlbumCoverFromFile: {ok, message}. findCovers() answers by `coversFound` with [{url, thumbnail, releaseId,
    // releaseTitle}] from the Cover Art Archive (for the release the album was fixed with, else the best search results);
    // setAlbumCoverFromUrl() takes one of those urls and answers by `coverChanged`.
    Q_INVOKABLE QVariantMap setAlbumCoverFromFile(qlonglong albumId, const QUrl& file);
    Q_INVOKABLE void findCovers(qlonglong albumId);
    Q_INVOKABLE void setAlbumCoverFromUrl(qlonglong albumId, const QString& url);
    Q_INVOKABLE bool clearAlbumCover(qlonglong albumId);  // back to the file's own art
    static QString coversFolder();                        // `covers/` under the app data folder

    // ---- Milestone 7b (library_controller_curation.cpp and the metadata file) ------------------------------------------
    // Discogs (D77): the user's personal token. "" removes it. Not tested against the real service (the UI says so).
    Q_INVOKABLE void setDiscogsToken(const QString& token);

    // Several artists in one tag (D79). For each artist text on the album (album artist first, then the track artists):
    // {text, parts (as the library splits it now), rule ("" automatic, "manual", "musicbrainz")}.
    Q_INVOKABLE QVariantList albumArtistSplits(qlonglong albumId);
    // The people one text means: several names = split, one = keep whole, none = back to automatic. Library-wide.
    Q_INVOKABLE bool setArtistParts(const QString& text, const QStringList& parts);

    // Artist / composer photos (D25): the picture is copied into the app data folder. {ok, message}.
    Q_INVOKABLE QVariantMap setArtistPhotoFromFile(qlonglong artistId, const QUrl& file);
    Q_INVOKABLE bool clearArtistPhoto(qlonglong artistId);

    // Works by hand (D80). Every call answers with the id of the work to show afterwards (0 = none, -1 = failed).
    // workEdits: {merged: [{key, title}], assignedTracks, madeByHand, mbid, collection, collectionChecked}.
    Q_INVOKABLE QVariantMap workEdits(qlonglong workId);
    // The composer's other works, maps as works(): what a work can be merged into or a recording moved to.
    Q_INVOKABLE QVariantList mergeCandidates(qlonglong workId);
    Q_INVOKABLE qlonglong mergeWork(qlonglong fromWorkId, qlonglong intoWorkId);
    Q_INVOKABLE qlonglong unmergeWork(qlonglong workId, const QString& fromKey);
    Q_INVOKABLE qlonglong splitRecording(qlonglong workId, qlonglong albumId, const QString& title);
    Q_INVOKABLE qlonglong detachRecording(qlonglong workId, qlonglong albumId);
    Q_INVOKABLE qlonglong moveRecording(qlonglong workId, qlonglong albumId, qlonglong intoWorkId);
    Q_INVOKABLE qlonglong resetWork(qlonglong workId);

    // MusicBrainz collections (D81): looks the given works up by title (those not known yet), then the set each belongs
    // to. In the background, one request a second; collectionsText says how far; collectionsFinished when done.
    // Applying a MusicBrainz release starts the same lookup for the album's works on its own.
    Q_INVOKABLE void findCollections(const QVariantList& workIds);
    Q_INVOKABLE void cancelCollections();

    // Albums whose works have no composer tag (D82): [{albumId, title, artist, artHash, tracks, works}].
    Q_INVOKABLE QVariantList albumsWithoutComposer();
    // Offline suggestions, best first: [{name, reason ("catalog" / "title" / "album_artist"), detail}].
    Q_INVOKABLE QVariantList composerSuggestions(qlonglong albumId);
    // MusicBrainz's answer, by `composerFound(albumId, [{name, tracks}], releaseTitle, error)`.
    Q_INVOKABLE void askComposerOnline(qlonglong albumId);
    // Sets the composer of the album's tracks that have none (a correction, D18). Result as saveAlbumEdits().
    Q_INVOKABLE QVariantMap applyComposer(qlonglong albumId, const QString& name);

    // ---- Milestone 9
    bool onlineInfo() const;
    void setOnlineInfo(bool on);
    QVariantMap forYou() const { return forYou_; }
    bool forYouBusy() const { return forYouBusy_; }
    QString forYouStatus() const { return forYouStatus_; }
    // What is stored about an artist or composer (they share ids, D49): {has, summary, born, died, bornPlace, diedPlace, tags,
    // source ("wikipedia" / "lastfm"), sourceUrl, license, isGroup, loading, enabled}. Never asks the network.
    Q_INVOKABLE QVariantMap artistInfo(qlonglong artistId);
    // Fetches (or refreshes after 30 days) what the online sources say about this person or group. Answers by artistInfoChanged;
    // does nothing when online info is off. `force` asks again whatever is stored.
    Q_INVOKABLE void requestArtistInfo(qlonglong artistId, const QString& name, bool force = false);
    // Forgets every fetched bio and the photos that came from the web (the user's own photos stay).
    Q_INVOKABLE void forgetArtistInfo();
    // Builds the For You page (Last.fm's similar artists / tracks for the seeds, cached 7 days; the library's own genre / artist when
    // Last.fm is not set up or not reachable). Not again within ten minutes unless something changed or `force`.
    Q_INVOKABLE void refreshForYou(bool force = false);
    // A track, or a whole work (its movements, one recording), as the maps Player.playTracks / addToQueue take.
    Q_INVOKABLE QVariantList suggestionItems(qlonglong trackId, qlonglong workId);
    // Autoplay (Player.autoplayWanted): answers by autoplayReady(items, token); the items carry `autoplayLabel`.
    Q_INVOKABLE void requestAutoplay(const QVariantList& recentTrackIds, int token);

public slots:
    // The loved-tracks import (M9) liked tracks behind this object's back: read the likes again.
    void reloadLikesFromDisk();
    // The Last.fm import stored or moved plays (LastfmController::historyImported): reload counts and bump historyRevision.
    void lastfmHistoryChanged();

signals:
    void onlineInfoChanged();
    void artistInfoChanged(qlonglong artistId);   // 0 = everything
    void forYouChanged();
    void autoplayReady(const QVariantList& items, int token);
    void externalChanged();
    void metadataBusyChanged();
    void discogsChanged();
    void collectionsChanged();
    void collectionsFinished(int found, const QString& message);
    void composerFound(qlonglong albumId, const QVariantList& composers, const QString& releaseTitle, const QString& error);
    void releasesFound(qlonglong albumId, const QVariantList& releases, const QString& error);
    void releasePreview(qlonglong albumId, const QVariantMap& preview, const QString& error);
    void coversFound(qlonglong albumId, const QVariantList& covers, const QString& error);
    void coverChanged(qlonglong albumId, bool ok, const QString& message);
    void historyChanged();
    void statsReady(int request, const QVariantMap& result);
    void hourStatsReady(int request, const QVariantMap& result);
    void playlistsChanged();
    void foldersChanged();
    void scanningChanged();
    void progressChanged();
    void countsChanged();
    void summaryChanged();
    void errorTextChanged();
    void revisionChanged();
    void likesChanged();
    // A track was liked or unliked (M9: Last.fm loved tracks, main.cpp).
    void trackLiked(qlonglong trackId, bool liked);

private:
    void runReleaseSearch(qlonglong albumId, const QString& albumTitle, const QString& artist, const QString& source, int token);
    void handleProgress(const core::library::ScanProgress& progress);
    void handleDone(const core::library::ScanSummary& summary);
    void refreshFolders();
    void refreshCounts();
    void refreshWorksSummary();
    QVariantList trackRows(const QString& where, qlonglong a, qlonglong b, const QString& orderBy, int limit = 0);
    QVariantList albumRows(const QString& where, qlonglong a);
    // 4b
    void reloadLikes();
    static qint64 likeKey(core::library::LikeKind kind, qlonglong id) { return id * 8 + static_cast<int>(kind); }
    std::optional<std::int64_t> artistIdByName(const QString& name);
    // The composer (D49) whose spelling group contains this artists row, or nullptr.
    const core::library::ComposerSummary* composerOfArtist(const std::vector<core::library::ComposerSummary>& all, std::int64_t artistId) const;
    QVariantList worksWhere(const QString& where, const QString& orderBy);
    const core::library::SearchIndex& searchIndex();
    std::vector<core::library::WorkEntry> workEntries(const std::string& where = {});
    // Composers as people (D49), loaded once per library revision: person(), composerWorks(), likes and counts all
    // need them, and loading groups every work.
    const std::vector<core::library::ComposerSummary>& composers();
    void setError(const QString& text);
    // M6: ranked track ids -> playable track maps with periodPlays / periodMs, at most `limit`.
    QVariantList rankedTrackRows(const std::vector<core::library::RankedTrack>& ranked, int limit);
    QVariantMap statsMap(const stats_detail::StatsData& d, const stats_detail::ChosenPeriod& c, const QString& period);
    QVariantMap hourMap(const stats_detail::HourData& d, int hourFrom, int hourTo);
    // What a cached stats result depends on: history, library, the "outside this app" switch and today's date.
    QString statsStamp() const;
    bool cachedStats(const QString& key, QVariantMap& out);
    int startStats(const stats_detail::ChosenPeriod& c, const QString& key, const QString& period);
    int startHourStats(const stats_detail::ChosenPeriod& c, const QString& key, int hourFrom, int hourTo);
    void rememberStats(const QString& key, const QString& stamp, const QVariantMap& result);
    // M7a
    bool metadataAllowed();  // false (and errorText set) while a scan runs
    void dataChanged();      // after a correction: counts, revision, likes
    void busy(int delta);
    QVariantMap editResult(const core::library::OverrideOutcome& out, qlonglong albumId, const QString& what);
    QVariantMap storeCover(qlonglong albumId, const QByteArray& bytes, const char* source);
    // M9 (library_controller_discover.cpp)
    void stepArtistInfo(qlonglong artistId, std::shared_ptr<core::library::artistinfo::Fetch> fetch);
    void finishArtistInfo(qlonglong artistId, const core::library::artistinfo::Fetch& fetch);
    void stepForYou(std::shared_ptr<void> run);
    void finishForYou(std::shared_ptr<void> run);
    void stepAutoplay(std::shared_ptr<void> run);
    void finishAutoplay(std::shared_ptr<void> run);
    // M7b
    QVariantMap storeImage(const char* kind, qlonglong refId, const QByteArray& bytes, const char* source);
    QString discogsToken() const;
    OnlineClient::Headers discogsHeaders() const;
    QStringList personParts(const QString& name);
    QString photoHash(std::int64_t artistId);
    void linkWorksFromRelease(qlonglong albumId, const core::library::Release& release);
    struct CollectionStep {
        bool search = false;                 // find the MusicBrainz work by title first
        core::library::UnlinkedWork work;    // search
        core::library::WorkLink link;        // the piece whose collection is asked for
    };
    void queueCollections(std::vector<CollectionStep> steps);
    void pumpCollections();
    void finishCollectionStep(bool found);
    qlonglong afterWorkEdit(std::int64_t workId);
    struct FixSession {
        qlonglong albumId = 0;
        core::library::LibraryAlbum album;
        core::library::Release release;
        core::library::Alignment alignment;
        core::library::Diff diff;
        bool valid = false;
    };

    QString databasePath_;
    QStringList folders_;
    bool scanning_ = false;
    bool indeterminate_ = false;
    qreal progress_ = 0;
    QString progressText_;
    int trackCount_ = 0;
    int albumCount_ = 0;
    int artistCount_ = 0;
    int missingCount_ = 0;
    QString summaryText_;
    QStringList problems_;
    QString errorText_;
    int revision_ = 0;
    QString worksSummary_;
    int likesRevision_ = 0;
    int playlistsRevision_ = 0;
    int historyRevision_ = 0;
    bool includeExternal_ = true;
    int externalPlays_ = 0;
    QHash<qint64, qint64> likes_;  // likeKey(kind, id) -> liked_at; the whole table, it stays small
    std::unique_ptr<core::library::SearchIndex> searchIndex_;
    int searchIndexRevision_ = -1;  // `revision_` the index was built at
    std::vector<core::library::ComposerSummary> composers_;
    int composersRevision_ = -1;
    QSet<qlonglong> infoLoading_;   // artists whose online info is being fetched (M9)
    QVariantMap forYou_;
    bool forYouBusy_ = false;
    QString forYouStatus_;
    int forYouToken_ = 0;           // a newer run drops the answers of an older one
    qint64 forYouBuiltAt_ = 0;
    int forYouRevision_ = -1;       // history + likes + library revisions the page was built at

    // Order matters: the scanner (its threads) is destroyed before the library it reads from.
    std::unique_ptr<core::library::Library> library_;
    std::unique_ptr<core::library::Scanner> scanner_;
    std::unique_ptr<core::library::Likes> likesStore_;  // after library_: uses its connection
    std::unique_ptr<core::library::Playlists> playlistsStore_;
    std::unique_ptr<core::library::History> historyStore_;
    std::unique_ptr<core::library::OnlineCache> onlineCache_;
    std::unique_ptr<core::library::Overrides> overridesStore_;
    std::unique_ptr<OnlineClient> online_;
    FixSession fix_;
    int metadataBusy_ = 0;
    int searchToken_ = 0;   // each request of the fix dialog takes the next number; older answers are dropped
    int composerToken_ = 0;
    std::deque<CollectionStep> collectionSteps_;
    bool collectionsRunning_ = false;
    int collectionsTotal_ = 0;
    int collectionsDone_ = 0;
    int collectionsFound_ = 0;
    int collectionsGeneration_ = 0;   // cancel: answers of an older run are dropped
    QString collectionsText_;
    QHash<QString, QString> collectionTitles_;  // MusicBrainz work id -> English title, for this session

    // Stats off the UI thread: requests are numbered; results cached per period (and hour range) for one stamp.
    int statsRequest_ = 0;
    QString statsCacheStamp_;
    QHash<QString, QVariantMap> statsCache_;
    // Last member, so it is destroyed first: its destructor waits for a running query, which reads library_'s file.
    QThreadPool statsPool_;
};

}  // namespace mp::app
