import QtQuick
import MusicPlayeah
import "Format.js" as Format

// For You (milestone 9, SPEC §9, D92): suggestions built from what you play and like. Seeds: your top artists and tracks of
// the last 90 days (likes count extra); Last.fm's similar artists / tracks for them (cached 7 days); then two lists:
//   In your library: albums and songs you own and have not played for 30+ days (a classical track stands for its whole work);
//   Discover: artists you do not own, each linking to Last.fm.
// Without a Last.fm API key, or when Last.fm cannot be reached, the library lists are built from the genre and artists of what
// you play (the status line says so). One virtualized list: heading rows, album rows of `cols` cards, song rows, discover rows.
Item {
    id: page
    signal albumClicked(var album)
    signal searchRequested(string text)
    signal artistClicked(string name)

    readonly property var fy: Library.forYou
    readonly property int cover: 180
    readonly property int gap: 24
    readonly property int listWidth: Math.max(1, list.width - 10)
    readonly property int cols: Math.max(1, Math.floor((listWidth + gap) / (cover + gap)))
    readonly property real cellWidth: Math.floor(listWidth / cols)
    readonly property var currentTrackId: Player.current.id || 0

    readonly property var albums: (fy.albums || []).map(a => ({ id: a.albumId, title: a.title, artist: a.artist, artHash: a.artHash || "", because: a.because }))
    readonly property var picks: fy.tracks || []
    // Track maps for the song rows (cover, format…); a work shows under its title.
    readonly property var songs: {
        const found = picks.length > 0 ? Library.tracksByIds(picks.map(p => p.trackId)) : [];
        const out = [];
        for (let i = 0; i < picks.length; ++i) {
            const group = found[i] || [];
            if (group.length === 0) continue;
            const t = Object.assign({}, group[0]);
            if (picks[i].workId > 0 && t.workTitle) t.title = t.workTitle;
            out.push({ track: t, pick: picks[i] });
        }
        return out;
    }
    readonly property var discover: fy.discover || []
    readonly property bool empty: albums.length === 0 && songs.length === 0 && discover.length === 0

    function refresh(force) { Library.refreshForYou(force === true); }
    onVisibleChanged: if (visible) refresh(false)
    Component.onCompleted: if (visible) refresh(false)

    function playPick(pick) {
        const items = Library.suggestionItems(pick.trackId, pick.workId);
        if (items.length > 0) Player.playTracks(items, 0, "For You");
    }

    readonly property var rows: {
        const out = [];
        if (albums.length > 0) {
            out.push({ kind: "heading", title: "Albums in your library", note: "Not played for a while" });
            Format.chunk(albums, cols).forEach(c => out.push({ kind: "albums", albums: c }));
        }
        if (songs.length > 0) {
            out.push({ kind: "heading", title: "Songs and works in your library", note: "Not played for a while" });
            songs.forEach(s => out.push({ kind: "song", track: s.track, pick: s.pick }));
        }
        if (discover.length > 0) {
            out.push({ kind: "heading", title: "Discover", note: "Not in your library; opens Last.fm" });
            discover.forEach(d => out.push({ kind: "discover", item: d }));
        }
        return out;
    }

    readonly property string sentence: {
        if (Library.forYouBusy) return Library.forYouStatus;
        if (fy.noSeeds) return "Play some music, or heart a few tracks, and suggestions appear here.";
        if (fy.status) return fy.status;
        if (empty) return "Nothing new to suggest right now. Play more music, or come back later.";
        return "Based on what you play and like.";
    }

    TopBar {
        id: topBar
        anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: Theme.pagePaddingSides; rightMargin: Theme.pagePaddingSides; topMargin: Theme.pagePaddingTop }
        showBack: false
        onSearchRequested: (text) => page.searchRequested(text)
    }

    ListView {
        id: list
        anchors { left: parent.left; right: parent.right; top: topBar.bottom; bottom: parent.bottom; leftMargin: Theme.pagePaddingSides; rightMargin: Theme.pagePaddingSides }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        bottomMargin: Theme.pagePaddingBottom
        cacheBuffer: 1200
        reuseItems: true
        model: page.rows

        header: Column {
            width: list.width
            spacing: 8
            Item { width: 1; height: 4 }
            Text {
                text: "For You"
                color: Theme.textPrimary
                font { family: Theme.fontDisplay; pixelSize: Theme.sizeAlbumTitle; weight: Font.Bold; letterSpacing: -1.1 }
            }
            Text {
                width: Math.min(list.width, 720)
                wrapMode: Text.WordWrap
                text: page.sentence
                color: Theme.textSecondary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            }
            Row {
                topPadding: 8
                spacing: 10
                PillButton { text: Library.forYouBusy ? "Asking Last.fm…" : "Refresh"; icon: "undo"; enabledAction: !Library.forYouBusy; onClicked: page.refresh(true) }
            }
            Item { width: 1; height: 6 }
        }

        delegate: Item {
            id: cell
            required property var modelData
            readonly property string kind: modelData.kind || ""
            width: list.width
            height: kind === "heading" ? 64 : kind === "albums" ? page.cover + 56 + page.gap : kind === "song" ? 56 : 56

            Loader {
                anchors.fill: parent
                sourceComponent: cell.kind === "heading" ? headingC : cell.kind === "albums" ? albumsC : cell.kind === "song" ? songC : discoverC
            }
            Component {
                id: headingC
                Item {
                    Text {
                        anchors { left: parent.left; bottom: parent.bottom; bottomMargin: 10 }
                        text: cell.modelData.title || ""
                        color: Theme.textPrimary
                        font { family: Theme.fontDisplay; pixelSize: Theme.sizeSection; weight: Font.Bold; letterSpacing: -0.2 }
                    }
                    Text {
                        anchors { right: parent.right; rightMargin: 16; bottom: parent.bottom; bottomMargin: 12 }
                        text: cell.modelData.note || ""
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1 }
                    }
                }
            }
            Component {
                id: albumsC
                AlbumRow {
                    albums: cell.modelData.albums
                    cover: page.cover
                    cellWidth: page.cellWidth
                    onAlbumClicked: (album) => page.albumClicked(album)
                }
            }
            Component {
                id: songC
                SongRow {
                    track: cell.modelData.track
                    extra: cell.modelData.pick.because || ""
                    extraWidth: 220
                    current: cell.modelData.track.id === page.currentTrackId
                    playing: Player.playing
                    onPlay: page.playPick(cell.modelData.pick)
                    onAlbumClicked: page.albumClicked({ id: cell.modelData.track.albumId })
                }
            }
            Component {
                id: discoverC
                Item {
                    Rectangle {
                        anchors.fill: parent
                        radius: Theme.radiusInput
                        color: discoverMouse.containsMouse ? Theme.rowHover : "transparent"
                    }
                    Avatar {
                        id: face
                        x: 8; anchors.verticalCenter: parent.verticalCenter
                        diameter: 40
                        name: cell.modelData.item.name
                    }
                    Column {
                        anchors { left: face.right; leftMargin: 14; right: parent.right; rightMargin: 120; verticalCenter: parent.verticalCenter }
                        spacing: 2
                        Text {
                            width: parent.width
                            elide: Text.ElideRight
                            text: cell.modelData.item.name
                            color: Theme.textPrimary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.DemiBold }
                        }
                        Text {
                            width: parent.width
                            elide: Text.ElideRight
                            text: cell.modelData.item.because
                            color: Theme.textTertiary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
                        }
                    }
                    Text {
                        anchors { right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
                        text: "Open on Last.fm"
                        color: discoverMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1; underline: discoverMouse.containsMouse }
                    }
                    MouseArea {
                        id: discoverMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: Qt.openUrlExternally(cell.modelData.item.url)
                    }
                }
            }
        }

        footer: Item { width: list.width; height: 24 }
    }
    SmoothScroll { anchors.fill: list; flickable: list }
    VScrollBar { flickable: list; anchors { right: parent.right; rightMargin: 6; top: list.top; bottom: list.bottom } }
}
