import QtQuick
import QtCore
import QtQuick.Dialogs
import MusicPlayeah

// Application shell (milestone 4): sidebar | page, player bar below.
// Pages built so far: Albums, Album, Artist, Composer, Work, Liked, Search, Playlist (M5), History & Stats (M6); M7b adds the
// metadata dialogs (works by hand, composer suggestions, artist photos). The queue is a panel on the right (QueuePanel). Settings has three tabs since M10 (Appearance, System, Library & services).
// Pages not built yet show a placeholder. Keys: Space play/pause · M mute · Left/Right seek 5 s · Ctrl+Left/Right previous/next · Ctrl+K search.
Window {
    id: root
    width: 1440
    height: 900
    minimumWidth: 1000
    minimumHeight: 620
    visible: true
    title: Player.title.length > 0 ? Player.title + " · " + AppInfo.name : AppInfo.name
    color: Theme.bg

    // M10 (D102): with "Keep playing in the tray" on, closing hides the window; the tray icon brings it back or quits.
    onClosing: (close) => {
        if (System.hideOnClose) {
            close.accepted = false;
            root.hide();
        }
    }

    property string page: "albums"
    property bool nowPlayingOpen: false
    property var albumId: 0
    property string personKind: "artist"     // artist | composer (the page shown when page === "person")
    property string personName: ""
    property var focusWorkId: 0              // composer page: open and scroll to this work
    // What each person page shows. Kept apart so going artist -> composer -> back does not reload (and scroll) the
    // artist page; only the page whose person changed reloads.
    property string artistName: ""
    property string composerName: ""
    function setPerson(kind, name) {
        personKind = kind;
        personName = name;
        if (kind === "composer") composerName = name; else artistName = name;
    }
    property var albumWorkId: 0              // the album page scrolls to this work
    property var workPageId: 0               // the Work page's work
    property var playlistId: 0               // the Playlist page's playlist
    property bool queueOpen: false           // the queue panel
    property string searchQuery: ""
    property int searchTick: 0               // bumped to focus the Search field again
    // Back stack. Each entry is a full snapshot {page, albumId, personKind, personName, workId, query, label}, so going back
    // returns to *that* album or person, not just that kind of page (album1 → composer → album2 → back → back = album1).
    property var history: []

    function snapshot() {
        const labels = { albums: "Albums", settings: "Settings", liked: "Liked", search: "Search", stats: "History & Stats", foryou: "For You" };
        return {
            page: page, albumId: albumId, personKind: personKind, personName: personName,
            workId: focusWorkId, workPage: workPageId, albumWork: albumWorkId, query: searchQuery, playlist: playlistId,
            label: page === "album" ? (albumPage.info.title || "Album")
                 : page === "person" ? personName
                 : page === "work" ? (workPage.info.title || "Work")
                 : page === "playlist" ? (playlistPage.info.name || "Playlist")
                 : (labels[page] || "Back")
        };
    }
    readonly property string backLabel: history.length > 0 ? history[history.length - 1].label : "Albums"

    // Opens a page; the current one goes on the back stack unless nothing would change.
    function go(key, albumIdArg, kindArg, nameArg, workArg) {
        const nextAlbum = albumIdArg !== undefined ? albumIdArg : albumId;
        const nextKind = kindArg !== undefined ? kindArg : personKind;
        const nextName = nameArg !== undefined ? nameArg : personName;
        // Leaving for a non-person page keeps the composer's open work, so Back returns to the same view.
        const nextWork = workArg !== undefined ? workArg : (key === "person" && nextKind === "composer" ? 0 : focusWorkId);
        const same = key === page
                     && (key !== "album" || nextAlbum === albumId)
                     && (key !== "person" || (nextKind === personKind && nextName === personName && nextWork === focusWorkId));
        if (same) return;
        history = history.concat([snapshot()]).slice(-30);
        albumId = nextAlbum;
        focusWorkId = nextWork;
        setPerson(nextKind, nextName);
        page = key;
    }
    // `workId` (optional): the album opens scrolled to that work (from a Work or Composer page).
    function openAlbum(id, workId) {
        if (!id) return;
        const w = workId || 0;
        if (page === "album" && albumId === id && albumWorkId === w) return;
        history = history.concat([snapshot()]).slice(-30);
        albumWorkId = w;
        albumId = id;
        page = "album";
    }
    function openPerson(kind, name, workId) {
        if (!name) return;
        nowPlayingOpen = false;
        go("person", undefined, kind, name, kind === "composer" ? (workId || 0) : undefined);
    }
    // Work page: one work, every recording you own (just the work's part of each album).
    function openWork(id) {
        if (!id) return;
        nowPlayingOpen = false;
        if (page === "work" && workPageId === id) return;
        history = history.concat([snapshot()]).slice(-30);
        workPageId = id;
        page = "work";
    }
    // Search page: Ctrl+K, or typing in the field on any page. `text` is what was typed so far.
    function openSearch(text) {
        nowPlayingOpen = false;
        if (page !== "search") go("search");
        searchQuery = text || "";
        searchTick += 1;
    }
    function back() {
        if (history.length === 0) { page = "albums"; return; }
        const e = history[history.length - 1];
        history = history.slice(0, -1);
        albumId = e.albumId;
        focusWorkId = e.workId || 0;
        workPageId = e.workPage || 0;
        playlistId = e.playlist || 0;
        albumWorkId = e.albumWork || 0;
        setPerson(e.personKind, e.personName);
        searchQuery = e.query || "";
        page = e.page;
    }
    // Sidebar navigation starts a fresh stack.
    function navigate(key) {
        history = [];
        if (key === "importplaylist") {
            importDialog.open();
            return;
        }
        if (key === "newplaylist") {
            const id = Library.createPlaylist("", []);
            if (id > 0) { playlistId = id; page = "playlist"; }
            return;
        }
        if (key.indexOf("playlist:") === 0) {
            playlistId = parseInt(key.slice(9));
            page = "playlist";
            return;
        }
        page = key;
    }
    readonly property var placeholders: ({
        artists: "Artists", songs: "Songs", composers: "Composers"
    })

    // Keyboard focus (PROGRESS 4b bug): a search field keeps the keys only while you are typing in it. Clicking
    // anywhere else, changing page, opening Now Playing, Esc or Enter give them back, so Space / arrows reach the player.
    function releaseTextFocus() {
        const it = root.activeFocusItem;
        if (it && it instanceof TextInput) it.focus = false;
    }
    onPageChanged: if (page !== "search") releaseTextFocus()
    onNowPlayingOpenChanged: releaseTextFocus()

    Shortcut { sequence: "Space"; onActivated: Player.playPause() }
    // Like Space, a focused text field keeps the letter (it takes the key before shortcuts), so typing "m" never mutes.
    Shortcut { sequence: "M"; onActivated: Player.toggleMute() }
    // The track menu has its own Esc (TrackMenu.qml); two enabled shortcuts on one key would be ambiguous.
    Shortcut {
        sequence: "Esc"
        enabled: !trackMenu.visible && !albumPage.modalOpen && !workPage.modalOpen && !artistPage.modalOpen && !composerPage.modalOpen
                 && !composerDialog.visible && (root.nowPlayingOpen || root.queueOpen || root.page === "album" || root.page === "person" || root.page === "search" || root.page === "work")
        // The queue first (it may be over Now Playing), then Now Playing, then the page's Back.
        onActivated: root.queueOpen ? root.queueOpen = false : root.nowPlayingOpen ? root.nowPlayingOpen = false : root.back()
    }
    Shortcut { sequence: "Left"; onActivated: Player.seekBy(-5000) }
    Shortcut { sequence: "Right"; onActivated: Player.seekBy(5000) }
    Shortcut { sequence: "Ctrl+Left"; onActivated: Player.previous() }
    Shortcut { sequence: "Ctrl+Right"; onActivated: Player.next() }
    Shortcut {
        sequence: "Ctrl+K"
        onActivated: root.openSearch(root.page === "search" ? root.searchQuery : "")
    }

    Column {
        anchors.fill: parent

        Row {
            width: parent.width
            height: parent.height - transport.height

            Sidebar {
                height: parent.height
                current: root.page === "playlist" ? "playlist:" + root.playlistId
                       : root.page === "album" ? "albums"
                       : root.page === "person" ? (root.personKind === "composer" ? "composers" : "artists")
                       : root.page === "search" || root.page === "work" ? ""
                       : root.page
                onNavigate: (key) => root.navigate(key)
            }

            Item {
                width: parent.width - Theme.sidebarWidth
                height: parent.height

                AlbumsPage {
                    id: albums
                    anchors.fill: parent
                    visible: root.page === "albums"
                    onAlbumClicked: (album) => root.openAlbum(album.id)
                }
                AlbumPage {
                    id: albumPage
                    anchors.fill: parent
                    visible: root.page === "album"
                    focusWorkId: root.albumWorkId
                    albumId: root.albumId
                    backLabel: root.backLabel
                    onBack: root.back()
                    onTagClicked: (tag) => { albums.activeTags = [tag]; root.navigate("albums"); }
                    onArtistClicked: (name) => root.openPerson("artist", name)
                    onComposerClicked: (name) => root.openPerson("composer", name)
                    onWorkClicked: (workId) => root.openWork(workId)
                    onSearchRequested: (text) => root.openSearch(text)
                    onAlbumReplaced: (newId) => root.albumId = newId
                }
                ArtistPage {
                    id: artistPage
                    anchors.fill: parent
                    visible: root.page === "person" && root.personKind === "artist"
                    name: root.artistName
                    backLabel: root.backLabel
                    onBack: root.back()
                    onAlbumClicked: (album) => root.openAlbum(album.id)
                    onArtistClicked: (name) => root.openPerson("artist", name)
                    onSearchRequested: (text) => root.openSearch(text)
                }
                ComposerPage {
                    id: composerPage
                    anchors.fill: parent
                    visible: root.page === "person" && root.personKind === "composer"
                    focusWorkId: root.focusWorkId
                    name: root.composerName
                    backLabel: root.backLabel
                    onBack: root.back()
                    onAlbumClicked: (album) => root.openAlbum(album.id, album.workId)
                    onArtistClicked: (name) => root.openPerson("artist", name)
                    onSearchRequested: (text) => root.openSearch(text)
                }
                WorkPage {
                    id: workPage
                    anchors.fill: parent
                    visible: root.page === "work"
                    workId: root.workPageId
                    backLabel: root.backLabel
                    onBack: root.back()
                    onAlbumClicked: (album) => root.openAlbum(album.id, album.workId)
                    onArtistClicked: (name) => root.openPerson("artist", name)
                    onComposerClicked: (name) => root.openPerson("composer", name)
                    onSearchRequested: (text) => root.openSearch(text)
                    // M7b: after a merge or split the work may be another one (or none: go back).
                    onWorkReplaced: (id) => { if (id) root.workPageId = id; else root.back(); }
                }
                PlaylistPage {
                    id: playlistPage
                    anchors.fill: parent
                    visible: root.page === "playlist"
                    playlistId: root.playlistId
                    backLabel: root.backLabel
                    onBack: root.back()
                    onAlbumClicked: (album) => root.openAlbum(album.id)
                    onSearchRequested: (text) => root.openSearch(text)
                    onDeleted: root.navigate("albums")
                    onExportRequested: root.askExportPlaylist()
                }
                LikedPage {
                    anchors.fill: parent
                    visible: root.page === "liked"
                    onAlbumClicked: (album) => root.openAlbum(album.id)
                    onArtistClicked: (name) => root.openPerson("artist", name)
                    onComposerClicked: (name) => root.openPerson("composer", name)
                    onWorkClicked: (workId) => root.openWork(workId)
                    onSearchRequested: (text) => root.openSearch(text)
                }
                StatsPage {
                    anchors.fill: parent
                    visible: root.page === "stats"
                    onAlbumClicked: (album) => root.openAlbum(album.id)
                    onArtistClicked: (name) => root.openPerson("artist", name)
                    onComposerClicked: (name) => root.openPerson("composer", name)
                    onWorkClicked: (workId) => root.openWork(workId)
                    onSearchRequested: (text) => root.openSearch(text)
                }
                ForYouPage {
                    anchors.fill: parent
                    visible: root.page === "foryou"
                    onAlbumClicked: (album) => root.openAlbum(album.id)
                    onArtistClicked: (name) => root.openPerson("artist", name)
                    onSearchRequested: (text) => root.openSearch(text)
                }
                SearchPage {
                    anchors.fill: parent
                    visible: root.page === "search"
                    query: root.searchQuery
                    focusTick: root.searchTick
                    onQueryEdited: (text) => root.searchQuery = text
                    onBack: root.back()
                    onAlbumClicked: (album) => root.openAlbum(album.id)
                    onArtistClicked: (name) => root.openPerson("artist", name)
                    onComposerClicked: (name) => root.openPerson("composer", name)
                    onWorkClicked: (workId) => root.openWork(workId)
                }
                SettingsPage {
                    anchors.fill: parent
                    visible: root.page === "settings"
                    onReviewComposersRequested: composerDialog.openAll()
                }
                Text {
                    anchors.centerIn: parent
                    visible: root.placeholders[root.page] !== undefined
                    text: (root.placeholders[root.page] || "") + " — not built yet"
                    color: Theme.textTertiary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                }
            }
        }

        TransportBar {
            id: transport
            width: parent.width
            queueOpen: root.queueOpen
            onQueueToggled: root.queueOpen = !root.queueOpen
            onAlbumRequested: (id) => root.openAlbum(id)
            onNowPlayingRequested: root.nowPlayingOpen = true
            onArtistRequested: (name) => root.openPerson("artist", name)
        }
    }

    // Over everything, sidebar and player bar included (M4-NowPlaying). Slides up / fades in.
    NowPlaying {
        id: nowPlaying
        width: parent.width
        height: parent.height
        y: root.nowPlayingOpen ? 0 : 40
        opacity: root.nowPlayingOpen ? 1 : 0
        visible: opacity > 0
        Behavior on y { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
        Behavior on opacity { NumberAnimation { duration: 180 } }
        onClose: root.nowPlayingOpen = false
        showRemaining: transport.showRemaining
        onRemainingToggled: transport.showRemaining = !transport.showRemaining
        onAlbumRequested: (id) => { root.nowPlayingOpen = false; root.openAlbum(id); }
        onArtistRequested: (name) => root.openPerson("artist", name)
        onComposerRequested: (name) => root.openPerson("composer", name)
        queueOpen: root.queueOpen
        queueWidth: queuePanel.width
        onQueueToggled: root.queueOpen = !root.queueOpen
        onQueueRequested: root.queueOpen = true
    }

    // The queue (D59): one panel for the whole window, sliding in from the right. Beside a page it stops above the player
    // bar. Over Now Playing it starts below Now Playing's top bar (so that bar's queue button still toggles it), is
    // translucent over the blurred backdrop, and Now Playing's content moves left to make room.
    // Declared after NowPlaying so it is drawn on top of it; the track menu and toasts (z 900+) stay above both.
    QueuePanel {
        id: queuePanel
        // Beside a page: a 400 px panel. Over Now Playing: a wider list, like a second column of Now Playing.
        width: root.nowPlayingOpen ? Math.round(Math.max(400, Math.min(720, parent.width * 0.4))) : 400
        overNowPlaying: root.nowPlayingOpen
        y: root.nowPlayingOpen ? nowPlaying.headerBottom : 0
        height: root.nowPlayingOpen ? parent.height - y : parent.height - transport.height
        x: root.queueOpen ? parent.width - width : parent.width
        visible: x < parent.width
        Behavior on x { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
        onCloseRequested: root.queueOpen = false
    }

    // Playlist files (D57): "Import playlist" in the sidebar, "Export" on the playlist page. The result is said in a toast.
    function safeFileName(name) {
        const cleaned = (name || "").replace(/[\\\/:*?"<>|]/g, "_").trim();
        return cleaned.length > 0 ? cleaned : "playlist";
    }
    function askExportPlaylist() {
        exportDialog.exportId = playlistId;
        exportDialog.currentFile = StandardPaths.writableLocation(StandardPaths.MusicLocation) + "/"
                                   + encodeURIComponent(safeFileName(playlistPage.info.name)) + ".m3u8";
        exportDialog.open();
    }
    FileDialog {
        id: importDialog
        title: "Import playlist"
        fileMode: FileDialog.OpenFile
        nameFilters: ["Playlists (*.m3u *.m3u8)", "All files (*)"]
        onAccepted: {
            const r = Library.importPlaylist(selectedFile);
            TrackActions.toast(r.message);
            if (r.ok) { root.history = []; root.playlistId = r.id; root.page = "playlist"; }
        }
    }
    FileDialog {
        id: exportDialog
        property var exportId: 0
        title: "Export playlist"
        fileMode: FileDialog.SaveFile
        defaultSuffix: "m3u8"
        nameFilters: ["M3U8 playlist (*.m3u8)", "M3U playlist (*.m3u)"]
        onAccepted: TrackActions.toast(Library.exportPlaylist(exportId, selectedFile).message)
    }

    // "Suggest composers…" from Settings (M7b): every album whose works have no composer.
    ComposerDialog {
        id: composerDialog
        anchors.fill: parent
        z: 800
    }

    // Track / album / work menu (right-click or "more") and its toast (M5). Opens where the last press was.
    property point lastPress: Qt.point(0, 0)
    TrackMenu {
        id: trackMenu
        anchors.fill: parent
        z: 900
    }
    Toast {
        id: toast
        z: 950
        anchors.horizontalCenter: parent.horizontalCenter
        y: parent.height - transport.height - height - 16
    }
    Connections {
        target: TrackActions
        function onMenuRequested(spec) { trackMenu.openAt(spec, root.lastPress.x, root.lastPress.y); }
        function onToast(text) { toast.show(text); }
    }

    // Over everything, but lets every press through (accepted = false): it only notices clicks outside the text field
    // that has the keyboard, and takes the keyboard back. No hover, no wheel: those are not touched.
    MouseArea {
        anchors.fill: parent
        z: 1000
        acceptedButtons: Qt.AllButtons
        onPressed: (m) => {
            root.lastPress = Qt.point(m.x, m.y);
            const it = root.activeFocusItem;
            if (it && it instanceof TextInput) {
                const p = it.mapFromItem(null, m.x, m.y);
                if (!it.contains(p)) it.focus = false;
            }
            m.accepted = false;
        }
    }
}
