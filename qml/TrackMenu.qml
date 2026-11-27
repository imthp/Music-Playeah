import QtQuick
import MusicPlayeah

// The menu behind right-click and "more" on tracks, albums and works (M5): Play next · Add to queue · Add to playlist
// (every playlist, or a new one) · for a playlist row also Move up / Move down / Remove. Opens where the pointer is,
// closes on a click anywhere else or Esc. Lives once in Main.qml and is driven by TrackActions.
Item {
    id: root
    property var spec: ({})
    property var tracks: []
    property var playlists: []
    property real wantedX: 0
    property real wantedY: 0
    readonly property var pl: spec.playlist || null
    readonly property real menuWidth: 264

    visible: false

    function openAt(newSpec, px, py) {
        spec = newSpec;
        tracks = TrackActions.resolve(newSpec);
        playlists = Library.playlists();
        wantedX = px;
        wantedY = py;
        visible = true;
    }
    function close() { visible = false; }

    function count() { return tracks.length; }
    function noun() { return tracks.length === 1 ? "1 track" : tracks.length + " tracks"; }

    function playNext() {
        if (tracks.length === 0) return;
        Player.playNext(tracks);
        TrackActions.toast("Playing next: " + noun());
        close();
    }
    function addToQueue() {
        if (tracks.length === 0) return;
        Player.addToQueue(tracks);
        TrackActions.toast("Added to queue: " + noun());
        close();
    }
    function addToPlaylist(id, name) {
        const ids = tracks.map(t => t.id);
        const added = Library.addToPlaylist(id, ids);
        TrackActions.toast(added > 0 ? "Added " + (added === 1 ? "1 track" : added + " tracks") + " to " + name : "Nothing to add");
        close();
    }
    function addToNewPlaylist() {
        const ids = tracks.map(t => t.id);
        const id = Library.createPlaylist("", ids);
        const made = id > 0 ? Library.playlist(id) : ({});
        TrackActions.toast(id > 0 ? "Added " + noun() + " to " + made.name : "Could not create the playlist");
        close();
    }

    // Click outside, and Esc, close it.
    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; onPressed: root.close() }
    Shortcut { sequence: "Esc"; enabled: root.visible; onActivated: root.close() }

    component MenuRow: Item {
        id: it
        property string icon
        property string label
        property bool enabledAction: true
        signal activated()
        width: parent ? parent.width : 0
        height: 40
        opacity: enabledAction ? 1 : 0.4
        Rectangle { anchors { fill: parent; leftMargin: 6; rightMargin: 6 } radius: 8; color: m.containsMouse && it.enabledAction ? Theme.rowHover : "transparent" }
        Icon { x: 16; anchors.verticalCenter: parent.verticalCenter; name: it.icon; size: 16; color: Theme.textSecondary; visible: it.icon.length > 0 }
        Text {
            anchors { left: parent.left; leftMargin: it.icon.length > 0 ? 44 : 16; right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
            text: it.label
            elide: Text.ElideRight
            color: Theme.textPrimary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium }
        }
        MouseArea { id: m; anchors.fill: parent; hoverEnabled: true; enabled: it.enabledAction; cursorShape: Qt.PointingHandCursor; onClicked: it.activated() }
    }

    Rectangle {
        id: menu
        width: root.menuWidth
        height: col.height + 12
        x: Math.max(8, Math.min(root.wantedX, root.width - width - 8))
        y: Math.max(8, Math.min(root.wantedY, root.height - height - 8))
        radius: 12
        color: Theme.surfaceRaised
        border { width: 1; color: Theme.chipBorder }

        // swallow clicks inside the menu so they do not reach the closer behind it
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }

        Column {
            id: col
            width: parent.width
            y: 6
            Text {
                visible: (root.spec.title || "").length > 0
                width: parent.width
                leftPadding: 16; rightPadding: 16; topPadding: 6; bottomPadding: 8
                text: root.spec.title || ""
                elide: Text.ElideRight
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; weight: Font.DemiBold }
            }
            MenuRow { icon: "play"; label: "Play next"; enabledAction: root.count() > 0; onActivated: root.playNext() }
            MenuRow { icon: "addQueue"; label: "Add to queue"; enabledAction: root.count() > 0; onActivated: root.addToQueue() }

            // playlist rows only
            Rectangle { visible: root.pl !== null; width: parent.width; height: visible ? 1 : 0; color: Theme.borderSubtle }
            MenuRow {
                visible: root.pl !== null && root.pl.position > 0
                height: visible ? 40 : 0
                icon: "chevronUp"; label: "Move up"
                onActivated: { Library.movePlaylistItem(root.pl.id, root.pl.itemId, root.pl.position - 1); root.close(); }
            }
            MenuRow {
                visible: root.pl !== null && root.pl.position < root.pl.count - 1
                height: visible ? 40 : 0
                icon: "chevronDown"; label: "Move down"
                onActivated: { Library.movePlaylistItem(root.pl.id, root.pl.itemId, root.pl.position + 1); root.close(); }
            }
            MenuRow {
                visible: root.pl !== null
                height: visible ? 40 : 0
                icon: "close"; label: "Remove from this playlist"
                onActivated: { Library.removeFromPlaylist(root.pl.id, root.pl.itemId); root.close(); }
            }

            Rectangle { width: parent.width; height: 1; color: Theme.borderSubtle }
            Text {
                width: parent.width
                leftPadding: 16; topPadding: 10; bottomPadding: 6
                text: "Add to playlist"
                color: Theme.textSecondary
                font { family: Theme.fontUi; pixelSize: Theme.sizeCaps; weight: Font.DemiBold; letterSpacing: 0.9; capitalization: Font.AllUppercase }
            }
            ListView {
                id: plist
                width: parent.width
                height: Math.min(contentHeight, 200)
                clip: true
                interactive: contentHeight > height
                boundsBehavior: Flickable.StopAtBounds
                model: root.playlists
                delegate: MenuRow {
                    required property var modelData
                    icon: "playlist"
                    label: modelData.name
                    enabledAction: root.count() > 0 && !(root.pl !== null && root.pl.id === modelData.id)
                    onActivated: root.addToPlaylist(modelData.id, modelData.name)
                }
            }
            MenuRow { icon: "plus"; label: "New playlist"; enabledAction: root.count() > 0; onActivated: root.addToNewPlaylist() }
        }
    }
}
