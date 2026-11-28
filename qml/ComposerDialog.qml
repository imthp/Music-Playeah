import QtQuick
import MusicPlayeah

// "Suggest a composer" (M7b, D82): albums whose works have no composer tag ("No composer tag" in Browse → Works), each
// with who the composer probably is: the library's own evidence (catalog numbers, "Bach: …" titles, the album artist) and,
// on request, MusicBrainz. Choosing one stores it as a correction on the tracks that have no composer (files untouched).
// openFor(albumId) shows one album; openAll() every such album.
ModalFrame {
    id: dlg
    property var albums: []           // [{albumId, title, artist, artHash, tracks, works}]
    property var suggestions: ({})    // albumId -> [{name, reason, detail}]
    property var online: ({})         // albumId -> {state: "asking" | "done", composers: [{name, tracks}], release, error}
    property var single: 0            // 0 = every album without a composer
    property var typed: ({})          // albumId -> text in the "other" field

    title: "Suggest a composer"
    subtitle: albums.length === 0 ? "Every album with works has a composer now."
            : albums.length === 1 ? albums[0].title + (albums[0].artist ? " · " + albums[0].artist : "")
            : albums.length + " albums have works without a composer tag"
    maxWidth: 860
    onCloseRequested: visible = false

    function load() {
        let list = Library.albumsWithoutComposer();
        if (single) list = list.filter(a => a.albumId === single);
        const s = {};
        for (const a of list) s[a.albumId] = Library.composerSuggestions(a.albumId);
        suggestions = s;
        albums = list;
    }
    function openFor(albumId) { single = albumId; online = ({}); typed = ({}); load(); visible = true; }
    function openAll() { single = 0; online = ({}); typed = ({}); load(); visible = true; }

    function ask(albumId) {
        const o = Object.assign({}, online);
        o[albumId] = { state: "asking", composers: [], release: "", error: "" };
        online = o;
        Library.askComposerOnline(albumId);
    }
    function apply(albumId, name) {
        const r = Library.applyComposer(albumId, name);
        TrackActions.toast(r.message || "");
        if (r.ok) {
            load();
            if (albums.length === 0) visible = false;
        }
    }
    function reasonLabel(r) { return r === "catalog" ? "Catalog" : r === "title" ? "Title" : r === "album_artist" ? "Album artist" : ""; }

    Connections {
        target: Library
        function onComposerFound(albumId, composers, release, error) {
            if (!dlg.visible) return;
            const o = Object.assign({}, dlg.online);
            o[albumId] = { state: "done", composers: composers, release: release, error: error };
            dlg.online = o;
        }
    }

    component SuggestionChip: Item {
        id: sc
        property string name
        property string tag
        property string tip
        signal chosen()
        implicitWidth: row.implicitWidth + 28
        implicitHeight: 36
        Rectangle {
            anchors.fill: parent
            radius: height / 2
            color: m.containsMouse ? Theme.accentTint : Theme.surfaceCard
            border { width: 1; color: m.containsMouse ? Theme.accent : Theme.chipBorder }
        }
        Row {
            id: row
            anchors.centerIn: parent
            spacing: 8
            Text { anchors.verticalCenter: parent.verticalCenter; text: sc.name; color: Theme.textPrimary; font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium } }
            Text { anchors.verticalCenter: parent.verticalCenter; visible: sc.tag.length > 0; text: sc.tag; color: Theme.textTertiary; font { family: Theme.fontUi; pixelSize: Theme.sizeMeta } }
        }
        MouseArea { id: m; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: sc.chosen() }
    }

    ListView {
        id: list
        anchors { fill: parent; leftMargin: 20; rightMargin: 20; topMargin: 8; bottomMargin: 12 }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        spacing: 4
        model: dlg.albums
        delegate: Item {
            id: row
            required property var modelData
            readonly property var a: modelData
            readonly property var sugg: dlg.suggestions[a.albumId] || []
            readonly property var answer: dlg.online[a.albumId] || null
            width: ListView.view.width
            height: col.height + 24
            Rectangle { anchors { fill: parent; leftMargin: 4; rightMargin: 4 } radius: 12; color: Theme.surfaceCard; opacity: 0.45 }
            Rectangle {
                id: cover
                x: 20; y: 12
                width: 56; height: 56; radius: 6
                color: Theme.surfaceCard
                RoundedImage {
                    anchors.fill: parent; radius: 6
                    backdrop: Theme.surfaceRaised
                    visible: (row.a.artHash || "").length > 0
                    source: visible ? "image://art/" + row.a.artHash + "/256" : ""
                    sourceSize: Qt.size(112, 112)
                }
            }
            Column {
                id: col
                anchors { left: cover.right; leftMargin: 16; right: parent.right; rightMargin: 20 }
                y: 12
                spacing: 8
                Text {
                    width: parent.width
                    text: row.a.title + (row.a.artist ? " — " + row.a.artist : "")
                    elide: Text.ElideRight
                    color: Theme.textPrimary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1; weight: Font.DemiBold }
                }
                Text {
                    text: row.a.tracks + (row.a.tracks === 1 ? " track" : " tracks") + " in " + row.a.works + (row.a.works === 1 ? " work" : " works") + " without a composer"
                    color: Theme.textTertiary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                }
                Flow {
                    width: parent.width
                    spacing: 8
                    Repeater {
                        model: row.sugg
                        delegate: SuggestionChip {
                            required property var modelData
                            name: modelData.name
                            tag: dlg.reasonLabel(modelData.reason)
                            onChosen: dlg.apply(row.a.albumId, modelData.name)
                        }
                    }
                    Repeater {
                        model: row.answer && row.answer.state === "done" ? row.answer.composers : []
                        delegate: SuggestionChip {
                            required property var modelData
                            name: modelData.name
                            tag: "MusicBrainz"
                            onChosen: dlg.apply(row.a.albumId, modelData.name)
                        }
                    }
                    Chip {
                        visible: !row.answer
                        text: "Ask MusicBrainz"
                        onClicked: dlg.ask(row.a.albumId)
                    }
                }
                // What the suggestions rest on, and MusicBrainz's state.
                Text {
                    width: parent.width
                    visible: text.length > 0
                    wrapMode: Text.WordWrap
                    text: {
                        const parts = row.sugg.filter(s => s.reason !== "album_artist").map(s => s.detail);
                        if (row.answer && row.answer.state === "asking") parts.push("Asking MusicBrainz…");
                        if (row.answer && row.answer.state === "done") parts.push(row.answer.error.length > 0 ? row.answer.error : "MusicBrainz: " + row.answer.release);
                        return parts.join(" · ");
                    }
                    color: row.answer && row.answer.state === "done" && row.answer.error.length > 0 ? Theme.accent : Theme.textTertiary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                }
                // Someone else: typed.
                Row {
                    spacing: 10
                    Rectangle {
                        width: 280; height: 36
                        radius: Theme.radiusInput
                        color: Theme.surfaceCard
                        border { width: 1; color: other.activeFocus ? Theme.textTertiary : Theme.chipBorder }
                        TextInput {
                            id: other
                            anchors { fill: parent; leftMargin: 12; rightMargin: 12 }
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.textPrimary
                            selectByMouse: true
                            clip: true
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                            onAccepted: if (text.trim().length > 0) dlg.apply(row.a.albumId, text)
                        }
                        Text {
                            anchors { fill: parent; leftMargin: 12 }
                            verticalAlignment: Text.AlignVCenter
                            visible: other.text.length === 0
                            text: "Someone else…"
                            color: Theme.heartIdle
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                        }
                    }
                    PillButton {
                        height: 36
                        text: "Set"
                        enabledAction: other.text.trim().length > 0
                        onClicked: dlg.apply(row.a.albumId, other.text)
                    }
                }
            }
        }
        footer: Item {
            width: list.width
            height: 56
            Text {
                anchors { left: parent.left; right: parent.right; leftMargin: 12; rightMargin: 12; verticalCenter: parent.verticalCenter }
                wrapMode: Text.WordWrap
                text: dlg.albums.length > 0 ? "The composer is stored as a correction on the tracks that have none; the files stay as they are. More ▸ Undo my corrections on the album takes it back."
                                            : "Nothing to do here."
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
            }
        }
    }
}
