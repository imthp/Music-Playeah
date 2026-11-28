import QtQuick
import MusicPlayeah

// A small menu of actions (M7b, same look as AlbumMenu): openAt(x, y, items) with items [{key, label, icon}], or
// {separator: true}. Closes on a click elsewhere or Esc; `triggered(key)` says which one was chosen.
Item {
    id: root
    property real wantedX: 0
    property real wantedY: 0
    property var items: []
    property var context: null   // whatever the opener wants back with the choice
    readonly property real menuWidth: 300
    signal triggered(string key, var context)

    visible: false
    z: 50

    function openAt(px, py, list, ctx) {
        wantedX = px;
        wantedY = py;
        items = list;
        context = ctx === undefined ? null : ctx;
        visible = true;
    }
    function close() { visible = false; }

    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; onPressed: root.close() }
    Shortcut { sequence: "Esc"; enabled: root.visible; onActivated: root.close() }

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
            Repeater {
                model: root.items
                delegate: Item {
                    id: it
                    required property var modelData
                    readonly property bool separator: modelData.separator === true
                    width: col.width
                    height: separator ? 9 : 40
                    Rectangle { visible: it.separator; anchors.verticalCenter: parent.verticalCenter; width: parent.width; height: 1; color: Theme.borderSubtle }
                    Rectangle { visible: !it.separator; anchors { fill: parent; leftMargin: 6; rightMargin: 6 } radius: 8; color: m.containsMouse ? Theme.rowHover : "transparent" }
                    Icon { visible: !it.separator; x: 16; anchors.verticalCenter: parent.verticalCenter; name: it.modelData.icon || ""; size: 16; color: Theme.textSecondary }
                    Text {
                        visible: !it.separator
                        anchors { left: parent.left; leftMargin: 44; right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
                        text: it.modelData.label || ""
                        elide: Text.ElideRight
                        color: Theme.textPrimary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium }
                    }
                    MouseArea {
                        id: m
                        anchors.fill: parent
                        enabled: !it.separator
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: { const k = it.modelData.key; const c = root.context; root.close(); root.triggered(k, c); }
                    }
                }
            }
        }
    }
}
