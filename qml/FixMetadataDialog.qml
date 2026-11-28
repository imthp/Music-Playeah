import QtQuick
import MusicPlayeah
import "Format.js" as Format

// "Fix metadata" for one album (M7a, SPEC §7): find the release on MusicBrainz (or Discogs, M7b) and apply what it says,
// edit the tags by hand, say who the artists in a tag are (M7b), or manage the album's own tags. Corrections are stored in
// the database; the files are never touched (D18).
// Open it with openFor(albumId, "find" | "edit" | "artists" | "tags"). If the album's name changes so much that it merges into another
// album, albumReplaced(newId) tells the page which album to show.
ModalFrame {
    id: dlg
    property var albumId: 0
    property string tab: "find"
    property var info: ({})
    property var corrections: ({})
    property string note: ""
    property bool noteIsError: false

    // find
    property string source: "musicbrainz"   // or "discogs" (M7b, not tested against the real service)
    readonly property string sourceName: source === "discogs" ? "Discogs" : "MusicBrainz"
    property string searchAlbum: ""
    property string searchArtist: ""
    property var results: []
    property var preview: null
    property var checked: ({})
    property bool takeCover: false
    property bool searching: false
    readonly property int selectedCount: Object.keys(checked).filter(k => checked[k]).length
    readonly property var previewList: {
        if (!preview) return [];
        const out = [];
        const albumRows = preview.rows.filter(r => r.scope === "album");
        const trackRows = preview.rows.filter(r => r.scope === "track");
        if (albumRows.length > 0) { out.push({ kind: "head", text: "Album" }); albumRows.forEach(r => out.push({ kind: "row", row: r })); }
        if (trackRows.length > 0) { out.push({ kind: "head", text: "Tracks" }); trackRows.forEach(r => out.push({ kind: "row", row: r })); }
        return out;
    }

    // edit
    property var fields: ({})
    property var editRows: []

    // artists (M7b)
    property var artistRows: []      // [{text, parts, rule}]
    property string editingArtist: ""

    // tags
    property var myTags: []
    property var suggestions: []

    signal albumReplaced(var newId)

    title: "Fix metadata"
    subtitle: info.title ? info.title + (info.artist ? " · " + info.artist : "") : ""
    maxWidth: 940
    onCloseRequested: close()

    function setNote(text, isError) { note = text; noteIsError = isError; }
    function close() { visible = false; }

    function openFor(id, whichTab) {
        albumId = id;
        info = Library.album(id);
        searchAlbum = info.title || "";
        searchArtist = (info.artist || "") === "Various Artists" ? "" : (info.artist || "");
        results = [];
        preview = null;
        checked = ({});
        takeCover = false;
        searching = false;
        setNote("", false);
        refreshCorrections();
        loadEdit();
        loadTags();
        loadArtists();
        tab = whichTab || "find";
        visible = true;
        if (tab === "find") search();
    }
    function refreshCorrections() { corrections = Library.albumCorrections(albumId); }

    // ---------------------------------------------------------------- find
    function search() {
        if (searchAlbum.trim().length === 0) { setNote("Type an album title to search for.", true); return; }
        preview = null;
        results = [];
        if (source === "discogs" && !Library.discogsTokenSet) { setNote("Paste your Discogs token below first.", true); return; }
        searching = true;
        setNote("Searching " + sourceName + "…", false);
        Library.searchReleases(albumId, searchAlbum, searchArtist, source);
    }
    function pick(releaseId) {
        searching = true;
        setNote("Loading the release…", false);
        Library.previewRelease(albumId, releaseId, source);
    }
    function toggleRow(index) {
        const c = Object.assign({}, checked);
        c[index] = !c[index];
        checked = c;
    }
    function selectAll(on) {
        const c = {};
        if (preview) for (const r of preview.rows) c[r.index] = on;
        checked = c;
    }
    function applyRelease() {
        const indexes = Object.keys(checked).filter(k => checked[k]).map(Number);
        const r = Library.applyRelease(albumId, indexes, takeCover);
        finish(r);
    }
    // After a save: say what happened; follow the album if it got another id.
    function finish(r) {
        TrackActions.toast(r.message || "");
        if (!r.ok) { setNote(r.message || "", true); return; }
        if (r.albumId && r.albumId !== albumId) { albumId = r.albumId; albumReplaced(r.albumId); }
        info = Library.album(albumId);
        refreshCorrections();
        loadEdit();
        preview = null;
        close();
    }

    Connections {
        target: Library
        function onReleasesFound(id, releases, error) {
            if (id !== dlg.albumId || !dlg.visible) return;
            dlg.searching = false;
            dlg.results = releases;
            dlg.setNote(error, error.length > 0);
        }
        function onReleasePreview(id, p, error) {
            if (id !== dlg.albumId || !dlg.visible) return;
            dlg.searching = false;
            if (error.length > 0) { dlg.setNote(error, true); return; }
            dlg.setNote("", false);
            const c = {};
            for (const r of p.rows) c[r.index] = r.selected;
            dlg.checked = c;
            dlg.preview = p;
        }
        function onCoverChanged(id, ok, message) {
            if (id !== dlg.albumId) return;
            TrackActions.toast(message);
        }
    }

    // ---------------------------------------------------------------- edit
    function loadEdit() {
        fields = Library.albumFields(albumId);
        const corrected = Library.correctedFields(albumId);
        editRows = Library.albumTracks(albumId).map(t => {
            const row = { id: t.id, trackNo: t.trackNo > 0 ? String(t.trackNo) : "", title: t.title || "", artist: t.artist || "",
                          composer: t.composer || "", corrected: (corrected[String(t.id)] || []).length > 0 };
            row.o = { trackNo: row.trackNo, title: row.title, artist: row.artist, composer: row.composer };
            return row;
        });
    }
    function saveEdit() {
        const albumValues = {};
        const pairs = [["album", fAlbum], ["album_artist", fArtist], ["year", fYear], ["genre", fGenre], ["composer", fComposer]];
        for (const [key, item] of pairs) {
            const orig = (fields[key] || {}).value || "";
            if (item.text !== orig) albumValues[key] = item.text;
        }
        const trackEdits = [];
        for (const r of editRows) {
            const e = {};
            if (r.trackNo !== r.o.trackNo) e.track_no = r.trackNo;
            if (r.title !== r.o.title) e.title = r.title;
            if (r.artist !== r.o.artist) e.artist = r.artist;
            if (r.composer !== r.o.composer) e.composer = r.composer;
            if (Object.keys(e).length > 0) { e.id = r.id; trackEdits.push(e); }
        }
        if (Object.keys(albumValues).length === 0 && trackEdits.length === 0) { setNote("Nothing changed.", false); return; }
        finish(Library.saveAlbumEdits(albumId, albumValues, trackEdits));
    }
    function undoAll() {
        if (Library.revertAlbumCorrections(albumId)) {
            TrackActions.toast("Back to what the files say");
            info = Library.album(albumId);
            refreshCorrections();
            loadEdit();
            preview = null;
            close();
        }
    }

    // ---------------------------------------------------------------- tags
    function loadTags() {
        myTags = Library.userTags(albumId);
        suggestions = Library.allUserTags().filter(t => myTags.indexOf(t) < 0).slice(0, 14);
    }
    function addTag(text) {
        const t = (text || "").trim();
        if (t.length === 0) return;
        if (Library.addUserTag(albumId, t)) { tagInput.text = ""; loadTags(); }
    }
    function removeTag(t) { if (Library.removeUserTag(albumId, t)) loadTags(); }

    // ---------------------------------------------------------------- artists (M7b, D79)
    function loadArtists() { artistRows = Library.albumArtistSplits(albumId); editingArtist = ""; }
    function setParts(text, parts) {
        if (Library.setArtistParts(text, parts)) {
            TrackActions.toast(parts.length === 0 ? "Back to automatic" : parts.length === 1 ? "Kept as one artist" : "Split into " + parts.length + " artists");
            loadArtists();
        }
    }
    function partsOf(typed) { return typed.split(";").map(p => p.trim()).filter(p => p.length > 0); }

    // ---------------------------------------------------------------- pieces
    component Check: Item {
        id: cb
        property bool on: false
        signal toggled()
        width: 24; height: 24
        Rectangle { anchors.fill: parent; radius: 6; color: cb.on ? Theme.accent : "transparent"; border { width: cb.on ? 0 : 1.5; color: Theme.borderButton } }
        Icon { anchors.centerIn: parent; visible: cb.on; name: "check"; size: 14; strokeWidth: 2.6; color: Theme.textOnAccent }
        MouseArea { anchors.fill: parent; anchors.margins: -8; cursorShape: Qt.PointingHandCursor; onClicked: cb.toggled() }
    }
    component Caps: Text {
        color: Theme.textTertiary
        font { family: Theme.fontUi; pixelSize: Theme.sizeCaps; weight: Font.DemiBold; letterSpacing: 0.9; capitalization: Font.AllUppercase }
    }
    component Field: Item {
        id: fld
        property string label
        property alias text: input.text
        property string placeholder
        property bool mixed: false
        signal accepted()
        implicitHeight: 74
        Caps { text: fld.label }
        Rectangle {
            y: 22; width: parent.width; height: 44
            radius: Theme.radiusInput
            color: Theme.surfaceCard
            border { width: 1; color: input.activeFocus ? Theme.textTertiary : Theme.chipBorder }
            TextInput {
                id: input
                anchors { fill: parent; leftMargin: 14; rightMargin: 14 }
                verticalAlignment: TextInput.AlignVCenter
                color: Theme.textPrimary
                selectByMouse: true
                clip: true
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1 }
                onAccepted: fld.accepted()
            }
            Text {
                anchors { fill: parent; leftMargin: 14; rightMargin: 14 }
                verticalAlignment: Text.AlignVCenter
                visible: input.text.length === 0
                text: fld.mixed ? "Different on each track" : fld.placeholder
                elide: Text.ElideRight
                color: Theme.heartIdle
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1 }
            }
        }
    }
    component Cell: Item {
        id: cell
        property alias text: input.text
        signal edited(string value)
        Rectangle { anchors.fill: parent; radius: 6; color: input.activeFocus ? Theme.surfaceCard : "transparent"; border { width: 1; color: input.activeFocus ? Theme.chipBorder : "transparent" } }
        TextInput {
            id: input
            anchors { fill: parent; leftMargin: 8; rightMargin: 8 }
            verticalAlignment: TextInput.AlignVCenter
            color: Theme.textPrimary
            selectByMouse: true
            clip: true
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            onTextEdited: cell.edited(text)
        }
    }
    component TagChip: Item {
        id: tc
        property string text
        signal removed()
        implicitWidth: row.implicitWidth + 28
        implicitHeight: 32
        Rectangle { anchors.fill: parent; radius: height / 2; color: Theme.surfaceCard; border { color: Theme.chipBorder; width: 1 } }
        Row {
            id: row
            anchors.centerIn: parent
            spacing: 8
            Text { anchors.verticalCenter: parent.verticalCenter; text: Format.capitalize(tc.text); color: Theme.textNav; font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1; weight: Font.Medium } }
            Item {
                anchors.verticalCenter: parent.verticalCenter
                width: 16; height: 16
                Icon { anchors.centerIn: parent; name: "close"; size: 12; color: Theme.textTertiary }
                MouseArea { anchors.fill: parent; anchors.margins: -6; cursorShape: Qt.PointingHandCursor; onClicked: tc.removed() }
            }
        }
    }

    // ---------------------------------------------------------------- layout
    Item {
        id: tabs
        anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 20; rightMargin: 20 }
        height: 56
        Row {
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8
            Chip { text: "Find online"; selected: dlg.tab === "find"; onClicked: dlg.tab = "find" }
            Chip { text: "Edit details"; selected: dlg.tab === "edit"; onClicked: dlg.tab = "edit" }
            Chip { text: "Artists"; selected: dlg.tab === "artists"; onClicked: { dlg.loadArtists(); dlg.tab = "artists"; } }
            Chip { text: "Tags"; selected: dlg.tab === "tags"; onClicked: dlg.tab = "tags" }
        }
        Text {
            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
            visible: (dlg.corrections.corrections || 0) > 0
            text: (dlg.corrections.corrections || 0) + " corrections" + (dlg.corrections.source === "musicbrainz" ? " · from MusicBrainz"
                                                                         : dlg.corrections.source === "discogs" ? " · from Discogs" : "")
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
        }
    }
    Text {
        id: noteText
        anchors { left: parent.left; right: parent.right; top: tabs.bottom; leftMargin: 28; rightMargin: 28 }
        height: dlg.note.length > 0 ? 28 : 0
        visible: dlg.note.length > 0
        text: dlg.note
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
        color: dlg.noteIsError ? Theme.accent : Theme.textSecondary
        font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
    }
    Item {
        id: pane
        anchors { left: parent.left; right: parent.right; top: noteText.bottom; bottom: parent.bottom }

        // ============================================================ find: search + results
        Item {
            anchors.fill: parent
            visible: dlg.tab === "find" && dlg.preview === null

            Column {
                id: sourceBox
                anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 28; rightMargin: 28; topMargin: 2 }
                spacing: 6
                Row {
                    spacing: 8
                    Chip { text: "MusicBrainz"; selected: dlg.source === "musicbrainz"; onClicked: { dlg.source = "musicbrainz"; dlg.results = []; dlg.setNote("", false); } }
                    Chip { text: "Discogs"; selected: dlg.source === "discogs"; onClicked: { dlg.source = "discogs"; dlg.results = []; dlg.setNote("", false); } }
                }
                // Discogs could not be tried against the real service while it was built (M7b): say so, plainly.
                Rectangle {
                    visible: dlg.source === "discogs"
                    width: parent.width
                    height: visible ? untested.implicitHeight + 20 : 0
                    radius: 10
                    color: Theme.accentTint
                    border { width: 1; color: Theme.accent }
                    Text {
                        id: untested
                        anchors { left: parent.left; right: parent.right; leftMargin: 14; rightMargin: 14; verticalCenter: parent.verticalCenter }
                        wrapMode: Text.WordWrap
                        text: "Discogs support is untested: it was written from Discogs' documentation and never tried against the real service. Searches may fail, show odd results, or even crash the app. MusicBrainz is the safe choice."
                        color: Theme.textPrimary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
                    }
                }
                Row {
                    visible: dlg.source === "discogs"
                    height: visible ? 44 : 0
                    spacing: 12
                    Rectangle {
                        width: 360; height: 40; radius: Theme.radiusInput
                        color: Theme.surfaceCard
                        border { width: 1; color: tokenInput.activeFocus ? Theme.textTertiary : Theme.chipBorder }
                        TextInput {
                            id: tokenInput
                            anchors { fill: parent; leftMargin: 14; rightMargin: 14 }
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.textPrimary
                            echoMode: TextInput.Password
                            selectByMouse: true
                            clip: true
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                            onAccepted: if (text.trim().length > 0) { Library.setDiscogsToken(text); text = ""; }
                        }
                        Text {
                            anchors { fill: parent; leftMargin: 14 }
                            verticalAlignment: Text.AlignVCenter
                            visible: tokenInput.text.length === 0
                            text: Library.discogsTokenSet ? "Token saved · paste another to replace it" : "Discogs personal token"
                            color: Theme.heartIdle
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                        }
                    }
                    PillButton {
                        height: 40
                        text: "Save token"
                        enabledAction: tokenInput.text.trim().length > 0
                        onClicked: { Library.setDiscogsToken(tokenInput.text); tokenInput.text = ""; }
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: Library.discogsTokenSet ? "Saved" : "discogs.com → Settings → Developers"
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                    }
                }
            }
            Row {
                id: searchRow
                anchors { left: parent.left; right: parent.right; top: sourceBox.bottom; leftMargin: 28; rightMargin: 28; topMargin: 4 }
                spacing: 12
                Field { width: (parent.width - 24 - searchButton.width) * 0.58; label: "Album"; text: dlg.searchAlbum; onTextChanged: dlg.searchAlbum = text; onAccepted: dlg.search() }
                Field { width: (parent.width - 24 - searchButton.width) * 0.42; label: "Artist"; text: dlg.searchArtist; onTextChanged: dlg.searchArtist = text; onAccepted: dlg.search() }
                PillButton { id: searchButton; y: 22; text: "Search"; icon: "search"; primary: true; enabledAction: !dlg.searching; onClicked: dlg.search() }
            }
            ListView {
                anchors { left: parent.left; right: parent.right; top: searchRow.bottom; bottom: parent.bottom; leftMargin: 20; rightMargin: 20; topMargin: 8; bottomMargin: 12 }
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: dlg.results
                delegate: Item {
                    id: hit
                    required property var modelData
                    width: ListView.view.width
                    height: 68
                    Rectangle { anchors { fill: parent; leftMargin: 4; rightMargin: 4 } radius: 10; color: hitMouse.containsMouse ? Theme.rowHover : "transparent" }
                    Column {
                        anchors { left: parent.left; leftMargin: 20; right: matchBadge.left; rightMargin: 16; verticalCenter: parent.verticalCenter }
                        spacing: 3
                        Text {
                            width: parent.width
                            text: hit.modelData.title + (hit.modelData.artist ? " — " + hit.modelData.artist : "")
                            elide: Text.ElideRight
                            color: Theme.textPrimary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1; weight: Font.Medium }
                        }
                        Text {
                            width: parent.width
                            text: [hit.modelData.year > 0 ? hit.modelData.year : "", hit.modelData.format, hit.modelData.trackCount > 0 ? hit.modelData.trackCount + " tracks" : "",
                                   hit.modelData.label, hit.modelData.country].filter(x => String(x).length > 0).join(" · ")
                            elide: Text.ElideRight
                            color: Theme.textTertiary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                        }
                    }
                    Rectangle {
                        id: matchBadge
                        anchors { right: parent.right; rightMargin: 20; verticalCenter: parent.verticalCenter }
                        width: badgeText.implicitWidth + 20; height: 26; radius: 13
                        color: hit.modelData.best ? Theme.accentTint : "transparent"
                        border { width: 1; color: hit.modelData.best ? Theme.accent : Theme.chipBorder }
                        Text {
                            id: badgeText
                            anchors.centerIn: parent
                            text: hit.modelData.best ? "Best match · " + hit.modelData.match + "%" : hit.modelData.match + "%"
                            color: hit.modelData.best ? Theme.accent : Theme.textSecondary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; weight: Font.DemiBold; features: ({ "tnum": 1 }) }
                        }
                    }
                    MouseArea { id: hitMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: dlg.pick(hit.modelData.id) }
                }
            }
        }

        // ============================================================ find: the release and what would change
        Item {
            anchors.fill: parent
            visible: dlg.tab === "find" && dlg.preview !== null

            Item {
                id: previewHead
                anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 28; rightMargin: 28 }
                height: 64
                Row {
                    spacing: 6
                    anchors.verticalCenter: parent.verticalCenter
                    MouseArea {
                        width: backText.implicitWidth + 28; height: 32
                        cursorShape: Qt.PointingHandCursor
                        onClicked: dlg.preview = null
                        Row {
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 4
                            Icon { anchors.verticalCenter: parent.verticalCenter; name: "chevronLeft"; size: 16; color: Theme.textSecondary }
                            Text { id: backText; text: "Results"; color: Theme.textSecondary; font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium } }
                        }
                    }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 2
                        Text { text: dlg.preview ? dlg.preview.title + " — " + dlg.preview.artist : ""; color: Theme.textPrimary; font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1; weight: Font.DemiBold } }
                        Text {
                            text: dlg.preview ? (dlg.preview.year > 0 ? dlg.preview.year + " · " : "") + dlg.preview.trackCount + " tracks on " + dlg.sourceName + ", " + dlg.preview.libraryTracks + " in your library · " + dlg.preview.confidence + "% of the tracks line up" : ""
                            color: dlg.preview && dlg.preview.confidence < 40 ? Theme.accent : Theme.textTertiary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                        }
                    }
                }
            }
            Text {
                anchors { left: parent.left; right: parent.right; top: previewHead.bottom; leftMargin: 28; rightMargin: 28 }
                visible: dlg.preview !== null && dlg.preview.rows.length === 0
                height: visible ? 60 : 0
                wrapMode: Text.WordWrap
                text: "Nothing to change: this release says the same as your tags."
                color: Theme.textSecondary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            }
            ListView {
                id: diffList
                anchors { left: parent.left; right: parent.right; top: previewHead.bottom; bottom: previewFoot.top; leftMargin: 20; rightMargin: 20 }
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: dlg.previewList
                delegate: Item {
                    id: line
                    required property var modelData
                    readonly property bool isHead: modelData.kind === "head"
                    readonly property var row: isHead ? null : modelData.row
                    width: ListView.view.width
                    height: isHead ? 40 : 60
                    Caps { visible: line.isHead; anchors { left: parent.left; leftMargin: 8; bottom: parent.bottom; bottomMargin: 6 } text: line.isHead ? line.modelData.text : "" }
                    Item {
                        visible: !line.isHead
                        anchors.fill: parent
                        Rectangle { anchors { fill: parent; leftMargin: 4; rightMargin: 4 } radius: 10; color: lineMouse.containsMouse ? Theme.rowHover : "transparent" }
                        Check { x: 16; anchors.verticalCenter: parent.verticalCenter; on: line.row ? !!dlg.checked[line.row.index] : false; onToggled: dlg.toggleRow(line.row.index) }
                        Column {
                            anchors { left: parent.left; leftMargin: 56; right: lengths.left; rightMargin: 16; verticalCenter: parent.verticalCenter }
                            spacing: 4
                            Text {
                                width: parent.width
                                text: line.row ? line.row.label + (line.row.track.length > 0 ? " · " + line.row.track : "")
                                                 + (line.row.fromPerformers ? " · from the performers " + dlg.sourceName + " credits" : "")
                                                 + (line.row.field === "credits" ? " · who plays what, shown as credits and instrument chips" : "") : ""
                                elide: Text.ElideRight
                                color: Theme.textTertiary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                            }
                            Row {
                                width: parent.width
                                spacing: 10
                                Text {
                                    width: Math.min(implicitWidth, parent.width * 0.42)
                                    text: line.row ? (line.row.current.length > 0 ? line.row.current : "(empty)") : ""
                                    elide: Text.ElideRight
                                    color: Theme.textTertiary
                                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody; strikeout: line.row && line.row.current.length > 0; italic: line.row && line.row.current.length === 0 }
                                }
                                Icon { anchors.verticalCenter: parent.verticalCenter; name: "chevronLeft"; size: 12; color: Theme.heartIdle; rotation: 180 }
                                Text {
                                    width: parent.width - x
                                    text: line.row ? line.row.proposed : ""
                                    elide: Text.ElideRight
                                    color: Theme.textPrimary
                                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium }
                                }
                            }
                        }
                        // Your file's length, and the release track's under it; the second turns accent when they are
                        // more than 5 s apart (likely the wrong partner, or another recording).
                        Column {
                            id: lengths
                            anchors { right: parent.right; rightMargin: 20; verticalCenter: parent.verticalCenter }
                            width: 92
                            spacing: 4
                            visible: line.row !== null && line.row.scope === "track"
                            readonly property int mine: line.row ? (line.row.lengthMs || 0) : 0
                            readonly property int theirs: line.row ? (line.row.releaseLengthMs || 0) : 0
                            readonly property bool apart: mine > 0 && theirs > 0 && Math.abs(mine - theirs) > 5000
                            Text {
                                width: parent.width
                                horizontalAlignment: Text.AlignRight
                                text: lengths.mine > 0 ? Format.time(lengths.mine) : "–"
                                color: Theme.textSecondary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeBody; features: ({ "tnum": 1 }) }
                            }
                            Text {
                                width: parent.width
                                horizontalAlignment: Text.AlignRight
                                text: (dlg.source === "discogs" ? "Discogs " : "MB ") + (lengths.theirs > 0 ? Format.time(lengths.theirs) : "–")
                                color: lengths.apart ? Theme.accent : Theme.textTertiary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; features: ({ "tnum": 1 }) }
                            }
                        }
                        MouseArea { id: lineMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; z: -1; onClicked: dlg.toggleRow(line.row.index) }
                    }
                }
                footer: Item {
                    width: diffList.width
                    height: dlg.preview && (dlg.preview.unmatched.length > 0 || dlg.preview.unmatchedRelease > 0) ? 64 : 8
                    Text {
                        anchors { left: parent.left; right: parent.right; leftMargin: 12; rightMargin: 12; top: parent.top; topMargin: 12 }
                        visible: parent.height > 8
                        wrapMode: Text.WordWrap
                        text: dlg.preview ? (dlg.preview.unmatched.length > 0 ? dlg.preview.unmatched.length + " of your tracks found no partner on the release. " : "")
                                           + (dlg.preview.unmatchedRelease > 0 ? dlg.preview.unmatchedRelease + " release tracks are not in your library." : "") : ""
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                    }
                }
            }
            Item {
                id: previewFoot
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                height: 76
                Rectangle { anchors { left: parent.left; right: parent.right; top: parent.top } height: 1; color: Theme.borderSubtle }
                Row {
                    anchors { left: parent.left; leftMargin: 28; verticalCenter: parent.verticalCenter }
                    spacing: 18
                    MouseArea { width: allText.implicitWidth; height: 32; cursorShape: Qt.PointingHandCursor; onClicked: dlg.selectAll(true); Text { id: allText; anchors.verticalCenter: parent.verticalCenter; text: "Select all"; color: Theme.textSecondary; font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium } } }
                    MouseArea { width: noneText.implicitWidth; height: 32; cursorShape: Qt.PointingHandCursor; onClicked: dlg.selectAll(false); Text { id: noneText; anchors.verticalCenter: parent.verticalCenter; text: "None"; color: Theme.textSecondary; font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium } } }
                    Row {
                        spacing: 10
                        anchors.verticalCenter: parent.verticalCenter
                        Check { anchors.verticalCenter: parent.verticalCenter; on: dlg.takeCover; onToggled: dlg.takeCover = !dlg.takeCover }
                        Text { anchors.verticalCenter: parent.verticalCenter; text: "Also use its cover"; color: Theme.textSecondary; font { family: Theme.fontUi; pixelSize: Theme.sizeBody } }
                    }
                }
                PillButton {
                    anchors { right: parent.right; rightMargin: 28; verticalCenter: parent.verticalCenter }
                    primary: true
                    text: dlg.selectedCount > 0 ? "Apply " + dlg.selectedCount + (dlg.selectedCount === 1 ? " change" : " changes") : (dlg.takeCover ? "Use the cover" : "Apply")
                    enabledAction: dlg.selectedCount > 0 || dlg.takeCover
                    onClicked: dlg.applyRelease()
                }
            }
        }

        // ============================================================ edit
        Item {
            anchors.fill: parent
            visible: dlg.tab === "edit"

            Grid {
                id: albumGrid
                anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 28; rightMargin: 28; topMargin: 4 }
                columns: 2
                columnSpacing: 16
                rowSpacing: 0
                readonly property real cellWidth: (width - columnSpacing) / 2
                Field { id: fAlbum; width: albumGrid.cellWidth; label: "Album"; text: (dlg.fields.album || {}).value || ""; mixed: !!(dlg.fields.album || {}).mixed }
                Field { id: fArtist; width: albumGrid.cellWidth; label: "Album artist"; text: (dlg.fields.album_artist || {}).value || "" }
                Field { id: fYear; width: albumGrid.cellWidth; label: "Year"; text: (dlg.fields.year || {}).value || ""; mixed: !!(dlg.fields.year || {}).mixed }
                Field { id: fGenre; width: albumGrid.cellWidth; label: "Genre"; text: (dlg.fields.genre || {}).value || ""; mixed: !!(dlg.fields.genre || {}).mixed }
                Field { id: fComposer; width: albumGrid.cellWidth; label: "Composer"; text: (dlg.fields.composer || {}).value || ""; mixed: !!(dlg.fields.composer || {}).mixed }
            }
            Item {
                id: tableHead
                anchors { left: parent.left; right: parent.right; top: albumGrid.bottom; leftMargin: 28; rightMargin: 28; topMargin: 4 }
                height: 32
                Caps { x: 4; anchors.verticalCenter: parent.verticalCenter; text: "#" }
                Caps { x: 64; anchors.verticalCenter: parent.verticalCenter; text: "Title" }
                Caps { x: 64 + (parent.width - 64) * 0.42 + 8; anchors.verticalCenter: parent.verticalCenter; text: "Artist" }
                Caps { x: 64 + (parent.width - 64) * 0.72 + 8; anchors.verticalCenter: parent.verticalCenter; text: "Composer" }
                Rectangle { anchors { left: parent.left; right: parent.right; bottom: parent.bottom } height: 1; color: Theme.borderSubtle }
            }
            ListView {
                anchors { left: parent.left; right: parent.right; top: tableHead.bottom; bottom: editFoot.top; leftMargin: 28; rightMargin: 28 }
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: dlg.editRows
                delegate: Item {
                    id: tr
                    required property var modelData
                    width: ListView.view.width
                    height: 44
                    readonly property real rest: width - 64
                    Rectangle { x: 0; anchors.verticalCenter: parent.verticalCenter; width: 6; height: 6; radius: 3; color: Theme.accent; visible: tr.modelData.corrected; opacity: 0.9 }
                    Cell { x: 8; width: 48; height: 36; anchors.verticalCenter: parent.verticalCenter; text: tr.modelData.trackNo; onEdited: (v) => tr.modelData.trackNo = v }
                    Cell { x: 64; width: tr.rest * 0.42; height: 36; anchors.verticalCenter: parent.verticalCenter; text: tr.modelData.title; onEdited: (v) => tr.modelData.title = v }
                    Cell { x: 64 + tr.rest * 0.42 + 4; width: tr.rest * 0.30 - 4; height: 36; anchors.verticalCenter: parent.verticalCenter; text: tr.modelData.artist; onEdited: (v) => tr.modelData.artist = v }
                    Cell { x: 64 + tr.rest * 0.72 + 4; width: tr.rest * 0.28 - 4; height: 36; anchors.verticalCenter: parent.verticalCenter; text: tr.modelData.composer; onEdited: (v) => tr.modelData.composer = v }
                }
            }
            Item {
                id: editFoot
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                height: 76
                Rectangle { anchors { left: parent.left; right: parent.right; top: parent.top } height: 1; color: Theme.borderSubtle }
                PillButton {
                    anchors { left: parent.left; leftMargin: 28; verticalCenter: parent.verticalCenter }
                    visible: (dlg.corrections.corrections || 0) > 0
                    text: "Undo my corrections"; icon: "undo"
                    onClicked: dlg.undoAll()
                }
                PillButton { anchors { right: parent.right; rightMargin: 28; verticalCenter: parent.verticalCenter } text: "Save"; primary: true; onClicked: dlg.saveEdit() }
            }
        }

        // ============================================================ artists (M7b, D79)
        Item {
            anchors.fill: parent
            visible: dlg.tab === "artists"
            Text {
                id: artistsIntro
                anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 28; rightMargin: 28; topMargin: 4 }
                wrapMode: Text.WordWrap
                text: "When a tag names several people (\"Lorn, Dolor\"), the album also shows on each one's page. The tag itself stays as written. Separate names with \";\". This applies to every album with the same tag."
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
            }
            ListView {
                anchors { left: parent.left; right: parent.right; top: artistsIntro.bottom; bottom: parent.bottom; leftMargin: 20; rightMargin: 20; topMargin: 12; bottomMargin: 12 }
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: dlg.artistRows
                delegate: Item {
                    id: ar
                    required property var modelData
                    readonly property bool editing: dlg.editingArtist === modelData.text
                    width: ListView.view.width
                    height: arCol.height + 20
                    Rectangle { anchors { fill: parent; leftMargin: 4; rightMargin: 4; topMargin: 2; bottomMargin: 2 } radius: 10; color: arMouse.containsMouse || ar.editing ? Theme.rowHover : "transparent" }
                    MouseArea { id: arMouse; anchors.fill: parent; hoverEnabled: true; z: -1 }
                    Column {
                        id: arCol
                        x: 20; y: 10
                        width: parent.width - 40
                        spacing: 8
                        Row {
                            width: parent.width
                            spacing: 10
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                text: ar.modelData.text
                                color: Theme.textPrimary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1; weight: Font.DemiBold }
                            }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                text: ar.modelData.parts.length > 1 ? "→ " + ar.modelData.parts.join("  ·  ") : "one artist"
                                color: ar.modelData.parts.length > 1 ? Theme.textSecondary : Theme.textTertiary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                            }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                text: ar.modelData.rule === "manual" ? "· yours" : ar.modelData.rule === "musicbrainz" ? "· from MusicBrainz"
                                    : ar.modelData.rule === "discogs" ? "· from Discogs" : ar.modelData.rule === "tag" ? "· from the file's ARTISTS tag"
                                    : "· automatic"
                                color: Theme.textTertiary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                            }
                        }
                        Text {
                            visible: ar.modelData.composerParts.length > 0
                            width: parent.width
                            wrapMode: Text.WordWrap
                            text: ar.modelData.composerParts.join(", ") + (ar.modelData.composerParts.length > 1 ? " are" : " is")
                                  + " the composer here, so the album stays on the composer's page and isn't listed under "
                                  + (ar.modelData.composerParts.length > 1 ? "them" : "that name") + " as an artist."
                            color: Theme.textTertiary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                        }
                        Row {
                            spacing: 8
                            visible: !ar.editing
                            Chip { text: "Split…"; onClicked: dlg.editingArtist = ar.modelData.text }
                            Chip { visible: ar.modelData.parts.length > 1 || ar.modelData.rule !== ""; text: "Keep as one"; onClicked: dlg.setParts(ar.modelData.text, [ar.modelData.text]) }
                            Chip { visible: ar.modelData.rule !== "" && ar.modelData.rule !== "tag"; text: "Automatic"; onClicked: dlg.setParts(ar.modelData.text, []) }
                        }
                        Row {
                            spacing: 10
                            visible: ar.editing
                            Rectangle {
                                width: Math.min(460, arCol.width - 220); height: 40; radius: Theme.radiusInput
                                color: Theme.surfaceCard
                                border { width: 1; color: partsInput.activeFocus ? Theme.textTertiary : Theme.chipBorder }
                                TextInput {
                                    id: partsInput
                                    anchors { fill: parent; leftMargin: 14; rightMargin: 14 }
                                    verticalAlignment: TextInput.AlignVCenter
                                    color: Theme.textPrimary
                                    selectByMouse: true
                                    clip: true
                                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                                    text: ar.editing ? ar.modelData.parts.join("; ") : ""
                                    onAccepted: dlg.setParts(ar.modelData.text, dlg.partsOf(text))
                                }
                            }
                            PillButton { height: 40; text: "Save"; primary: true; onClicked: dlg.setParts(ar.modelData.text, dlg.partsOf(partsInput.text)) }
                            PillButton { height: 40; text: "Cancel"; onClicked: dlg.editingArtist = "" }
                        }
                    }
                }
                footer: Text {
                    width: parent ? parent.width : 0
                    visible: dlg.artistRows.length === 0
                    height: visible ? 60 : 0
                    leftPadding: 12; topPadding: 16
                    text: "No artist names on this album."
                    color: Theme.textTertiary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                }
            }
        }

        // ============================================================ tags
        Flickable {
            anchors.fill: parent
            visible: dlg.tab === "tags"
            contentHeight: tagCol.height + 32
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            Column {
                id: tagCol
                x: 28
                y: 4
                width: parent.width - 56
                spacing: 12

                Caps { text: "From the files" }
                Text {
                    width: parent.width
                    wrapMode: Text.WordWrap
                    visible: (dlg.info.instruments || "").length > 0
                    text: Format.capitalize(dlg.info.instruments || "")
                    color: Theme.textSecondary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                }
                Text {
                    visible: (dlg.info.instruments || "").length === 0
                    text: "No instruments are written in the files."
                    color: Theme.textTertiary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                }
                Item { width: 1; height: 8 }
                Caps { text: "Your tags" }
                Flow {
                    width: parent.width
                    spacing: 8
                    Repeater {
                        model: dlg.myTags
                        delegate: TagChip { required property string modelData; text: modelData; onRemoved: dlg.removeTag(modelData) }
                    }
                    Text {
                        visible: dlg.myTags.length === 0
                        text: "None yet. Tags are yours: \"late night\", \"baroque\", \"for the car\"."
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                    }
                }
                Row {
                    spacing: 12
                    Rectangle {
                        width: 320; height: 44; radius: Theme.radiusInput
                        color: Theme.surfaceCard
                        border { width: 1; color: tagInput.activeFocus ? Theme.textTertiary : Theme.chipBorder }
                        TextInput {
                            id: tagInput
                            anchors { fill: parent; leftMargin: 14; rightMargin: 14 }
                            verticalAlignment: TextInput.AlignVCenter
                            color: Theme.textPrimary
                            selectByMouse: true
                            maximumLength: 40
                            clip: true
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1 }
                            onAccepted: dlg.addTag(text)
                        }
                        Text {
                            anchors { fill: parent; leftMargin: 14 }
                            verticalAlignment: Text.AlignVCenter
                            visible: tagInput.text.length === 0
                            text: "Add a tag"
                            color: Theme.heartIdle
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody + 1 }
                        }
                    }
                    PillButton { text: "Add"; icon: "plus"; enabledAction: tagInput.text.trim().length > 0; onClicked: dlg.addTag(tagInput.text) }
                }
                Item { width: 1; height: 8; visible: dlg.suggestions.length > 0 }
                Caps { visible: dlg.suggestions.length > 0; text: "Used on other albums" }
                Flow {
                    width: parent.width
                    visible: dlg.suggestions.length > 0
                    spacing: 8
                    Repeater {
                        model: dlg.suggestions
                        delegate: Chip { required property string modelData; text: Format.capitalize(modelData); onClicked: dlg.addTag(modelData) }
                    }
                }
            }
        }
    }
}
