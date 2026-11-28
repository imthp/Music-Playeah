import QtQuick
import MusicPlayeah
import "WorkTitles.js" as WorkTitles
import "Format.js" as Format

// Queue panel (SPEC §10, M5): slides in from the right over the page. What plays now, then "Up next" in play order, which
// is the shuffled order while shuffle is on. Double-click (or the cover's play button) jumps to a track; the cross removes
// it. "Clear" drops everything after the playing track. The end of the queue is a stop (D20), so the list simply ends.
// Works (D60): two or more neighbouring movements of one recording sit under the album page's WorkHeader (title, catalog,
// "N movements · time", play, queue menu, heart), as numbered rows like on the album page. Grips: the one on a heading
// drags the whole work, the one on a row drags that track (a movement dragged out of its work just becomes a track of its
// own). While dragging, a label follows the pointer and a line shows where it will land; near the top or bottom edge the
// list scrolls by itself.
// "Up next" is a ListView on Player.upNext (a list model), so only the rows on screen exist, however long the queue is.
// Whenever the playing track changes the list goes back to the top, where "Now playing" is.
Rectangle {
    id: panel
    signal closeRequested()

    // The whole queue, read once per change and only while the panel is open: movement titles need their siblings.
    readonly property var all: visible ? Player.items : []
    readonly property int firstUp: Player.currentIndex + 1          // currentIndex -1 (nothing audible yet): everything is up next
    readonly property int rowHeight: 56
    readonly property bool hasNow: Player.currentIndex >= 0
    readonly property var nowItem: hasNow ? Player.current : null

    // Over Now Playing the list sits straight on Now Playing's blurred backdrop: no panel colour, no divider, and white
    // highlights instead of the app's surfaces (D59).
    property bool overNowPlaying: false
    readonly property color hoverColor: overNowPlaying ? "#14FFFFFF" : Theme.rowHover
    readonly property color nowColor: overNowPlaying ? "#1AFFFFFF" : Theme.accentTint
    readonly property color liftColor: overNowPlaying ? "#2EFFFFFF" : Theme.surfaceCard
    color: overNowPlaying ? "transparent" : Theme.surfaceSidebar
    // RoundedImage rounds a cover by drawing a ring over its corners in the colour behind it (no layers). Beside a page the
    // queue passes that exact colour; over Now Playing nothing solid is behind, so the covers there are square (radius 0).
    readonly property int coverRadius: overNowPlaying ? 0 : 4
    Rectangle { visible: !panel.overNowPlaying; anchors { left: parent.left; top: parent.top; bottom: parent.bottom } width: 1; color: Theme.borderSubtle }
    // swallow clicks so they do not reach the page behind the panel
    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; hoverEnabled: true; onWheel: (w) => w.accepted = true }

    function titleOf(item, absIndex) {
        const s = WorkTitles.shortTitle(item, all);
        return s.length > 0 ? s : (Player.trackNames[absIndex] || "");
    }
    // A row on its own: the track's own title, as the album page shows a track that is not under a work heading.
    function plainTitle(item, absIndex) { return (item && item.title) || Player.trackNames[absIndex] || ""; }
    function plural(n, word) { return n + " " + word + (n === 1 ? "" : "s"); }

    component CapsLabel: Text {
        color: Theme.textSecondary
        font { family: Theme.fontUi; pixelSize: Theme.sizeCaps; weight: Font.DemiBold; letterSpacing: 0.9; capitalization: Font.AllUppercase }
    }
    component SmallButton: Item {
        id: sb
        property string text
        property string icon
        signal clicked()
        width: Math.max(36, row.implicitWidth + 20); height: 36
        Rectangle { anchors.fill: parent; radius: 18; color: sbMouse.containsMouse ? panel.hoverColor : "transparent" }
        Row {
            id: row
            anchors.centerIn: parent
            spacing: 6
            Icon { anchors.verticalCenter: parent.verticalCenter; visible: sb.icon.length > 0; name: sb.icon; size: 16; color: Theme.textSecondary }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                visible: sb.text.length > 0
                text: sb.text
                color: Theme.textSecondary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1; weight: Font.Medium }
            }
        }
        MouseArea { id: sbMouse; anchors { fill: parent; margins: -4 } hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: sb.clicked() }
    }

    // ---- header
    Item {
        id: header
        anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 24; rightMargin: 12; topMargin: 20 }
        height: 56
        Column {
            anchors { left: parent.left; right: closeButton.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
            spacing: 2
            Text {
                text: "Queue"
                color: Theme.textPrimary
                font { family: Theme.fontDisplay; pixelSize: Theme.sizeSection; weight: Font.Bold }
            }
            Text {
                width: parent.width
                visible: text.length > 0
                text: Player.folder.length > 0 ? "Playing from " + Player.folder : ""
                elide: Text.ElideRight
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
            }
        }
        SmallButton { id: closeButton; anchors { right: parent.right; verticalCenter: parent.verticalCenter } icon: "close"; onClicked: panel.closeRequested() }
    }

    // ---- empty
    Text {
        anchors { centerIn: parent }
        visible: !panel.hasNow && list.count === 0
        width: parent.width - 80
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        text: "Nothing queued.\nPlay an album, or use “Add to queue” on any track."
        color: Theme.textTertiary
        font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
    }

    ListView {
        id: list
        objectName: "queueList"
        visible: panel.hasNow || count > 0
        anchors { left: parent.left; right: parent.right; top: header.bottom; bottom: parent.bottom; topMargin: 8 }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        interactive: !dragActive && contentHeight > height
        // Larger while dragging, so the row holding the pointer grab is not destroyed when the list scrolls itself far.
        cacheBuffer: dragActive ? 6000 : 1200
        model: Player.upNext

        // ---- dragging (one track, or a whole work by its heading)
        property bool dragActive: false
        property int dragFrom: -1        // first row being moved (row in this list, not in Player.items)
        property int dragCount: 0
        property string dragLabel: ""
        property real dragPointerY: 0     // the pointer, in the list's own coordinates
        property int dropAt: -1           // the rows land in front of this row (count = at the end); -1 = nowhere / no change
        property real dropLineY: 0        // where the line is drawn, in the list's own coordinates

        function beginDrag(from, count, label, item, mouse) {
            dragFrom = from;
            dragCount = count;
            dragLabel = label;
            dragPointerY = item.mapToItem(list, mouse.x, mouse.y).y;
            dragActive = true;
            updateDrop();
        }
        function moveDrag(item, mouse) {
            if (!dragActive) return;
            dragPointerY = item.mapToItem(list, mouse.x, mouse.y).y;
            updateDrop();
        }
        function endDrag() {
            if (!dragActive) return;
            const at = dropAt;
            dragActive = false;
            dropAt = -1;
            if (at >= 0) Player.moveBlockInQueue(panel.firstUp + dragFrom, dragCount, panel.firstUp + at);
        }
        function cancelDrag() { dragActive = false; dropAt = -1; }
        // The row the pointer is over decides: its upper half (or its work heading) = in front of it, lower half = after it.
        function updateDrop() {
            const y = contentY + dragPointerY;
            let at = -1;
            const i = indexAt(width / 2, y);
            if (i >= 0) {
                const item = itemAtIndex(i);
                at = item && (y - item.y) >= item.headH + panel.rowHeight / 2 ? i + 1 : i;
            } else if (count > 0) {
                const first = itemAtIndex(0);
                at = first && y < first.y ? 0 : count;
            }
            if (at < 0 || (at >= dragFrom && at <= dragFrom + dragCount)) {
                dropAt = -1;  // on itself: nothing would change
                return;
            }
            dropAt = at;
            const target = at < count ? itemAtIndex(at) : itemAtIndex(count - 1);
            if (!target) { dropAt = -1; return; }
            const contentLineY = at < count ? target.y + (target.groupStart && at > 0 ? 6 : 0) : target.y + target.height;
            dropLineY = contentLineY - contentY;
        }

        // The playing track changed (next, a click, a new list): back to the top. A shorter list also pulls the view back
        // inside it, so it is never left showing empty space below the last row.
        readonly property int playingIndex: Player.currentIndex
        onPlayingIndexChanged: { cancelDrag(); positionViewAtBeginning(); }
        // The rows shift under a drag when the queue changes (a track ended, something was added): give up that drag.
        onCountChanged: { cancelDrag(); Qt.callLater(returnToBounds); }
        // Opened (beside a page or over Now Playing): start at the top, where "Now playing" is.
        Connections { target: panel; function onVisibleChanged() { if (panel.visible) list.positionViewAtBeginning(); } }

        // Near the top or bottom edge while dragging: scroll, faster the closer to the edge.
        Timer {
            interval: 16; repeat: true; running: list.dragActive
            onTriggered: {
                const edge = 56;
                let dy = 0;
                if (list.dragPointerY < edge) dy = -Math.ceil((edge - list.dragPointerY) / 5);
                else if (list.dragPointerY > list.height - edge) dy = Math.ceil((list.dragPointerY - (list.height - edge)) / 5);
                if (dy === 0) return;
                const maxY = Math.max(list.originY, list.originY + list.contentHeight - list.height);
                list.contentY = Math.max(list.originY, Math.min(list.contentY + dy, maxY));
                list.updateDrop();
            }
        }

        header: Column {
            width: list.width
            spacing: 0
            // It grows when "Now playing" fills in (or the "last track" note appears): a ListView keeps its old contentY then,
            // which would cut the top off. Those are the moments to be at the top anyway.
            onHeightChanged: if (!list.dragActive) Qt.callLater(list.positionViewAtBeginning)

            // now playing
            Item {
                visible: panel.nowItem !== null
                width: parent.width; height: visible ? 28 + 64 + 8 : 0
                CapsLabel { x: 24; anchors.top: parent.top; anchors.topMargin: 8; text: "Now playing" }
                Item {
                    anchors { left: parent.left; right: parent.right; bottom: parent.bottom; leftMargin: 12; rightMargin: 12 }
                    height: 64
                    Rectangle { anchors.fill: parent; radius: Theme.radiusInput; color: panel.nowColor }
                    Rectangle {
                        id: nowCover
                        x: 12; anchors.verticalCenter: parent.verticalCenter
                        width: 44; height: 44; radius: panel.coverRadius; color: Theme.surfaceCard
                        RoundedImage {
                            anchors.fill: parent; radius: panel.coverRadius
                            backdrop: Qt.tint(Theme.surfaceSidebar, Theme.accentTint)   // the "Now playing" strip
                            visible: (panel.nowItem && panel.nowItem.albumArtHash || "").length > 0
                            source: visible ? "image://art/" + panel.nowItem.albumArtHash + "/256" : ""
                            sourceSize: Qt.size(88, 88)
                        }
                    }
                    Column {
                        anchors { left: nowCover.right; leftMargin: 12; right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
                        spacing: 2
                        Text {
                            width: parent.width
                            text: panel.titleOf(panel.nowItem, Player.currentIndex)
                            elide: Text.ElideRight; maximumLineCount: 1
                            color: panel.overNowPlaying ? Theme.textPrimary : Theme.accent
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.DemiBold }
                        }
                        Text {
                            width: parent.width
                            text: WorkTitles.performer(panel.nowItem)
                            elide: Text.ElideRight; maximumLineCount: 1
                            color: Theme.textSecondary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1 }
                        }
                    }
                }
            }

            // up next header
            Item {
                width: parent.width; height: 48
                CapsLabel {
                    x: 24; anchors.bottom: parent.bottom; anchors.bottomMargin: 8
                    text: "Up next" + (list.count > 0 ? " · " + list.count : "")
                }
                Row {
                    anchors { right: parent.right; rightMargin: 12; bottom: parent.bottom }
                    spacing: 0
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        rightPadding: 8
                        visible: Player.shuffle || Player.repeatMode !== "off"
                        text: (Player.shuffle ? "Shuffle" : "") + (Player.shuffle && Player.repeatMode !== "off" ? " · " : "")
                              + (Player.repeatMode === "all" ? "Repeat all" : Player.repeatMode === "one" ? "Repeat one" : "")
                        color: Theme.accent
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; weight: Font.Medium }
                    }
                    // M9 (SPEC §9, D20): when the queue ends, add a few library tracks that sound like what played.
                    Item {
                        width: autoplayRow.implicitWidth + 20; height: 36
                        Rectangle { anchors.fill: parent; radius: 18; color: autoplayMouse.containsMouse ? panel.hoverColor : "transparent" }
                        Row {
                            id: autoplayRow
                            anchors.centerIn: parent
                            spacing: 6
                            Icon { anchors.verticalCenter: parent.verticalCenter; name: "foryou"; size: 16; color: Player.autoplay ? Theme.accent : Theme.textSecondary }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                text: Player.autoplay ? "Autoplay on" : "Autoplay"
                                color: Player.autoplay ? Theme.accent : Theme.textSecondary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1; weight: Font.Medium }
                            }
                        }
                        MouseArea {
                            id: autoplayMouse
                            anchors { fill: parent; margins: -4 }
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                Player.autoplay = !Player.autoplay;
                                TrackActions.toast(Player.autoplay ? "Autoplay on: similar music from your library when the queue ends" : "Autoplay off");
                            }
                        }
                    }
                    SmallButton { visible: list.count > 0; text: "Clear"; onClicked: Player.clearQueue() }
                }
            }

            Text {
                visible: list.count === 0
                width: parent.width
                leftPadding: 24; rightPadding: 24; topPadding: 4
                wrapMode: Text.WordWrap
                text: Player.repeatMode !== "off" ? "Nothing after this track; it repeats."
                    : Player.autoplay ? "That is the last track. Autoplay adds similar music from your library as it ends."
                    : "That is the last track. Playback stops when it ends."
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1 }
            }
        }

        footer: Item { width: list.width; height: 24 }

        delegate: Item {
            id: d
            required property var track
            required property int index
            required property bool groupStart
            required property bool groupEnd
            required property bool inGroup
            required property int groupSize
            required property var groupMs
            required property int groupPos
            readonly property int absIndex: panel.firstUp + index
            // A work heading above the first movement (with a gap when it is not the first thing in the list), a gap after
            // the last one: the album page's spacing.
            readonly property int headTop: groupStart && index > 0 ? 12 : 0
            readonly property int headH: groupStart ? headTop + 64 : 0
            readonly property bool moving: list.dragActive && index >= list.dragFrom && index < list.dragFrom + list.dragCount
            width: list.width
            height: headH + panel.rowHeight + (groupEnd ? 8 : 0)
            opacity: moving ? 0.35 : 1
            Component.onDestruction: if (moving) list.cancelDrag()

            component Grip: Item {
                id: g
                property int from
                property int count
                property string label
                signal pressedAt(var mouse)
                x: 14; width: 24; height: parent.height
                Icon { anchors.centerIn: parent; name: "grip"; size: 16; strokeWidth: 2.4; color: gm.containsMouse || gm.pressed ? Theme.textSecondary : Theme.heartIdle }
                // preventStealing: the list must not take the drag over and scroll instead
                MouseArea {
                    id: gm
                    anchors { fill: parent; margins: -2 }
                    hoverEnabled: true
                    cursorShape: Qt.SizeVerCursor
                    preventStealing: true
                    onPressed: (m) => list.beginDrag(g.from, g.count, g.label, gm, m)
                    onPositionChanged: (m) => { if (pressed) list.moveDrag(gm, m); }
                    onReleased: list.endDrag()
                    onCanceled: list.cancelDrag()
                }
            }

            // ---- work heading (the album page's)
            Item {
                visible: d.groupStart
                y: d.headTop
                width: parent.width; height: 64
                Grip {
                    from: d.index; count: d.groupSize
                    label: (d.track.workTitle || "") + " · " + panel.plural(d.groupSize, "movement")
                }
                WorkHeader {
                    x: 38; width: parent.width - 38 - 8; height: 64
                    lineColor: panel.overNowPlaying ? "#1AFFFFFF" : "#1E1E23"   // over the blurred cover a dark line reads as black
                    workId: d.track.workId || 0
                    albumId: d.track.albumId || 0
                    title: WorkTitles.stripCatalog(d.track.workTitle || "", d.track.catalog || "")
                    catalog: d.track.catalog || ""
                    // The album page leaves the performer out (the album says it); a queue mixes albums, so it leads here.
                    meta: (WorkTitles.performer(d.track).length > 0 ? WorkTitles.performer(d.track) + " · " : "")
                          + panel.plural(d.groupSize, "movement") + " · " + Format.time(d.groupMs)
                    onPlay: Player.playIndex(d.absIndex)
                }
            }

            // ---- the track
            Item {
                id: rowItem
                y: d.headH
                width: parent.width; height: panel.rowHeight

                Rectangle {
                    anchors { fill: parent; leftMargin: 12; rightMargin: 12 }
                    radius: Theme.radiusInput
                    color: rowMouse.containsMouse ? panel.hoverColor : "transparent"
                }
                MouseArea {
                    id: rowMouse
                    anchors { fill: parent; leftMargin: 12; rightMargin: 12 }
                    hoverEnabled: true
                    onDoubleClicked: Player.playIndex(d.absIndex)
                }
                Grip {
                    id: grip
                    from: d.index; count: 1
                    label: d.inGroup ? numberText.text + " " + titleText.text : titleText.text
                }
                // Movements: the number, as on the album page ("III."); other tracks: the cover. Both play on click.
                Item {
                    id: lead
                    anchors { left: grip.right; leftMargin: 6; verticalCenter: parent.verticalCenter }
                    width: 40; height: 40
                    Text {
                        id: numberText
                        anchors.centerIn: parent
                        visible: d.inGroup && !leadMouse.containsMouse
                        text: d.track.movementNo > 0 ? WorkTitles.roman(d.track.movementNo) + "." : String(d.groupPos)
                        color: Theme.textSecondary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeBody; features: ({ "tnum": 1 }) }
                    }
                    Icon { anchors.centerIn: parent; visible: d.inGroup && leadMouse.containsMouse; name: "play"; size: 16; filled: true; color: Theme.textPrimary }
                    Rectangle {
                        anchors.fill: parent
                        visible: !d.inGroup
                        radius: panel.coverRadius; color: Theme.surfaceCard
                        RoundedImage {
                            anchors.fill: parent; radius: panel.coverRadius
                            backdrop: rowMouse.containsMouse ? Theme.rowHover : Theme.surfaceSidebar   // as the row background below
                            visible: (d.track.albumArtHash || "").length > 0
                            source: visible ? "image://art/" + d.track.albumArtHash + "/256" : ""
                            sourceSize: Qt.size(80, 80)
                        }
                        Rectangle {
                            anchors.fill: parent; radius: panel.coverRadius; color: "#99000000"
                            visible: leadMouse.containsMouse
                            Icon { anchors.centerIn: parent; name: "play"; size: 16; filled: true; color: Theme.textPrimary }
                        }
                    }
                    MouseArea {
                        id: leadMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: Player.playIndex(d.absIndex)
                    }
                }
                Column {
                    anchors { left: lead.right; leftMargin: 12; right: timeText.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
                    spacing: 1
                    Text {
                        id: titleText
                        width: parent.width
                        text: d.inGroup ? ((d.track.movementName || "").length > 0 ? d.track.movementName : (d.track.title || ""))
                                        : panel.plainTitle(d.track, d.absIndex)
                        elide: Text.ElideRight; maximumLineCount: 1
                        color: Theme.textPrimary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium }
                    }
                    Text {
                        width: parent.width
                        text: d.inGroup ? "" : WorkTitles.performer(d.track)   // a movement's performer is on its heading
                        visible: text.length > 0
                        elide: Text.ElideRight; maximumLineCount: 1
                        color: Theme.textSecondary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1 }
                    }
                    // Autoplay's reason ("Autoplay · similar to Halden"), on the first row of what it added (M9).
                    Text {
                        width: parent.width
                        visible: (d.track.autoplayLabel || "").length > 0 && (!d.inGroup || d.groupPos === 1)
                        text: d.track.autoplayLabel || ""
                        elide: Text.ElideRight; maximumLineCount: 1
                        color: Theme.accent
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                    }
                }
                // time, replaced by the remove cross while the row is hovered
                Text {
                    id: timeText
                    anchors { right: parent.right; rightMargin: 56; verticalCenter: parent.verticalCenter }
                    text: d.track.durationMs ? Format.time(d.track.durationMs) : ""
                    color: Theme.textSecondary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody; features: ({ "tnum": 1 }) }
                }
                Item {
                    anchors { right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
                    width: 32; height: 32
                    opacity: rowMouse.containsMouse || removeMouse.containsMouse ? 1 : 0
                    Icon { anchors.centerIn: parent; name: "close"; size: 14; strokeWidth: 2.2; color: removeMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary }
                    MouseArea {
                        id: removeMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: Player.removeFromQueue(d.absIndex)
                    }
                }
            }
        }
    }

    // ---- while dragging: where it will land, and what is being moved (follows the pointer)
    Rectangle {
        visible: list.dragActive && list.dropAt >= 0
        x: 24; width: parent.width - 48; height: 2; radius: 1
        y: list.y + list.dropLineY - 1
        color: Theme.accent
        z: 20
    }
    Rectangle {
        visible: list.dragActive
        x: 24; width: parent.width - 48; height: 40
        y: list.y + list.dragPointerY + 14   // just below the pointer, so the drop line stays visible
        radius: Theme.radiusInput
        color: Theme.surfaceCard
        border { width: 1; color: Theme.borderSubtle }
        opacity: 0.95
        z: 21
        Row {
            anchors { left: parent.left; right: parent.right; leftMargin: 12; rightMargin: 12; verticalCenter: parent.verticalCenter }
            spacing: 10
            Icon { anchors.verticalCenter: parent.verticalCenter; name: list.dragCount > 1 ? "playlist" : "songs"; size: 16; color: Theme.textSecondary }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 26
                text: list.dragLabel
                elide: Text.ElideRight
                color: Theme.textPrimary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.Medium }
            }
        }
    }
    VScrollBar { flickable: list; anchors { right: parent.right; rightMargin: 4; top: list.top; bottom: list.bottom } }
}
