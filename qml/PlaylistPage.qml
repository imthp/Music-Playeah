import QtQuick
import MusicPlayeah
import "Format.js" as Format

// Playlist page (M5, D56): header (cover tile, name, counts, Play / Shuffle / Add to queue / Export / Rename / Delete) and the tracks in playlist
// order. Right-click (or "more") on a row: Play next, Add to queue, Add to another playlist, Move up / down, Remove.
// Tracks whose file is missing stay in the playlist but are not listed or played (D28); the header says how many.
// Rename: click "Rename", type, Enter. Delete asks once more (the button changes, then goes back after 3 s).
Item {
    id: page
    property var playlistId: 0
    property string backLabel: "Back"
    signal back()
    signal albumClicked(var album)
    signal searchRequested(string text)
    signal deleted()
    signal exportRequested()   // Main owns the save dialog

    property var info: ({})
    property var items: []
    property bool dirty: true
    property bool renaming: false
    property bool confirmDelete: false

    readonly property var currentTrackId: Player.current.id || 0

    function reload() {
        dirty = false;
        info = Library.playlist(playlistId);
        items = Library.playlistTracks(playlistId);
    }
    function reloadKeepScroll() {
        const y = list.contentY;
        reload();
        list.contentY = y;
        list.returnToBounds();
    }
    onPlaylistIdChanged: { renaming = false; confirmDelete = false; if (visible) { reload(); list.positionViewAtBeginning(); } else dirty = true; }
    onVisibleChanged: if (visible) { if (dirty) { reload(); list.positionViewAtBeginning(); } else reloadKeepScroll(); }
    Connections {
        target: Library
        function onPlaylistsChanged() { if (page.visible) page.reloadKeepScroll(); else page.dirty = true; }
        function onRevisionChanged() { if (page.visible) page.reloadKeepScroll(); else page.dirty = true; }
    }

    function playAll(shuffle) {
        if (items.length === 0) return;
        const all = shuffle ? Format.shuffled(items) : items;
        Player.playTracks(all, 0, info.name || "Playlist");
    }
    function commitRename(text) {
        renaming = false;
        const t = text.trim();
        if (t.length > 0 && t !== info.name) Library.renamePlaylist(playlistId, t);
    }
    function askDelete() {
        if (!confirmDelete) { confirmDelete = true; confirmTimer.restart(); return; }
        Library.deletePlaylist(playlistId);
        deleted();
    }
    Timer { id: confirmTimer; interval: 3000; onTriggered: page.confirmDelete = false }

    ListView {
        id: list
        anchors { fill: parent; leftMargin: Theme.pagePaddingSides; rightMargin: Theme.pagePaddingSides - 10 }
        clip: true
        cacheBuffer: 1200
        reuseItems: true
        boundsBehavior: Flickable.StopAtBounds
        model: page.items

        header: Column {
            width: list.width - 10
            spacing: 0
            Item { width: 1; height: Theme.pagePaddingTop - 24 }
            TopBar { width: parent.width; backLabel: page.backLabel; onBack: page.back(); onSearchRequested: (text) => page.searchRequested(text) }
            Item { width: 1; height: 24 }
            Row {
                spacing: 20
                Rectangle {
                    width: 96; height: 96; radius: 12
                    color: Theme.surfaceCard
                    border { width: 1; color: Theme.borderSubtle }
                    Icon { anchors.centerIn: parent; name: "playlist"; size: 40; color: Theme.accent }
                }
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 6
                    Text {
                        visible: !page.renaming
                        width: Math.min(implicitWidth, list.width - 140)
                        text: page.info.name || ""
                        elide: Text.ElideRight
                        color: Theme.textPrimary
                        font { family: Theme.fontDisplay; pixelSize: Theme.sizeAlbumTitle; weight: Font.Bold; letterSpacing: -1.1 }
                    }
                    Rectangle {
                        visible: page.renaming
                        width: Math.min(560, list.width - 140); height: 56
                        radius: Theme.radiusInput
                        color: Theme.surfaceSidebar
                        border { width: 1; color: Theme.accent }
                        TextInput {
                            id: nameInput
                            anchors { fill: parent; leftMargin: 16; rightMargin: 16 }
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.textPrimary
                            selectionColor: Theme.accent
                            selectedTextColor: Theme.textOnAccent
                            clip: true
                            font { family: Theme.fontDisplay; pixelSize: 28; weight: Font.Bold }
                            onAccepted: page.commitRename(text)
                            Keys.onEscapePressed: page.renaming = false
                            onActiveFocusChanged: if (!activeFocus && page.renaming) page.commitRename(text)
                        }
                        onVisibleChanged: if (visible) { nameInput.text = page.info.name || ""; nameInput.forceActiveFocus(); nameInput.selectAll(); }
                    }
                    Text {
                        text: {
                            const n = page.info.tracks || 0;
                            const parts = [Format.plural(n, "track")];
                            if (n > 0) parts.push(Format.time(page.info.durationMs || 0));
                            if ((page.info.unavailable || 0) > 0) parts.push(page.info.unavailable + " unavailable");
                            return parts.join(" · ");
                        }
                        color: Theme.textSecondary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                    }
                }
            }
            Item { width: 1; height: 24 }
            Flow {
                width: parent.width
                spacing: 10
                PillButton { text: "Play"; icon: "play"; primary: true; enabledAction: page.items.length > 0; onClicked: page.playAll(false) }
                PillButton { text: "Shuffle"; icon: "shuffle"; enabledAction: page.items.length > 0; onClicked: page.playAll(true) }
                PillButton { text: "Add to queue"; icon: "addQueue"; enabledAction: page.items.length > 0; onClicked: { Player.addToQueue(page.items); TrackActions.toast("Added to queue: " + Format.plural(page.items.length, "track")); } }
                PillButton { text: "Export"; enabledAction: ((page.info.tracks || 0) + (page.info.unavailable || 0)) > 0; onClicked: page.exportRequested() }
                PillButton { text: "Rename"; onClicked: page.renaming = true }
                PillButton { text: page.confirmDelete ? "Click again to delete" : "Delete"; onClicked: page.askDelete() }
            }
            Item { width: 1; height: 28 }
            Text {
                visible: page.items.length === 0
                text: (page.info.unavailable || 0) > 0 ? "None of this playlist's files are available right now." : "Empty. Right-click any track or album and choose “Add to playlist”."
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            }
        }

        delegate: SongRow {
            id: row
            required property var modelData
            required property int index
            width: list.width - 10
            track: modelData
            extraWidth: 0
            current: modelData.id === page.currentTrackId
            playing: Player.playing
            menuPlaylist: ({ id: page.playlistId, itemId: modelData.itemId, position: index, count: page.items.length })
            onPlay: Player.playTracks(page.items, index, page.info.name || "Playlist")
            onAlbumClicked: page.albumClicked({ id: modelData.albumId })
        }
        footer: Item { width: 1; height: Theme.pagePaddingBottom }
    }
    SmoothScroll { anchors.fill: list; flickable: list }
    VScrollBar { flickable: list; anchors { right: parent.right; rightMargin: 6; top: list.top; bottom: list.bottom } }
}
