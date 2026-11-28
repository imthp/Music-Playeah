import QtQuick
import MusicPlayeah

// The online part of an Artist or Composer page header (milestone 9, SPEC §8c, D93): born / died with places (formed /
// disbanded for a group), genre tags, a short biography and where it is from. Asks Library.requestArtistInfo when the
// person changes (a no-op when the info is fresh or "Artist info online" is off in Settings); what is stored is shown at
// once, so the page works offline. Hidden when there is nothing to show.
Item {
    id: bio
    property int personId: 0
    property string personName: ""
    property var info: ({})
    property bool expanded: false

    readonly property bool has: info.has === true
    readonly property bool loading: info.loading === true
    readonly property string facts: {
        const parts = [];
        const group = info.isGroup === true;
        if (info.born) parts.push((group ? "Formed " : "Born ") + info.born + (info.bornPlace ? ", " + info.bornPlace : ""));
        if (info.died) parts.push((group ? "Disbanded " : "Died ") + info.died + (info.diedPlace ? ", " + info.diedPlace : ""));
        return parts.join("  ·  ");
    }
    readonly property string tagLine: (info.tags || []).join("  ·  ")

    visible: has || loading
    width: parent ? parent.width : 400
    implicitHeight: visible ? column.height : 0
    height: implicitHeight

    function reload() { info = personId > 0 ? Library.artistInfo(personId) : ({}); }
    function ask() { if (personId > 0 && personName.length > 0) Library.requestArtistInfo(personId, personName, false); }
    onPersonIdChanged: { expanded = false; reload(); ask(); }
    onPersonNameChanged: ask()
    Component.onCompleted: { reload(); ask(); }
    Connections {
        target: Library
        function onArtistInfoChanged(id) { if (id === 0 || id === bio.personId) bio.reload(); }
        function onOnlineInfoChanged() { bio.reload(); bio.ask(); }
    }

    Column {
        id: column
        width: parent.width
        spacing: 8

        Text {
            visible: bio.loading && !bio.has
            text: "Looking up information…"
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
        }
        Text {
            visible: bio.facts.length > 0
            width: parent.width
            wrapMode: Text.WordWrap
            text: bio.facts
            color: Theme.textMuted
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1 }
        }
        Text {
            visible: bio.tagLine.length > 0
            width: parent.width
            elide: Text.ElideRight
            text: bio.tagLine
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
        }
        Text {
            id: summary
            visible: (info.summary || "").length > 0
            width: Math.min(parent.width, 720)
            wrapMode: Text.WordWrap
            maximumLineCount: bio.expanded ? 1000 : 4
            elide: Text.ElideRight
            lineHeight: 1.3
            text: info.summary || ""
            color: Theme.textSecondary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            // Qt reports `truncated` only after layout: the toggle appears when four lines are not enough.
        }
        Row {
            visible: summary.visible
            spacing: 14
            LinkText {
                visible: summary.truncated || bio.expanded
                size: Theme.sizeBody - 1
                text: bio.expanded ? "Show less" : "Read more"
                onClicked: bio.expanded = !bio.expanded
            }
            // CC BY-SA asks for the source to be named, with a link (SPEC §8c).
            Text {
                id: sourceText
                text: (info.source === "wikipedia" ? "From Wikipedia" : info.source === "lastfm" ? "From Last.fm" : "")
                      + (info.license ? " · " + info.license : "")
                color: sourceMouse.containsMouse ? Theme.textPrimary : Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1; underline: sourceMouse.containsMouse }
                MouseArea {
                    id: sourceMouse
                    anchors.fill: parent
                    enabled: (info.sourceUrl || "").length > 0
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: Qt.openUrlExternally(info.sourceUrl)
                }
            }
        }
    }
}
