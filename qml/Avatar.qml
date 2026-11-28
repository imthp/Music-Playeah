import QtQuick
import MusicPlayeah
import "Format.js" as Format

// Round picture of an artist or composer: the photo the user chose (M7b, D25), else initials on a dark disc (online
// photos arrive with M9). `backdrop`: the color behind the disc (RoundedImage draws its round corners in it).
Rectangle {
    id: avatar
    property string name
    property string photoHash: ""
    property int diameter: 88
    property color backdrop: Theme.bg

    width: diameter; height: diameter
    radius: diameter / 2
    color: Theme.avatarBg
    border { width: 1; color: Theme.avatarBorder }

    Text {
        anchors.centerIn: parent
        visible: photo.status !== Image.Ready
        text: Format.initials(avatar.name)
        color: Theme.textSecondary
        font { family: Theme.fontDisplay; pixelSize: Math.round(avatar.diameter * 0.33); weight: Font.Bold; letterSpacing: -0.02 * Math.round(avatar.diameter * 0.33) }
    }
    RoundedImage {
        id: photo
        anchors.fill: parent
        radius: avatar.diameter / 2
        backdrop: avatar.backdrop
        visible: avatar.photoHash.length > 0
        source: visible ? "image://art/" + avatar.photoHash + (avatar.diameter > 128 ? "/600" : "/256") : ""
        sourceSize: Qt.size(avatar.diameter * 2, avatar.diameter * 2)
    }
}
