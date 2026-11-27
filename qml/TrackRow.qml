import QtQuick
import MusicPlayeah

// One track (M4-Album grid: 48 # · title · 48 heart · 80 plays · 72 time), 44 px tall.
// `indent` for movements under a work header. Playing: accent tint and title, bars instead of the number.
// Double-click (or the play icon shown over the number on hover) plays from this track.
Item {
    id: row
    property string number          // "3" or "IV."
    property string title
    property string subtitle        // optional second text after the title, tertiary (e.g. the artist)
    property int plays: 0
    property string time
    property bool current: false    // this track is loaded in the player
    property bool playing: false    // ... and audible
    property bool indent: false
    property var trackId: 0         // the track the heart likes (0 = no heart yet)
    property var menuPlaylist: null // {id, itemId, position, count} when this row is a playlist row (M5)
    signal play()
    function openMenu() { if (row.trackId) TrackActions.trackMenu(row.trackId, row.title, row.menuPlaylist); }

    // Rich text needs &, < escaped (titles like "Bach & Sons").
    function esc(t) { return t.replace(/&/g, "&amp;").replace(/</g, "&lt;"); }

    height: Theme.hitTarget

    Rectangle {
        anchors.fill: parent
        radius: Theme.radiusInput
        color: row.current ? Theme.accentTint : (mouse.containsMouse ? Theme.rowHover : "transparent")
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onDoubleClicked: row.play()
        onClicked: (m) => { if (m.button === Qt.RightButton) row.openMenu(); }
    }

    // # column (48)
    Item {
        id: numberCell
        x: 0; width: 48; height: parent.height
        Text {
            anchors { right: parent.right; rightMargin: row.indent ? 8 : 16; verticalCenter: parent.verticalCenter }
            visible: !row.current && !mouse.containsMouse
            text: row.number
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody; features: ({ "tnum": 1 }) }
        }
        PlayingBars {
            anchors { right: parent.right; rightMargin: row.indent ? 10 : 14; verticalCenter: parent.verticalCenter }
            visible: row.current && !mouse.containsMouse
            running: row.current && row.playing
            size: 14
        }
        Item {
            anchors { right: parent.right; rightMargin: row.indent ? 6 : 10; verticalCenter: parent.verticalCenter }
            width: 24; height: 24
            visible: mouse.containsMouse
            Icon { anchors.centerIn: parent; name: row.current && row.playing ? "pause" : "play"; size: 14; filled: true; color: Theme.textPrimary }
            MouseArea {
                anchors { fill: parent; margins: -10 }
                cursorShape: Qt.PointingHandCursor
                onClicked: row.current ? Player.playPause() : row.play()
            }
        }
    }

    // title
    Text {
        id: titleText
        anchors { left: numberCell.right; leftMargin: row.indent ? 20 : 16; right: heartCell.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
        text: row.subtitle.length > 0 ? esc(row.title) + "  <font color='" + Theme.textTertiary + "'>" + esc(row.subtitle) + "</font>" : row.title
        textFormat: row.subtitle.length > 0 ? Text.StyledText : Text.PlainText
        elide: Text.ElideRight
        maximumLineCount: 1
        color: row.current ? Theme.accent : Theme.textPrimary
        font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: row.current ? Font.DemiBold : Font.Medium }
    }

    // more: right-click does the same (M5). Drawn over the end of the title, only while the row is hovered.
    Item {
        id: moreCell
        anchors { right: heartCell.left; verticalCenter: parent.verticalCenter }
        width: 32; height: 32
        visible: row.trackId && (mouse.containsMouse || moreMouse.containsMouse)
        Rectangle { anchors.fill: parent; radius: 16; color: moreMouse.containsMouse ? Theme.surfaceCard : "transparent" }
        Icon { anchors.centerIn: parent; name: "more"; size: 16; strokeWidth: 3; color: moreMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary }
        MouseArea { id: moreMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: row.openMenu() }
    }

    // heart (48)
    Item {
        id: heartCell
        anchors { right: playsCell.left } width: 48; height: parent.height
        HeartButton { anchors.centerIn: parent; kind: "track"; refId: row.trackId; label: row.title }
    }

    Text {
        id: playsCell
        anchors { right: timeCell.left; verticalCenter: parent.verticalCenter }
        width: 80; horizontalAlignment: Text.AlignRight
        text: row.plays > 0 ? row.plays : ""
        color: Theme.textTertiary
        font { family: Theme.fontUi; pixelSize: Theme.sizeBody; features: ({ "tnum": 1 }) }
    }
    Text {
        id: timeCell
        anchors { right: parent.right; verticalCenter: parent.verticalCenter }
        // Columns line up with the header in or out of a work panel (rows in a panel are inset 8 px).
        width: row.indent ? 64 : 72; rightPadding: row.indent ? 8 : 16; horizontalAlignment: Text.AlignRight
        text: row.time
        color: Theme.textSecondary
        font { family: Theme.fontUi; pixelSize: Theme.sizeBody; features: ({ "tnum": 1 }) }
    }
}
