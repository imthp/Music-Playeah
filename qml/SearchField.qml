import QtQuick
import MusicPlayeah

// 36 px search field with a "Ctrl K" hint. Focused: the border turns accent. With text in it, the hint gives way to a
// clear button (×), which empties the field and keeps the cursor in it.
Item {
    id: field
    property alias text: input.text
    property alias placeholder: hint.text
    signal accepted()
    function focusField() { input.forceActiveFocus(); input.selectAll(); }
    // Focus with the cursor after the text (typing carries on), e.g. when the Search page opens with the first typed letter.
    function focusEnd() { input.forceActiveFocus(); input.cursorPosition = input.length; }
    // Give the keyboard back to the window (Space, arrows go to the player again). The text stays.
    function release() { input.focus = false; }
    function clear() { input.text = ""; input.forceActiveFocus(); }

    implicitWidth: 280
    implicitHeight: Theme.hitTarget

    Rectangle {
        anchors.verticalCenter: parent.verticalCenter
        width: parent.width
        height: 36
        radius: Theme.radiusInput
        color: Theme.surfaceSidebar
        border { color: input.activeFocus ? Theme.accent : Theme.borderSubtle; width: 1 }

        // A click anywhere on the field (not only on the text) puts the cursor in it.
        MouseArea { anchors.fill: parent; cursorShape: Qt.IBeamCursor; onClicked: field.focusEnd() }
        Icon { id: glass; name: "search"; size: 16; color: Theme.textSecondary; x: 12; anchors.verticalCenter: parent.verticalCenter }
        Text {
            id: hint
            anchors { left: glass.right; leftMargin: 8; verticalCenter: parent.verticalCenter }
            visible: input.text.length === 0
            text: "Search your library"
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
        }
        TextInput {
            id: input
            anchors { left: glass.right; leftMargin: 8; right: input.text.length > 0 ? clearButton.left : kbd.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
            color: Theme.textPrimary
            selectionColor: Theme.accent
            selectedTextColor: Theme.textOnAccent
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            clip: true
            onAccepted: field.accepted()
            Keys.onEscapePressed: input.focus = false   // pages with Back handle Esc first (Main's shortcut)
        }
        Text {
            id: kbd
            visible: input.text.length === 0
            anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
            text: "Ctrl K"
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeCaps }
        }
        Item {
            id: clearButton
            visible: input.text.length > 0
            anchors { right: parent.right; rightMargin: 4; verticalCenter: parent.verticalCenter }
            width: 28; height: 28
            Rectangle { anchors.fill: parent; radius: 14; color: clearMouse.containsMouse ? Theme.surfaceCard : "transparent" }
            Icon { anchors.centerIn: parent; name: "close"; size: 12; color: clearMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary }
            MouseArea { id: clearMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: field.clear() }
        }
    }
}
