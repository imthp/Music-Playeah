import QtQuick
import MusicPlayeah

// A dialog card over a dimmed page (M7a): title, close button and a content area (the children go there). A click on
// the dimmed part and Esc ask to close; the owner decides (it may ask first). Fill the page with it (anchors.fill).
Item {
    id: frame
    property string title
    property string subtitle
    property int maxWidth: 880
    property int maxHeight: 720
    default property alias content: body.data
    readonly property alias bodyItem: body
    signal closeRequested()

    visible: false
    z: 60

    Rectangle {
        anchors.fill: parent
        color: Theme.scrim
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; onClicked: frame.closeRequested() }
    }
    Shortcut { sequence: "Esc"; enabled: frame.visible; onActivated: frame.closeRequested() }

    Rectangle {
        id: card
        anchors.centerIn: parent
        width: Math.min(frame.maxWidth, frame.width - 48)
        height: Math.min(frame.maxHeight, frame.height - 48)
        radius: Theme.radiusCard + 4
        color: Theme.surfaceRaised
        border { width: 1; color: Theme.chipBorder }
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }  // clicks inside never reach the dimmed part

        Item {
            id: header
            anchors { left: parent.left; right: parent.right; top: parent.top }
            height: 76
            Column {
                anchors { left: parent.left; leftMargin: 28; right: closeButton.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
                spacing: 2
                Text {
                    width: parent.width
                    text: frame.title
                    elide: Text.ElideRight
                    color: Theme.textPrimary
                    font { family: Theme.fontDisplay; pixelSize: Theme.sizeSection; weight: Font.Bold; letterSpacing: -0.3 }
                }
                Text {
                    width: parent.width
                    visible: text.length > 0
                    text: frame.subtitle
                    elide: Text.ElideRight
                    color: Theme.textTertiary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                }
            }
            Item {
                id: closeButton
                anchors { right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
                width: Theme.hitTarget; height: Theme.hitTarget
                Rectangle { anchors.fill: parent; radius: width / 2; color: closeMouse.containsMouse ? Theme.rowHover : "transparent" }
                Icon { anchors.centerIn: parent; name: "close"; size: 18; color: Theme.textSecondary }
                MouseArea { id: closeMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: frame.closeRequested() }
            }
            Rectangle { anchors { left: parent.left; right: parent.right; bottom: parent.bottom } height: 1; color: Theme.borderSubtle }
        }

        Item {
            id: body
            anchors { left: parent.left; right: parent.right; top: header.bottom; bottom: parent.bottom }
        }
    }
}
