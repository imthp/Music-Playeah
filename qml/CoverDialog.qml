import QtQuick
import QtQuick.Dialogs
import MusicPlayeah

// "Change cover…" (M7a, D25): pick a picture file, or one from the Cover Art Archive. The picture is copied into the app's
// own folder; the music files and the picture's original are never touched. "Use the file's cover" goes back.
ModalFrame {
    id: dlg
    property var albumId: 0
    property var info: ({})
    property var corrections: ({})
    property var candidates: []
    property bool searching: false
    property string note: ""
    property bool noteIsError: false

    title: "Change cover"
    subtitle: info.title ? info.title + (info.artist ? " · " + info.artist : "") : ""
    maxWidth: 860
    onCloseRequested: close()

    function close() { visible = false; }
    function openFor(id) {
        albumId = id;
        info = Library.album(id);
        corrections = Library.albumCorrections(id);
        candidates = [];
        searching = false;
        note = "";
        visible = true;
    }
    function search() {
        candidates = [];
        searching = true;
        note = "Asking the Cover Art Archive…";
        noteIsError = false;
        Library.findCovers(albumId);
    }

    Connections {
        target: Library
        function onCoversFound(id, covers, error) {
            if (id !== dlg.albumId || !dlg.visible) return;
            dlg.searching = false;
            dlg.candidates = covers;
            dlg.note = error;
            dlg.noteIsError = error.length > 0;
        }
        function onCoverChanged(id, ok, message) {
            if (id !== dlg.albumId) return;
            TrackActions.toast(message);
            if (ok && dlg.visible) dlg.close();
            else if (!ok) { dlg.note = message; dlg.noteIsError = true; }
        }
    }

    FileDialog {
        id: picker
        title: "Choose a cover"
        fileMode: FileDialog.OpenFile
        nameFilters: ["Pictures (*.jpg *.jpeg *.png *.webp *.bmp)", "All files (*)"]
        onAccepted: {
            const r = Library.setAlbumCoverFromFile(dlg.albumId, selectedFile);
            TrackActions.toast(r.message);
            if (r.ok) dlg.close(); else { dlg.note = r.message; dlg.noteIsError = true; }
        }
    }

    Item {
        anchors.fill: parent

        Rectangle {
            id: current
            x: 28; y: 24
            width: 200; height: 200; radius: 10
            color: Theme.surfaceCard
            RoundedImage {
                anchors.fill: parent
                radius: 10
                visible: (dlg.info.artHash || "").length > 0
                source: visible ? "image://art/" + dlg.info.artHash + "/600" : ""
                sourceSize: Qt.size(400, 400)
            }
            Icon { anchors.centerIn: parent; visible: !(dlg.info.artHash || "").length; name: "albums"; size: 48; color: Theme.heartIdle }
        }
        Column {
            anchors { left: current.right; leftMargin: 28; right: parent.right; rightMargin: 28; top: current.top }
            spacing: 14
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: dlg.corrections.hasCoverOverride ? "You chose this cover. The music files keep their own." : "This is the cover from your files."
                color: Theme.textSecondary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            }
            Flow {
                width: parent.width
                spacing: 10
                PillButton { text: "Choose a file…"; icon: "image"; onClicked: picker.open() }
                PillButton { text: "Search the Cover Art Archive"; icon: "search"; enabledAction: !dlg.searching; onClicked: dlg.search() }
                PillButton {
                    visible: !!dlg.corrections.hasCoverOverride
                    text: "Use the file's cover"; icon: "undo"
                    onClicked: { if (Library.clearAlbumCover(dlg.albumId)) { TrackActions.toast("Back to the file's cover"); dlg.close(); } }
                }
            }
            Text {
                width: parent.width
                visible: dlg.note.length > 0
                wrapMode: Text.WordWrap
                text: dlg.note
                color: dlg.noteIsError ? Theme.accent : Theme.textSecondary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            }
        }

        GridView {
            id: grid
            anchors { left: parent.left; right: parent.right; top: current.bottom; bottom: parent.bottom; leftMargin: 20; rightMargin: 20; topMargin: 20; bottomMargin: 12 }
            visible: dlg.candidates.length > 0
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            cellWidth: 176
            cellHeight: 196
            model: dlg.candidates
            delegate: Item {
                id: cand
                required property var modelData
                width: grid.cellWidth; height: grid.cellHeight
                Rectangle {
                    anchors { fill: parent; margins: 8 }
                    radius: 10
                    color: candMouse.containsMouse ? Theme.rowHover : "transparent"
                    border { width: 1; color: candMouse.containsMouse ? Theme.borderButton : "transparent" }
                    Image {
                        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 8 }
                        height: width
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        sourceSize: Qt.size(320, 320)
                        source: cand.modelData.thumbnail
                    }
                    Text {
                        anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: 8 }
                        text: cand.modelData.front ? "Front" : "Other"
                        horizontalAlignment: Text.AlignHCenter
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                    }
                }
                MouseArea {
                    id: candMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: { dlg.note = "Downloading…"; dlg.noteIsError = false; Library.setAlbumCoverFromUrl(dlg.albumId, cand.modelData.url); }
                }
            }
        }
    }
}
