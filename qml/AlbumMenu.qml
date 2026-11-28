import QtQuick
import MusicPlayeah

// The menu behind the album page's "more" button (M7a): Fix metadata · Edit details · Tags · Change cover · Undo corrections.
// Opens under the point it is given, closes on a click elsewhere or Esc. The page decides what each entry does.
Item {
    id: root
    property real wantedX: 0
    property real wantedY: 0
    property bool hasCorrections: false
    readonly property real menuWidth: 264
    signal fixRequested()
    signal editRequested()
    signal tagsRequested()
    signal coverRequested()
    signal undoRequested()

    visible: false
    z: 50

    function openAt(px, py, corrected) {
        wantedX = px;
        wantedY = py;
        hasCorrections = corrected;
        visible = true;
    }
    function close() { visible = false; }

    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; onPressed: root.close() }
    Shortcut { sequence: "Esc"; enabled: root.visible; onActivated: root.close() }

    component MenuRow: Item {
        id: it
        property string icon
        property string label
        signal activated()
        width: parent ? parent.width : 0
        height: 40
        Rectangle { anchors { fill: parent; leftMargin: 6; rightMargin: 6 } radius: 8; color: m.containsMouse ? Theme.rowHover : "transparent" }
        Icon { x: 16; anchors.verticalCenter: parent.verticalCenter; name: it.icon; size: 16; color: Theme.textSecondary }
        Text {
            anchors { left: parent.left; leftMargin: 44; right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
            text: it.label
            elide: Text.ElideRight
            color: Theme.textPrimary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium }
        }
        MouseArea { id: m; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: { root.close(); it.activated(); } }
    }

    Rectangle {
        width: root.menuWidth
        height: col.height + 12
        x: Math.max(8, Math.min(root.wantedX, root.width - width - 8))
        y: Math.max(8, Math.min(root.wantedY, root.height - height - 8))
        radius: 12
        color: Theme.surfaceRaised
        border { width: 1; color: Theme.chipBorder }
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }
        Column {
            id: col
            width: parent.width
            y: 6
            MenuRow { icon: "wand"; label: "Fix metadata…"; onActivated: root.fixRequested() }
            MenuRow { icon: "edit"; label: "Edit details…"; onActivated: root.editRequested() }
            MenuRow { icon: "tag"; label: "Tags…"; onActivated: root.tagsRequested() }
            MenuRow { icon: "image"; label: "Change cover…"; onActivated: root.coverRequested() }
            Rectangle { visible: root.hasCorrections; width: parent.width; height: visible ? 1 : 0; color: Theme.borderSubtle }
            MenuRow { visible: root.hasCorrections; height: visible ? 40 : 0; icon: "undo"; label: "Undo my corrections"; onActivated: root.undoRequested() }
        }
    }
}
