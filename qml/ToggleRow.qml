import QtQuick
import MusicPlayeah

// A setting that is on or off (M10 Settings): a switch, a label and an optional quieter line under it. The whole row is
// the hit area (at least Theme.hitTarget tall). `toggled(on)` fires on click; the owner sets `checked`.
Item {
    id: row
    property string text
    property string caption
    property bool checked: false
    signal toggled(bool on)

    implicitWidth: 520
    implicitHeight: Math.max(Theme.hitTarget, labels.implicitHeight + 12)
    opacity: enabled ? 1.0 : 0.45

    Rectangle {
        id: knobTrack
        anchors { left: parent.left; top: parent.top; topMargin: (Theme.hitTarget - height) / 2 }
        width: 36; height: 20; radius: 10
        color: row.checked ? Theme.accent : Theme.track
        Behavior on color { ColorAnimation { duration: 120 } }
        Rectangle {
            width: 14; height: 14; radius: 7
            anchors.verticalCenter: parent.verticalCenter
            x: row.checked ? parent.width - width - 3 : 3
            color: row.checked ? Theme.textOnAccent : Theme.knob
            Behavior on x { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
        }
    }
    Column {
        id: labels
        anchors { left: knobTrack.right; leftMargin: 14; right: parent.right; top: parent.top; topMargin: (Theme.hitTarget - 18) / 2 }
        spacing: 2
        Text {
            width: parent.width
            text: row.text
            color: Theme.textPrimary
            wrapMode: Text.Wrap
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
        }
        Text {
            width: parent.width
            visible: row.caption.length > 0
            text: row.caption
            color: Theme.textTertiary
            wrapMode: Text.Wrap
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
        }
    }
    MouseArea {
        anchors.fill: parent
        enabled: row.enabled
        cursorShape: Qt.PointingHandCursor
        onClicked: row.toggled(!row.checked)
    }
}
