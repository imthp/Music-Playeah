import QtQuick
import MusicPlayeah

// Settings → Appearance → font (M10, D45): every installed family, each name shown in its own font, with a filter
// field. The bundled Inter is first. Picking one applies it at once (`picked`); the owner stores it.
ModalFrame {
    id: dlg
    property string role: "display"       // display | ui (only for the title)
    property string current: ""
    property var families: []
    property string filter: ""
    readonly property var shown: {
        const f = filter.trim().toLowerCase();
        return f.length === 0 ? families : families.filter((n) => n.toLowerCase().indexOf(f) >= 0);
    }
    signal picked(string family)

    title: role === "display" ? "Display font" : "Interface font"
    subtitle: role === "display" ? "Page and album titles, Now Playing, artist and composer names"
                                 : "Everything else, including all numbers"
    maxWidth: 560
    maxHeight: 640
    onCloseRequested: visible = false

    function openFor(r, cur) {
        role = r;
        current = cur;
        filter = "";
        families = Appearance.fontFamilies();
        visible = true;
        input.forceActiveFocus();
        const i = families.indexOf(cur);
        Qt.callLater(() => list.positionViewAtIndex(Math.max(0, i), i > 0 ? ListView.Center : ListView.Beginning));
    }

    Item {
        anchors.fill: parent
        Rectangle {
            id: field
            anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 28; rightMargin: 28; topMargin: 16 }
            height: Theme.hitTarget
            radius: Theme.radiusInput
            color: Theme.surfaceCard
            border { width: 1; color: input.activeFocus ? Theme.textTertiary : Theme.borderButton }
            TextInput {
                id: input
                anchors { fill: parent; leftMargin: 14; rightMargin: 14 }
                verticalAlignment: TextInput.AlignVCenter
                color: Theme.textPrimary
                selectByMouse: true
                clip: true
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                text: dlg.filter
                onTextEdited: dlg.filter = text
                Keys.onReturnPressed: if (dlg.shown.length > 0) { dlg.picked(dlg.shown[0]); dlg.visible = false; }
            }
            Text {
                anchors { fill: parent; leftMargin: 14 }
                verticalAlignment: Text.AlignVCenter
                visible: input.text.length === 0
                text: "Filter " + dlg.families.length + " fonts"
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            }
        }
        ListView {
            id: list
            anchors { left: parent.left; right: parent.right; top: field.bottom; bottom: parent.bottom; topMargin: 12; bottomMargin: 16 }
            clip: true
            model: dlg.shown
            boundsBehavior: Flickable.StopAtBounds
            reuseItems: true
            delegate: Rectangle {
                id: rowItem
                required property string modelData
                required property int index
                readonly property bool on: modelData === dlg.current
                width: ListView.view.width
                height: 48
                color: rowMouse.containsMouse ? Theme.rowHover : "transparent"
                Text {
                    anchors { left: parent.left; leftMargin: 28; right: mark.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
                    text: rowItem.modelData + (rowItem.index === 0 && rowItem.modelData === Appearance.bundledFont ? "  (built in)" : "")
                    elide: Text.ElideRight
                    color: rowItem.on ? Theme.accent : Theme.textPrimary
                    font { family: rowItem.modelData; pixelSize: 18 }
                }
                Text {
                    id: mark
                    anchors { right: parent.right; rightMargin: 28; verticalCenter: parent.verticalCenter }
                    visible: rowItem.on
                    text: "✓"
                    color: Theme.accent
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                }
                MouseArea {
                    id: rowMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: { dlg.picked(rowItem.modelData); dlg.visible = false; }
                }
            }
        }
        VScrollBar { flickable: list; anchors { right: parent.right; rightMargin: 8; top: list.top; bottom: list.bottom } }
    }
}
