import QtQuick
import MusicPlayeah

// A short message at the bottom of the window, for what a menu did ("Added 3 tracks to Night drive"). Fades after 2.4 s.
Rectangle {
    id: toast
    property string text
    function show(message) {
        text = message;
        opacity = 1;
        hideTimer.restart();
    }

    implicitWidth: label.implicitWidth + 40
    width: Math.min(implicitWidth, 520)
    height: 44
    radius: 22
    color: Theme.surfaceRaised
    border { width: 1; color: Theme.chipBorder }
    opacity: 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: 180 } }
    Timer { id: hideTimer; interval: 2400; onTriggered: toast.opacity = 0 }
    Text {
        id: label
        anchors { fill: parent; leftMargin: 20; rightMargin: 20 }
        verticalAlignment: Text.AlignVCenter
        text: toast.text
        elide: Text.ElideRight
        color: Theme.textPrimary
        font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium }
    }
}
