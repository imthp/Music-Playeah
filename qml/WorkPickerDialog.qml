import QtQuick
import MusicPlayeah

// Pick another work of the same composer (M7b, D80): what a work is merged into, or where a recording moves.
// openFor(workId, title, subtitle); `picked(workId)` with the choice.
ModalFrame {
    id: dlg
    property var workId: 0
    property var candidates: []
    property string filter: ""
    signal picked(var workId)

    maxWidth: 680
    maxHeight: 640
    onCloseRequested: visible = false

    readonly property var shown: {
        const f = filter.trim().toLowerCase();
        return f.length === 0 ? candidates
                              : candidates.filter(w => (w.title + " " + (w.catalog || "")).toLowerCase().indexOf(f) >= 0);
    }

    function openFor(id, heading, sub) {
        workId = id;
        title = heading;
        subtitle = sub || "";
        candidates = Library.mergeCandidates(id);
        filter = "";
        filterInput.text = "";
        visible = true;
        filterInput.forceActiveFocus();
    }

    Rectangle {
        id: filterBox
        anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 24; rightMargin: 24; topMargin: 12 }
        height: 44
        radius: Theme.radiusInput
        color: Theme.surfaceCard
        border { width: 1; color: filterInput.activeFocus ? Theme.textTertiary : Theme.chipBorder }
        Icon { x: 14; anchors.verticalCenter: parent.verticalCenter; name: "search"; size: 16; color: Theme.textTertiary }
        TextInput {
            id: filterInput
            anchors { fill: parent; leftMargin: 40; rightMargin: 14 }
            verticalAlignment: TextInput.AlignVCenter
            color: Theme.textPrimary
            selectByMouse: true
            clip: true
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1 }
            onTextChanged: dlg.filter = text
            onAccepted: if (dlg.shown.length === 1) { dlg.visible = false; dlg.picked(dlg.shown[0].id); }
        }
        Text {
            anchors { fill: parent; leftMargin: 40 }
            verticalAlignment: Text.AlignVCenter
            visible: filterInput.text.length === 0
            text: "Filter the composer's works"
            color: Theme.heartIdle
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1 }
        }
    }
    ListView {
        anchors { left: parent.left; right: parent.right; top: filterBox.bottom; bottom: parent.bottom; leftMargin: 16; rightMargin: 16; topMargin: 8; bottomMargin: 12 }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: dlg.shown
        delegate: Item {
            id: w
            required property var modelData
            width: ListView.view.width
            height: 56
            Rectangle { anchors { fill: parent; leftMargin: 4; rightMargin: 4 } radius: 10; color: wm.containsMouse ? Theme.rowHover : "transparent" }
            Column {
                anchors { left: parent.left; leftMargin: 16; right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
                spacing: 2
                Text {
                    width: parent.width
                    text: w.modelData.title
                    elide: Text.ElideRight
                    color: Theme.textPrimary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1; weight: Font.Medium }
                }
                Text {
                    text: [w.modelData.catalog || "", w.modelData.recordings + (w.modelData.recordings === 1 ? " recording" : " recordings")].filter(x => x.length > 0).join(" · ")
                    color: Theme.textTertiary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                }
            }
            MouseArea { id: wm; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: { dlg.visible = false; dlg.picked(w.modelData.id); } }
        }
        footer: Text {
            width: parent ? parent.width : 0
            visible: dlg.shown.length === 0
            height: visible ? 60 : 0
            leftPadding: 16; topPadding: 16
            text: dlg.candidates.length === 0 ? "The composer has no other work in your library." : "No work matches."
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
        }
    }
}
