import QtQuick
import QtCore
import MusicPlayeah
import "Format.js" as Format

// History & Stats (milestone 6; D63-D66, layout D68 = design canvas "A2 · Listening story, clean").
// Quiet and boxless: sections are separated by space and rows by hairlines; the accent marks only today's bar, the hours
// picked on the clock and the genre bar. One virtualized ListView; its header holds the stats for the chosen period:
//   title + period (text tabs) · a sentence ("In the last 30 days you listened for 38 h 12 m, 12% more than the 30 days
//   before. Mostly in the evening, mostly Halden.") · four numbers
//   TOP TRACKS (8, two columns) · TOP ARTIST (feature) | the next six · TOP ALBUMS (6 covers) · TOP WORKS (only when any)
//   EVERY DAY (listening per day / week / month) · YOUR DAY IN MUSIC (24-hour clock: click an hour or drag around it;
//   what you played then beside it) · GENRES (one bar + legend)
// Below, the history: every play, newest first, by day, 100 at a time. The period applies to the stats only.
// Listening outside this app (M8b, D69): scrobbles read back from Last.fm that match nothing in the library count here
// too (one switch under the sentence, `Library.includeExternal`). Such rows ({external: true}) show Last.fm's cover and
// "Not in your library", cannot be played, and open the artist / album / song on Last.fm when clicked.
Item {
    id: page
    signal albumClicked(var album)
    signal artistClicked(string name)
    signal composerClicked(string name)
    signal workClicked(var workId)
    signal searchRequested(string text)

    Settings { id: saved; category: "stats"; property string period: "month" }

    property var stats: ({})
    property var plays: []          // history rows loaded so far, newest first
    property bool more: false       // the last page was full: there may be older plays
    property bool dirty: true
    readonly property int pageSize: 100
    readonly property var currentTrackId: Player.current.id || 0
    readonly property real contentWidth: Math.min(list.width - 10, 1100)

    // The clock's pick: local hours, both inclusive, may wrap past midnight (22..1). -1 = none: the busiest part of the day
    // is shown instead (autoFrom..autoTo).
    property int selFrom: -1
    property int selTo: -1
    readonly property bool picked: selFrom >= 0
    readonly property int shownFrom: picked ? selFrom : busiestBand.from
    readonly property int shownTo: picked ? selTo : busiestBand.to
    property var hourDetail: ({})
    function select(from, to) {
        if (selFrom === from && selTo === to) { selFrom = -1; selTo = -1; }
        else { selFrom = from; selTo = to; }
        loadHour();
    }
    function loadHour() { hourDetail = hoursTotal > 0 ? Library.hourStats(saved.period, shownFrom, shownTo) : ({}); }

    readonly property var periods: [
        { key: "week", label: "Week" }, { key: "month", label: "Month" },
        { key: "year", label: "Year" }, { key: "all", label: "All time" }
    ]
    readonly property var totals: stats.totals || ({})
    readonly property var leadArtist: (stats.artists || [])[0] || ({})
    // Days in the period (all time: since the first play).
    readonly property int spanDays: stats.days > 0 ? stats.days
                                  : (stats.firstPlayAt ? Math.max(1, Math.ceil((Date.now() / 1000 - stats.firstPlayAt) / 86400)) : 0)

    function reload() {
        dirty = false;
        stats = Library.stats(saved.period);
        loadHour();
        const keep = Math.max(pageSize, plays.length);
        plays = Library.recentPlays(keep, 0, 0);
        more = plays.length === keep;
    }
    function reloadKeepScroll() {
        const y = list.contentY;
        reload();
        list.contentY = y;
        list.returnToBounds();
    }
    function loadMore() {
        if (plays.length === 0) return;
        const last = plays[plays.length - 1];
        const next = Library.recentPlays(pageSize, last.startedAt, last.playId);
        more = next.length === pageSize;
        plays = plays.concat(next);
    }
    function setPeriod(key) {
        if (saved.period === key) return;
        saved.period = key;
        stats = Library.stats(key);
        loadHour();
    }
    property bool shown: false
    function firstShow() {
        reload();
        shown = true;
        Qt.callLater(list.positionViewAtBeginning);
    }
    onVisibleChanged: if (visible && (dirty || !shown)) { if (shown) reloadKeepScroll(); else firstShow(); }
    Component.onCompleted: if (visible) firstShow()
    Connections { target: Library; function onHistoryChanged() { if (page.visible) page.reloadKeepScroll(); else page.dirty = true; } }
    Connections { target: Library; function onRevisionChanged() { if (page.visible) page.reloadKeepScroll(); else page.dirty = true; } }

    // ---- formatting -------------------------------------------------------------------------------------------
    readonly property string timeFormat: Qt.locale().timeFormat(Locale.ShortFormat).replace(/[.:]ss/, "")
    function number(n) { return Number(n || 0).toLocaleString(Qt.locale(), "f", 0); }
    function listening(ms) {  // 2 h 5 m · 42 m
        const minutes = Math.round((ms || 0) / 60000);
        const h = Math.floor(minutes / 60), m = minutes % 60;
        return h > 0 ? number(h) + " h " + m + " m" : m + " m";
    }
    function shortListening(ms) {  // 3.2 h · 42 m
        const minutes = Math.round((ms || 0) / 60000);
        return minutes >= 60 ? (Math.round(minutes / 6) / 10) + " h" : minutes + " m";
    }
    function percent(share) {
        const pct = share * 100;
        return pct > 0 && pct < 1 ? "<1%" : Math.round(pct) + "%";
    }
    function hourName(h) {
        const hh = ((h % 24) + 24) % 24;
        return (hh % 12 === 0 ? 12 : hh % 12) + (hh < 12 ? " AM" : " PM");
    }
    function hourRange(h) {  // 20 -> "8–9 PM", 11 -> "11 AM–12 PM"
        const a = hourName(h), b = hourName(h + 1);
        return a.slice(-2) === b.slice(-2) ? a.slice(0, -3) + "–" + b : a + "–" + b;
    }
    function rangeName(from, to) { return from === to ? hourRange(from) : hourName(from) + " – " + hourName(to + 1); }
    function inRange(h, from, to) { return from <= to ? h >= from && h <= to : h >= from || h <= to; }

    readonly property var hours: stats.hours || []
    readonly property real hoursTotal: hours.reduce((a, b) => a + b, 0)
    readonly property var bands: [
        { name: "night", from: 0, to: 5 }, { name: "morning", from: 6, to: 11 },
        { name: "afternoon", from: 12, to: 17 }, { name: "evening", from: 18, to: 23 }
    ]
    function rangeMs(from, to) {
        let ms = 0;
        for (let h = 0; h < 24; ++h) if (inRange(h, from, to)) ms += hours[h] || 0;
        return ms;
    }
    readonly property var busiestBand: {
        let best = bands[3];
        for (const b of bands) if (rangeMs(b.from, b.to) > rangeMs(best.from, best.to)) best = b;
        return best;
    }
    function busiestHourIn(from, to) {
        let best = -1;
        for (let h = 0; h < 24; ++h) if (inRange(h, from, to) && (best < 0 || (hours[h] || 0) > (hours[best] || 0))) best = h;
        return best;
    }

    // The sentence at the top.
    readonly property string summary: {
        const t = totals;
        const span = ({ week: "In the last 7 days", month: "In the last 30 days", year: "In the last year" })[stats.period]
                     || (stats.firstPlayAt ? "Since " + Qt.formatDate(new Date(stats.firstPlayAt * 1000), "MMMM yyyy") : "So far");
        if (!t.plays) return span + " nothing was played.";
        // StyledText: <font color> and <b> work, <span style> does not.
        const strong = (s) => "<b><font color='" + Theme.textPrimary + "'>" + s + "</font></b>";
        let out = span + " you listened for " + strong(listening(t.listeningMs));
        if (stats.previous && stats.previous.listeningMs > 0) {
            const pct = Math.round((t.listeningMs - stats.previous.listeningMs) * 100 / stats.previous.listeningMs);
            const before = ({ week: "the 7 days before", month: "the 30 days before", year: "the year before" })[stats.period];
            out += pct === 0 ? ", the same as " + before
                 : ", <font color='" + (pct > 0 ? Theme.success : Theme.textSecondary) + "'>" + Math.abs(pct) + "% " + (pct > 0 ? "more" : "less") + "</font> than " + before;
        }
        out += ".";
        const artists = stats.artists || [];
        if (hoursTotal > 0) {
            out += " Mostly in the " + busiestBand.name;
            out += artists.length > 0 ? ", mostly <a href='artist'><b>" + artists[0].name.replace(/&/g, "&amp;").replace(/</g, "&lt;") + "</b></a>." : ".";
        }
        return out;
    }
    readonly property var figures: {
        const t = totals;
        const s = stats.streak || ({});
        const span = spanDays;
        return [
            { value: number(t.plays), label: "plays" },
            { value: number(t.artists), label: t.newArtists > 0 && stats.period !== "all" ? "artists, " + number(t.newArtists) + " new" : "artists" },
            { value: number(t.days) + " of " + number(span), label: "days with music" },
            { value: Format.plural(s.days || 0, "day"), label: "longest streak" }
        ];
    }

    // History rows with day headings: {kind: "day", label} | {kind: "play", item, index} | {kind: "now"}
    function dayLabel(unixSeconds) {
        const d = new Date(unixSeconds * 1000);
        const a = new Date(); a.setHours(0, 0, 0, 0);
        const b = new Date(d.getTime()); b.setHours(0, 0, 0, 0);
        const days = Math.round((a.getTime() - b.getTime()) / 86400000);
        if (days === 0) return "Today";
        if (days === 1) return "Yesterday";
        return Qt.formatDate(d, d.getFullYear() === a.getFullYear() ? "dddd, MMMM d" : "dddd, MMMM d, yyyy");
    }
    readonly property var rows: {
        const out = [];
        if (currentTrackId) {
            out.push({ kind: "day", label: "Now playing" });
            out.push({ kind: "now" });
        }
        let last = "";
        for (let i = 0; i < plays.length; ++i) {
            const label = dayLabel(plays[i].startedAt);
            if (label !== last) { out.push({ kind: "day", label: label }); last = label; }
            out.push({ kind: "play", item: plays[i], index: i });
        }
        return out;
    }

    // Artists, albums and songs you only hear elsewhere have no page here: they open on Last.fm.
    function lastfmUrl(parts) { return "https://www.last.fm/music/" + parts.map(encodeURIComponent).join("/"); }
    function openArtist(a) {
        if (a.external) Qt.openUrlExternally(lastfmUrl([a.name]));
        else page.artistClicked(a.name);
    }
    function openAlbum(a) {
        if (a.external) { if (a.title) Qt.openUrlExternally(lastfmUrl([a.artist, a.title])); }
        else page.albumClicked({ id: a.id });
    }
    function openSong(t) { Qt.openUrlExternally(lastfmUrl([t.artist, "_", t.title])); }
    // The playable ones among ranked tracks, and where `t` is among them (-1 for a song from elsewhere).
    function playable(list) { return (list || []).filter(t => !t.external); }
    function playableIndex(list, t) { return t.external ? -1 : playable(list).findIndex(x => x.id === t.id); }

    function playTrack(trackId) {
        const t = Library.tracksByIds([trackId]);
        if (t.length > 0) Player.playTracks(t, 0, "History");
    }

    // ---- layout -----------------------------------------------------------------------------------------------
    TopBar {
        id: topBar
        anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: Theme.pagePaddingSides; rightMargin: Theme.pagePaddingSides; topMargin: Theme.pagePaddingTop }
        showBack: false
        onSearchRequested: (text) => page.searchRequested(text)
    }

    ListView {
        id: list
        anchors { left: parent.left; right: parent.right; top: topBar.bottom; bottom: parent.bottom; leftMargin: Theme.pagePaddingSides; rightMargin: Theme.pagePaddingSides }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        bottomMargin: Theme.pagePaddingBottom
        cacheBuffer: 1200
        reuseItems: true
        model: page.rows

        header: Column {
            id: head
            width: page.contentWidth
            spacing: 64
            readonly property bool wide: width >= 760
            readonly property real half: wide ? (width - 48) / 2 : width
            // A ListView keeps contentY when its header changes height; while the header is in view, keep the same part in view.
            property real lastHeight: 0
            onHeightChanged: {
                const d = height - lastHeight;
                lastHeight = height;
                if (list.contentY < list.originY + height) list.contentY -= d;
            }

            // ---- title, period, sentence, figures ------------------------------------------------------------
            Column {
                width: parent.width
                spacing: 20
                topPadding: 4
                Item {
                    width: parent.width
                    height: 44
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: "History & Stats"
                        color: Theme.textPrimary
                        font { family: Theme.fontDisplay; pixelSize: Theme.sizeTitle; weight: Font.Bold; letterSpacing: -0.5 }
                    }
                    Row {
                        anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                        spacing: 22
                        Repeater {
                            model: page.periods
                            delegate: Item {
                                id: tab
                                required property var modelData
                                readonly property bool on: saved.period === modelData.key
                                width: tabText.implicitWidth; height: Theme.hitTarget
                                Text {
                                    id: tabText
                                    anchors.centerIn: parent
                                    text: tab.modelData.label
                                    color: tab.on ? Theme.textPrimary : (tabMouse.containsMouse ? Theme.textNav : Theme.textTertiary)
                                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: tab.on ? Font.DemiBold : Font.Normal }
                                }
                                Rectangle { visible: tab.on; anchors.bottom: parent.bottom; width: parent.width; height: 2; color: Theme.textPrimary }
                                MouseArea { id: tabMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: page.setPeriod(tab.modelData.key) }
                            }
                        }
                    }
                }
                Text {
                    width: Math.min(parent.width, 720)
                    wrapMode: Text.WordWrap
                    textFormat: Text.StyledText
                    text: page.summary
                    linkColor: Theme.textPrimary
                    color: Theme.textTertiary
                    lineHeight: 1.4
                    font { family: Theme.fontUi; pixelSize: 20 }
                    onLinkActivated: page.openArtist(page.stats.artists[0])
                    MouseArea { anchors.fill: parent; acceptedButtons: Qt.NoButton; cursorShape: parent.hoveredLink ? Qt.PointingHandCursor : Qt.ArrowCursor }
                }
                // Listening outside this app: shown once any was read from Last.fm.
                Row {
                    visible: Library.externalPlays > 0
                    spacing: 10
                    Rectangle {
                        id: extSwitch
                        width: 34; height: 20; radius: 10
                        anchors.verticalCenter: parent.verticalCenter
                        color: Library.includeExternal ? Theme.accent : Theme.surfaceCard
                        border { width: 1; color: Library.includeExternal ? Theme.accent : Theme.borderButton }
                        Rectangle {
                            width: 14; height: 14; radius: 7; y: 3
                            x: Library.includeExternal ? parent.width - width - 3 : 3
                            color: Library.includeExternal ? Theme.textOnAccent : Theme.textSecondary
                            Behavior on x { NumberAnimation { duration: 120 } }
                        }
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: "Include listening outside this app · " + page.number(Library.externalPlays) + (Library.externalPlays === 1 ? " play" : " plays") + " from Last.fm"
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
                    }
                    MouseArea {
                        anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                        onClicked: Library.includeExternal = !Library.includeExternal
                    }
                }
                Flow {
                    width: parent.width
                    spacing: 48
                    visible: (page.totals.plays || 0) > 0
                    Repeater {
                        model: page.figures
                        delegate: Column {
                            required property var modelData
                            spacing: 2
                            Text { text: modelData.value; color: Theme.textPrimary; font { family: Theme.fontUi; pixelSize: 18; weight: Font.DemiBold; features: ({ "tnum": 1 }) } }
                            Text { text: modelData.label; color: Theme.textTertiary; font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 } }
                        }
                    }
                }
            }

            // ---- TOP TRACKS ----------------------------------------------------------------------------------
            Column {
                width: parent.width
                spacing: 16
                visible: (page.stats.tracks || []).length > 0
                SectionLabel { text: "Top tracks" }
                Grid {
                    id: trackGrid
                    width: parent.width
                    columns: head.wide ? 2 : 1
                    columnSpacing: 48
                    flow: Grid.TopToBottom
                    rows: Math.ceil((page.stats.tracks || []).length / columns)
                    Repeater {
                        model: page.stats.tracks || []
                        delegate: StatsTrackRow {
                            required property var modelData
                            required property int index
                            width: head.wide ? head.half : head.width
                            rank: index + 1
                            trackId: modelData.id
                            title: modelData.title
                            subtitle: modelData.artist || modelData.albumArtist || ""
                            artHash: modelData.albumArtHash || ""
                            external: !!modelData.external
                            imageUrl: modelData.imageUrl || ""
                            count: page.number(modelData.periodPlays)
                            current: !modelData.external && modelData.id === page.currentTrackId
                            onPlay: { const i = page.playableIndex(page.stats.tracks, modelData); if (i >= 0) Player.playTracks(page.playable(page.stats.tracks), i, "Top tracks"); }
                            onOpenExternal: page.openSong(modelData)
                        }
                    }
                }
            }

            // ---- TOP ARTIST | the next six -------------------------------------------------------------------
            Flow {
                width: parent.width
                spacing: 48
                visible: (page.stats.artists || []).length > 0
                Column {
                    width: head.half
                    spacing: 20
                    SectionLabel { text: "Top artist" }
                    Row {
                        spacing: 22
                        Rectangle {
                            width: 112; height: 112; radius: 56
                            color: Theme.surfaceCard
                            Text {
                                anchors.centerIn: parent
                                text: Format.initials(page.leadArtist.name || "")
                                color: Theme.textTertiary
                                font { family: Theme.fontDisplay; pixelSize: 36; weight: Font.DemiBold }
                            }
                        }
                        Column {
                            anchors.verticalCenter: parent.verticalCenter
                            width: head.half - 112 - 22
                            spacing: 6
                            LinkText {
                                maxWidth: parent.width
                                size: 30
                                font.family: Theme.fontDisplay
                                font.weight: Font.Bold
                                text: page.leadArtist.name || ""
                                onClicked: page.openArtist(page.leadArtist)
                            }
                            Text {
                                width: parent.width; elide: Text.ElideRight
                                readonly property var a: page.leadArtist
                                text: Format.plural(a.plays || 0, "play") + " · " + page.listening(a.listeningMs)
                                      + ((page.totals.listeningMs || 0) > 0 ? " · " + page.percent((a.listeningMs || 0) / page.totals.listeningMs) + " of your listening" : "")
                                      + (a.external ? " · Not in your library" : "")
                                color: Theme.textTertiary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1; features: ({ "tnum": 1 }) }
                            }
                        }
                    }
                }
                Column {
                    width: head.half
                    Repeater {
                        model: (page.stats.artists || []).slice(1, 7)
                        delegate: RankRow {
                            required property var modelData
                            required property int index
                            width: head.half
                            rank: index + 2
                            name: modelData.name
                            subtitle: modelData.external ? "Not in your library" : ""
                            value: page.number(modelData.plays)
                            onClicked: page.openArtist(modelData)
                        }
                    }
                }
            }

            // ---- TOP ALBUMS ----------------------------------------------------------------------------------
            Column {
                width: parent.width
                spacing: 16
                visible: (page.stats.albums || []).length > 0
                SectionLabel { text: "Top albums" }
                Grid {
                    id: albumGrid
                    width: parent.width
                    columns: head.wide ? 6 : 3
                    spacing: 20
                    readonly property real cell: (width - (columns - 1) * spacing) / columns
                    Repeater {
                        model: page.stats.albums || []
                        delegate: Column {
                            id: albumCell
                            required property var modelData
                            required property int index
                            width: albumGrid.cell
                            spacing: 8
                            Item {
                                width: parent.width; height: width
                                Rectangle { anchors.fill: parent; radius: 6; color: Theme.surfaceCard }
                                RoundedImage {
                                    anchors.fill: parent
                                    radius: 6
                                    backdrop: Theme.bg
                                    readonly property string url: albumCell.modelData.external ? (albumCell.modelData.imageUrl || "") : ""
                                    visible: albumCell.modelData.artHash.length > 0 || url.length > 0
                                    source: url.length > 0 ? url : (albumCell.modelData.artHash.length > 0 ? "image://art/" + albumCell.modelData.artHash + "/256" : "")
                                    sourceSize: Qt.size(256, 256)
                                }
                                MouseArea {
                                    anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                                    onClicked: (m) => m.button === Qt.RightButton && !albumCell.modelData.external
                                               ? TrackActions.albumMenu(albumCell.modelData.id, albumCell.modelData.title)
                                               : page.openAlbum(albumCell.modelData)
                                }
                            }
                            Row {
                                width: parent.width
                                spacing: 6
                                Text {
                                    id: albumRank
                                    text: albumCell.index + 1
                                    color: Theme.textTertiary
                                    font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1; features: ({ "tnum": 1 }) }
                                }
                                LinkText {
                                    maxWidth: parent.width - albumRank.width - 6
                                    size: Theme.sizeMeta + 1
                                    text: albumCell.modelData.title
                                    onClicked: page.openAlbum(albumCell.modelData)
                                }
                            }
                            Text {
                                width: parent.width; elide: Text.ElideRight
                                topPadding: -4
                                text: albumCell.modelData.artist + " · " + page.number(albumCell.modelData.plays)
                                color: Theme.textTertiary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; features: ({ "tnum": 1 }) }
                            }
                            Text {
                                visible: !!albumCell.modelData.external
                                width: parent.width; elide: Text.ElideRight
                                topPadding: -6
                                text: "Not in your library"
                                color: Theme.textTertiary
                                opacity: 0.8
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta - 1 }
                            }
                        }
                    }
                }
            }

            // ---- TOP WORKS (only when classical works were played) -------------------------------------------
            Column {
                width: parent.width
                spacing: 16
                visible: (page.stats.works || []).length > 0
                SectionLabel { text: "Top works" }
                Grid {
                    id: worksGrid
                    width: parent.width
                    columns: head.wide ? 2 : 1
                    columnSpacing: 48
                    flow: Grid.TopToBottom
                    rows: Math.ceil((page.stats.works || []).length / columns)
                    Repeater {
                        model: page.stats.works || []
                        delegate: RankRow {
                            required property var modelData
                            required property int index
                            width: head.wide ? head.half : head.width
                            height: 56
                            rank: index + 1
                            name: modelData.title + (modelData.catalog && modelData.title.indexOf(modelData.catalog) < 0 ? ", " + modelData.catalog : "")
                            subtitle: modelData.composer
                            value: Format.plural(modelData.listens, "listen")
                            onClicked: page.workClicked(modelData.id)
                            onSubtitleClicked: page.composerClicked(modelData.composer)
                            onPlay: {
                                const t = Library.tracksOfWorks([modelData.id]);
                                if (t.length > 0) Player.playTracks(t, 0, modelData.title);
                            }
                        }
                    }
                }
            }

            // ---- EVERY DAY -----------------------------------------------------------------------------------
            Column {
                width: parent.width
                spacing: 16
                visible: (page.totals.plays || 0) > 0
                Item {
                    width: parent.width; height: everyLabel.height
                    SectionLabel { id: everyLabel; text: ({ day: "Every day", week: "Every week", month: "Every month" })[page.stats.timelineUnit] || "Every day" }
                    Text {
                        anchors { right: parent.right; baseline: everyLabel.baseline }
                        text: page.listening((page.totals.listeningMs || 0) / Math.max(1, page.spanDays)) + " a day on average"
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; features: ({ "tnum": 1 }) }
                    }
                }
                BarChart {
                    id: timeline
                    width: parent.width
                    height: 96
                    values: (page.stats.timeline || []).map(b => b.ms)
                    labels: (page.stats.timeline || []).map(b => b.label)
                    highlight: (page.stats.timeline || []).findIndex(b => b.today)
                    gap: values.length > 40 ? 2 : 4
                    tip: (i) => labels[i] + " · " + page.listening(values[i])
                }
                Item {
                    width: parent.width; height: 14
                    readonly property var tl: page.stats.timeline || []
                    Text { text: parent.tl.length > 0 ? parent.tl[0].label : ""; color: Theme.textTertiary; font { family: Theme.fontUi; pixelSize: Theme.sizeCaps } }
                    Text { anchors.horizontalCenter: parent.horizontalCenter; text: parent.tl.length > 2 ? parent.tl[Math.floor(parent.tl.length / 2)].label : ""; color: Theme.textTertiary; font { family: Theme.fontUi; pixelSize: Theme.sizeCaps } }
                    Text { anchors.right: parent.right; text: page.stats.timelineUnit === "day" ? "Today" : (parent.tl.length > 0 ? parent.tl[parent.tl.length - 1].label : ""); color: Theme.textTertiary; font { family: Theme.fontUi; pixelSize: Theme.sizeCaps } }
                }
            }

            // ---- YOUR DAY IN MUSIC: clock | what you played then ---------------------------------------------
            Item {
                width: parent.width
                height: head.wide ? Math.max(clockCol.height, dayDetail.height) : clockCol.height + 32 + dayDetail.height
                visible: page.hoursTotal > 0
                Column {
                    id: clockCol
                    width: 300
                    spacing: 16
                    SectionLabel { text: "Your day in music" }
                    DayClock { width: 300; height: 300 }
                    Text {
                        visible: !page.picked
                        width: parent.width; wrapMode: Text.WordWrap
                        text: "Click an hour, or drag around the clock for a longer stretch."
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                    }
                    LinkText {
                        visible: page.picked
                        maxWidth: parent.width
                        size: Theme.sizeMeta
                        font.weight: Font.Normal
                        color: Theme.textSecondary
                        text: "Back to your busiest time of day"
                        onClicked: page.select(page.selFrom, page.selTo)
                    }
                }
                Column {
                    id: dayDetail
                    x: head.wide ? 300 + 64 : 0
                    y: head.wide ? 34 : clockCol.height + 32
                    width: head.wide ? parent.width - x : parent.width
                    spacing: 16
                    readonly property var d: page.hourDetail
                    readonly property var t: d.totals || ({})
                    Column {
                        width: parent.width
                        spacing: 6
                        Text {
                            text: page.rangeName(page.shownFrom, page.shownTo)
                            color: Theme.textPrimary
                            font { family: Theme.fontDisplay; pixelSize: 22; weight: Font.DemiBold; letterSpacing: -0.2 }
                        }
                        Text {
                            width: parent.width; wrapMode: Text.WordWrap
                            readonly property int busiest: page.busiestHourIn(page.shownFrom, page.shownTo)
                            text: !dayDetail.t.plays ? "Nothing played at this time in this period."
                                  : [page.listening(dayDetail.t.listeningMs), Format.plural(dayDetail.t.plays, "play"), "on " + Format.plural(dayDetail.t.days, "day")]
                                    .concat(page.shownFrom !== page.shownTo && busiest >= 0 ? ["busiest " + page.hourRange(busiest)] : []).join(" · ")
                            color: Theme.textTertiary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1; features: ({ "tnum": 1 }) }
                        }
                    }
                    Column {
                        width: parent.width
                        Repeater {
                            model: dayDetail.d.tracks || []
                            delegate: StatsTrackRow {
                                required property var modelData
                                required property int index
                                width: dayDetail.width
                                rank: 0
                                trackId: modelData.id
                                title: modelData.title
                                subtitle: modelData.artist || modelData.albumArtist || ""
                                artHash: modelData.albumArtHash || ""
                                external: !!modelData.external
                                imageUrl: modelData.imageUrl || ""
                                count: page.number(modelData.periodPlays)
                                current: !modelData.external && modelData.id === page.currentTrackId
                                onPlay: { const i = page.playableIndex(dayDetail.d.tracks, modelData); if (i >= 0) Player.playTracks(page.playable(dayDetail.d.tracks), i, page.rangeName(page.shownFrom, page.shownTo)); }
                                onOpenExternal: page.openSong(modelData)
                            }
                        }
                    }
                    Text {
                        visible: (dayDetail.d.genres || []).length > 0
                        width: parent.width; elide: Text.ElideRight
                        text: (dayDetail.d.genres || []).filter(g => !g.untagged).slice(0, 3).map(g => g.name + " " + page.percent(g.share)).join(" · ")
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; features: ({ "tnum": 1 }) }
                    }
                }
            }

            // ---- GENRES --------------------------------------------------------------------------------------
            Column {
                width: parent.width
                spacing: 14
                visible: (page.stats.genres || []).length > 0
                readonly property var shades: [Theme.accent, Qt.tint(Theme.bg, Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.65)),
                                               Qt.tint(Theme.bg, Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.4)),
                                               Theme.textSecondary, Theme.heartIdle, Theme.borderButton, Theme.track, Theme.chipBorder]
                function shade(g, i) { return g.untagged ? Theme.track : shades[Math.min(i, shades.length - 1)]; }
                SectionLabel { text: "Genres" }
                Row {
                    id: genreBar
                    width: parent.width
                    height: 8
                    spacing: 2
                    readonly property var gs: page.stats.genres || []
                    readonly property real totalShare: gs.reduce((a, g) => a + g.share, 0) || 1
                    Repeater {
                        model: genreBar.gs
                        delegate: Rectangle {
                            required property var modelData
                            required property int index
                            width: Math.max(2, (genreBar.width - (genreBar.gs.length - 1) * 2) * modelData.share / genreBar.totalShare)
                            height: 8
                            radius: index === 0 || index === genreBar.gs.length - 1 ? 4 : 0
                            color: genreBar.parent.shade(modelData, index)
                        }
                    }
                }
                Flow {
                    width: parent.width
                    spacing: 24
                    Repeater {
                        model: page.stats.genres || []
                        delegate: Row {
                            required property var modelData
                            required property int index
                            spacing: 8
                            Rectangle { anchors.verticalCenter: parent.verticalCenter; width: 8; height: 8; radius: 4; color: genreBar.parent.shade(modelData, index) }
                            Text {
                                textFormat: Text.StyledText
                                text: modelData.name + "  <font color='" + Theme.textTertiary + "'>" + page.percent(modelData.share) + "</font>"
                                color: modelData.untagged ? Theme.textTertiary : Theme.textMuted
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1; italic: modelData.untagged }
                            }
                        }
                    }
                }
            }

            // ---- History heading -----------------------------------------------------------------------------
            Text {
                text: "History"
                color: Theme.textPrimary
                font { family: Theme.fontDisplay; pixelSize: Theme.sizeSection; weight: Font.Bold }
            }
        }

        delegate: Item {
            id: cell
            required property var modelData
            readonly property string kind: modelData.kind || ""
            width: page.contentWidth
            height: kind === "day" ? 40 : 52
            Loader {
                anchors.fill: parent
                sourceComponent: cell.kind === "day" ? dayC : cell.kind === "now" ? nowC : playC
            }
            Component {
                id: dayC
                Item {
                    Text {
                        anchors { left: parent.left; leftMargin: 8; bottom: parent.bottom; bottomMargin: 8 }
                        text: cell.modelData.label
                        color: Theme.textSecondary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeCaps; weight: Font.DemiBold; capitalization: Font.AllUppercase; letterSpacing: 0.6 }
                    }
                }
            }
            Component {
                id: nowC
                HistoryRow {
                    when: ""
                    trackId: Player.current.id || 0
                    title: Player.current.title || Player.title
                    artist: Player.current.artist || Player.current.albumArtist || ""
                    album: Player.current.albumTitle || ""
                    artHash: Player.current.albumArtHash || ""
                    status: Player.playing ? "Now playing" : "Paused"
                    statusAccent: true
                    current: true
                    removable: false
                    onPlay: Player.playPause()
                    onAlbumClicked: page.albumClicked({ id: Player.current.albumId })
                    onArtistClicked: (name) => page.artistClicked(name)
                }
            }
            Component {
                id: playC
                HistoryRow {
                    readonly property var item: cell.modelData.item
                    when: Qt.formatTime(new Date(item.startedAt * 1000), page.timeFormat)
                    trackId: item.trackId
                    title: item.title
                    artist: item.artist
                    album: item.album
                    artHash: item.artHash
                    missing: item.missing
                    external: !!item.external
                    imageUrl: item.imageUrl || ""
                    status: item.external ? "Not in your library"
                          : item.missing ? "File missing"
                          : item.completed ? Format.time(item.durationMs)
                          : "Played " + Format.time(item.playedMs)
                    current: false
                    onPlay: page.playTrack(item.trackId)
                    onAlbumClicked: page.openAlbum(item.external ? { external: true, artist: item.artist, title: item.album } : { id: item.albumId })
                    onArtistClicked: (name) => page.openArtist(item.external ? { external: true, name: name } : { name: name })
                    onRemoveRequested: {
                        if (Library.removePlay(item.playId)) TrackActions.toast("Removed from history: " + item.title);
                    }
                }
            }
        }

        footer: Item {
            width: page.contentWidth
            height: page.plays.length === 0 && !page.currentTrackId ? 96 : (page.more ? 72 : 24)
            Text {
                visible: page.plays.length === 0 && !page.currentTrackId
                anchors { left: parent.left; top: parent.top; topMargin: 12; leftMargin: 8 }
                width: Math.min(parent.width, 560)
                wrapMode: Text.WordWrap
                text: "Nothing played yet. A track counts once you've heard half of it or 30 seconds, whichever comes first."
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
            }
            PillButton {
                visible: page.more
                anchors { horizontalCenter: parent.horizontalCenter; verticalCenter: parent.verticalCenter }
                text: "Show more"
                onClicked: page.loadMore()
            }
        }
    }
    SmoothScroll { anchors.fill: list; flickable: list }
    VScrollBar { flickable: list; anchors { right: parent.right; rightMargin: 6; top: list.top; bottom: list.bottom } }

    // ---- pieces -----------------------------------------------------------------------------------------------
    component SectionLabel: Text {
        color: Theme.textTertiary
        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; weight: Font.DemiBold; capitalization: Font.AllUppercase; letterSpacing: 1.0 }
    }

    // rank · name (link) over an optional subtitle (link) · value, with a hairline. Double-click plays (works).
    component RankRow: Item {
        id: rr
        property int rank: 0
        property string name
        property string subtitle
        property string value
        signal clicked()
        signal subtitleClicked()
        signal play()
        height: 44
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.LeftButton; onDoubleClicked: rr.play() }
        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.divider }
        Text {
            width: 24; anchors.verticalCenter: parent.verticalCenter
            text: rr.rank
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1; features: ({ "tnum": 1 }) }
        }
        Column {
            x: 38; width: parent.width - x - rrValue.width - 14
            anchors.verticalCenter: parent.verticalCenter
            spacing: 1
            LinkText {
                maxWidth: parent.width
                size: Theme.sizeBody
                font.weight: Font.Medium
                text: rr.name
                onClicked: rr.clicked()
            }
            LinkText {
                visible: rr.subtitle.length > 0
                maxWidth: parent.width
                size: Theme.sizeMeta + 1
                font.weight: Font.Normal
                color: Theme.textTertiary
                text: rr.subtitle
                onClicked: rr.subtitleClicked()
            }
        }
        Text {
            id: rrValue
            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
            text: rr.value
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1; features: ({ "tnum": 1 }) }
        }
    }

    // 24-hour clock: one wedge per hour, its length the listening time then, midnight at the top. The shown range
    // (picked, or the busiest part of the day) is in the accent. Click an hour to pick it; drag around the clock to pick
    // a stretch (the shorter way round from where the drag started; it may cross midnight). Hover shows the hour.
    component DayClock: Item {
        id: clock
        readonly property real cx: width / 2
        readonly property real cy: height / 2
        readonly property real inner: width * 0.225
        readonly property real outer: width * 0.45
        readonly property real peak: Math.max(1, Math.max.apply(null, page.hours.concat([0])))
        property int hovered: -1
        property int dragFrom: -1
        property int dragTo: -1
        // While dragging: the shorter way round from the start hour, clockwise or not.
        readonly property bool clockwise: ((dragTo - dragFrom + 24) % 24) <= 12
        readonly property int showFrom: dragFrom >= 0 ? (clockwise ? dragFrom : dragTo) : page.shownFrom
        readonly property int showTo: dragFrom >= 0 ? (clockwise ? dragTo : dragFrom) : page.shownTo

        function hourAt(x, y) {
            const dx = x - cx, dy = y - cy;
            const r = Math.sqrt(dx * dx + dy * dy);
            if (r < inner * 0.7 || r > outer + 16) return -1;
            let deg = Math.atan2(dy, dx) * 180 / Math.PI + 90;
            if (deg < 0) deg += 360;
            return Math.floor(deg / 15) % 24;
        }

        Canvas {
            id: canvas
            anchors.fill: parent
            antialiasing: true
            onPaint: {
                const ctx = getContext("2d");
                ctx.reset();
                const hours = page.hours;
                for (let h = 0; h < 24; ++h) {
                    const v = hours[h] || 0;
                    const a0 = (h * 15 - 90 + 1) * Math.PI / 180;
                    const a1 = (h * 15 - 90 + 14) * Math.PI / 180;
                    const ro = clock.inner + Math.max(2, (clock.outer - clock.inner) * v / clock.peak);
                    const on = page.inRange(h, clock.showFrom, clock.showTo);
                    ctx.beginPath();
                    ctx.arc(clock.cx, clock.cy, ro, a0, a1, false);
                    ctx.arc(clock.cx, clock.cy, clock.inner, a1, a0, true);
                    ctx.closePath();
                    ctx.fillStyle = on ? Theme.accent : (h === clock.hovered ? Theme.borderButton : Theme.track);
                    ctx.fill();
                }
            }
            Connections {
                target: page
                function onHoursChanged() { canvas.requestPaint(); }
                function onShownFromChanged() { canvas.requestPaint(); }
                function onShownToChanged() { canvas.requestPaint(); }
            }
            Connections {
                target: clock
                function onHoveredChanged() { canvas.requestPaint(); }
                function onShowFromChanged() { canvas.requestPaint(); }
                function onShowToChanged() { canvas.requestPaint(); }
            }
            Connections { target: Theme; function onAccentChanged() { canvas.requestPaint(); } }
        }
        // centre: the share of the shown range, or the hovered hour
        Column {
            anchors.centerIn: parent
            spacing: 2
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: clock.hovered >= 0 ? page.listening(page.hours[clock.hovered])
                      : page.percent(page.hoursTotal > 0 ? page.rangeMs(clock.showFrom, clock.showTo) / page.hoursTotal : 0)
                color: Theme.textPrimary
                font { family: Theme.fontUi; pixelSize: 24; weight: Font.DemiBold; features: ({ "tnum": 1 }) }
            }
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: clock.hovered >= 0 ? page.hourRange(clock.hovered) : page.rangeName(clock.showFrom, clock.showTo)
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
            }
        }
        // hour labels around the outside
        Repeater {
            model: [{ t: "12 AM", x: 0.5, y: 0.0 }, { t: "6 AM", x: 1.0, y: 0.5 }, { t: "12 PM", x: 0.5, y: 1.0 }, { t: "6 PM", x: 0.0, y: 0.5 }]
            delegate: Text {
                required property var modelData
                x: modelData.x * clock.width - (modelData.x === 0.5 ? implicitWidth / 2 : modelData.x === 1 ? implicitWidth : 0)
                y: modelData.y * clock.height - (modelData.y === 0.5 ? implicitHeight / 2 : modelData.y === 1 ? implicitHeight : 0)
                text: modelData.t
                color: Theme.textTertiary
                font { family: Theme.fontUi; pixelSize: Theme.sizeCaps }
            }
        }
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: clock.hovered >= 0 ? Qt.PointingHandCursor : Qt.ArrowCursor
            onPositionChanged: (m) => {
                clock.hovered = clock.hourAt(m.x, m.y);
                if (pressed && clock.dragFrom >= 0 && clock.hovered >= 0) clock.dragTo = clock.hovered;
            }
            onExited: clock.hovered = -1
            onPressed: (m) => {
                const h = clock.hourAt(m.x, m.y);
                clock.dragFrom = h;
                clock.dragTo = h;
            }
            onReleased: {
                if (clock.dragFrom >= 0) page.select(clock.showFrom, clock.showTo);
                clock.dragFrom = -1;
                clock.dragTo = -1;
            }
            onCanceled: { clock.dragFrom = -1; clock.dragTo = -1; }
        }
    }

    // Bars from the bottom, scaled to the largest value. Hovering a bar shows `tip(i)` above it; clicking emits picked(i).
    // `highlight` (one bar, e.g. today) and `selFrom..selTo` (a picked range: the rest dims) colour bars; with
    // `peakAccent` the tallest bar is accent. A zero is a thin line on the baseline, so empty days still read as days.
    component BarChart: Item {
        id: chart
        property var values: []
        property var labels: []
        property int highlight: -1
        property color highlightColor: Theme.accent
        property int selFrom: -1
        property int selTo: -1
        property bool peakAccent: false
        property real gap: 4
        property string caption
        property var tip: null
        signal picked(int index)
        property int hovered: -1
        readonly property real peakValue: Math.max.apply(null, values.concat([0]))
        readonly property int peakIndex: peakValue > 0 ? values.indexOf(peakValue) : -1
        readonly property real barWidth: values.length > 0 ? Math.max(1, (width - (values.length - 1) * gap) / values.length) : 0
        readonly property real plotTop: 26
        readonly property real plotHeight: height - plotTop

        Text {
            visible: chart.caption.length > 0
            text: chart.caption
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeCaps; weight: Font.DemiBold; capitalization: Font.AllUppercase; letterSpacing: 0.6 }
        }
        Text {
            anchors.right: parent.right
            visible: chart.peakValue > 0 && chart.caption.length > 0
            text: "Peak " + page.shortListening(chart.peakValue)
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeCaps; features: ({ "tnum": 1 }) }
        }
        // faint guide at the peak, and the baseline
        Rectangle { y: chart.plotTop; width: parent.width; height: 1; color: Theme.borderSubtle; opacity: 0.6 }
        Rectangle { y: parent.height - 1; width: parent.width; height: 1; color: Theme.borderSubtle }

        Repeater {
            model: chart.values
            delegate: Item {
                id: barItem
                required property var modelData
                required property int index
                readonly property bool inSel: chart.selFrom >= 0 && index >= chart.selFrom && index <= chart.selTo
                x: index * (chart.barWidth + chart.gap)
                y: chart.plotTop
                width: chart.barWidth
                height: chart.plotHeight
                Rectangle {
                    anchors.bottom: parent.bottom
                    width: parent.width
                    height: barItem.modelData > 0 ? Math.max(3, parent.height * barItem.modelData / Math.max(1, chart.peakValue)) : 2
                    radius: Math.min(3, width / 2)
                    readonly property color base: barItem.modelData <= 0 ? Theme.track
                         : barItem.inSel ? Theme.accent
                         : barItem.index === chart.highlight ? chart.highlightColor
                         : chart.peakAccent && barItem.index === chart.peakIndex ? Theme.accent
                         : chart.hovered === barItem.index ? "#6E6E7A" : "#4A4A54"
                    // Outside a picked range: blended toward the card (not opacity: the two overlapping halves would show).
                    color: chart.selFrom >= 0 && !barItem.inSel ? Qt.tint(Theme.surfaceCard, Qt.rgba(base.r, base.g, base.b, 0.4)) : base
                    Behavior on height { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
                    // square bottom corners
                    Rectangle { anchors { left: parent.left; right: parent.right; bottom: parent.bottom } height: Math.min(parent.height, parent.radius); color: parent.color }
                }
                MouseArea {
                    anchors { fill: parent; leftMargin: -chart.gap / 2; rightMargin: -chart.gap / 2 }
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onContainsMouseChanged: chart.hovered = containsMouse ? barItem.index : (chart.hovered === barItem.index ? -1 : chart.hovered)
                    onClicked: chart.picked(barItem.index)
                }
            }
        }
        // tooltip
        Rectangle {
            id: tipBox
            visible: chart.hovered >= 0 && chart.tip !== null && chart.hovered < chart.values.length
            readonly property real barCenter: chart.hovered * (chart.barWidth + chart.gap) + chart.barWidth / 2
            readonly property real barTop: chart.plotTop + chart.plotHeight
                                           - (chart.values[chart.hovered] > 0 ? Math.max(3, chart.plotHeight * chart.values[chart.hovered] / Math.max(1, chart.peakValue)) : 2)
            width: tipText.implicitWidth + 18
            height: 26
            radius: 6
            x: Math.max(0, Math.min(chart.width - width, barCenter - width / 2))
            y: Math.max(0, barTop - height - 6)
            z: 2
            color: "#2A2A31"
            border { width: 1; color: Theme.borderButton }
            Text {
                id: tipText
                anchors.centerIn: parent
                text: tipBox.visible ? chart.tip(chart.hovered) : ""
                color: Theme.textPrimary
                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; weight: Font.Medium; features: ({ "tnum": 1 }) }
            }
        }
    }

    // Top tracks and the clock's tracks: rank (0 = none) · cover · title over artist · plays. Double-click or the cover plays; right-click: the track menu.
    component StatsTrackRow: Item {
        id: tr
        property int rank
        property var trackId
        property string title
        property string subtitle
        property string artHash
        property string count
        property bool current: false
        property bool external: false   // heard elsewhere (M8b): a Last.fm cover, not playable, opens on Last.fm
        property string imageUrl
        signal play()
        signal openExternal()
        height: 56
        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.divider }
        Rectangle { anchors.fill: parent; radius: Theme.radiusInput; color: tr.current ? Theme.accentTint : "transparent" }
        Rectangle { anchors.fill: parent; radius: Theme.radiusInput; color: Theme.track; opacity: trMouse.containsMouse && !tr.current ? 0.5 : 0 }
        MouseArea {
            id: trMouse
            anchors.fill: parent; hoverEnabled: true
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onDoubleClicked: if (!tr.external) tr.play()
            onClicked: (m) => {
                if (tr.external) { if (m.button === Qt.LeftButton) tr.openExternal(); }
                else if (m.button === Qt.RightButton) TrackActions.trackMenu(tr.trackId, tr.title);
            }
        }
        Text {
            visible: tr.rank > 0
            width: 24; x: 4; anchors.verticalCenter: parent.verticalCenter
            text: tr.rank
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody; features: ({ "tnum": 1 }) }
        }
        Item {
            id: trCover
            x: tr.rank > 0 ? 36 : 4; width: 40; height: 40; anchors.verticalCenter: parent.verticalCenter
            Rectangle { anchors.fill: parent; radius: 4; color: Theme.avatarBg }
            Image {
                anchors.fill: parent
                visible: tr.artHash.length > 0 || (tr.external && tr.imageUrl.length > 0)
                source: tr.external ? tr.imageUrl : (tr.artHash.length > 0 ? "image://art/" + tr.artHash + "/256" : "")
                sourceSize: Qt.size(80, 80)
                asynchronous: true
                fillMode: Image.PreserveAspectCrop
            }
            Rectangle {
                anchors.fill: parent; radius: 4; color: "#99000000"
                visible: !tr.external && (coverMouse.containsMouse || tr.current)
                PlayingBars { anchors.centerIn: parent; visible: tr.current && !coverMouse.containsMouse; running: Player.playing; size: 16 }
                Icon {
                    anchors.centerIn: parent
                    visible: coverMouse.containsMouse
                    name: tr.current && Player.playing ? "pause" : "play"
                    size: 16; filled: true; color: Theme.textPrimary
                }
            }
            MouseArea { id: coverMouse; anchors.fill: parent; enabled: !tr.external; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: tr.current ? Player.playPause() : tr.play() }
        }
        Column {
            x: trCover.x + 52; width: parent.width - x - 76
            anchors.verticalCenter: parent.verticalCenter
            spacing: 1
            Text {
                width: parent.width; elide: Text.ElideRight
                text: tr.title
                color: tr.current ? Theme.accent : Theme.textPrimary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: tr.current ? Font.DemiBold : Font.Medium }
            }
            Text {
                width: parent.width; elide: Text.ElideRight
                text: tr.external ? (tr.subtitle.length > 0 ? tr.subtitle + " · " : "") + "Not in your library" : tr.subtitle
                color: Theme.textSecondary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1 }
            }
        }
        Text {
            anchors { right: parent.right; rightMargin: 4; verticalCenter: parent.verticalCenter }
            text: tr.count
            color: Theme.textSecondary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1; features: ({ "tnum": 1 }) }
        }
    }

    // One play in the history: time · cover · title over artist · album · status, with "more" and remove on hover.
    component HistoryRow: Item {
        id: hr
        property string when
        property var trackId
        property string title
        property string artist
        property string album
        property string artHash
        property string status
        property bool statusAccent: false
        property bool missing: false
        property bool current: false
        property bool removable: true
        property bool external: false   // heard elsewhere (M8b): a Last.fm cover, not playable
        property string imageUrl
        readonly property bool playable: !missing && !external
        signal play()
        signal albumClicked()
        signal artistClicked(string name)
        signal removeRequested()
        readonly property real flexible: Math.max(0, width - 76 - 56 - 150 - 80)
        height: 52
        opacity: hr.missing ? 0.55 : 1

        Rectangle { anchors.fill: parent; radius: Theme.radiusInput; color: hr.current ? Theme.accentTint : (hrMouse.containsMouse ? Theme.rowHover : "transparent") }
        MouseArea {
            id: hrMouse
            anchors.fill: parent; hoverEnabled: true
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onDoubleClicked: if (hr.playable) hr.play()
            onClicked: (m) => { if (m.button === Qt.RightButton && hr.playable) TrackActions.trackMenu(hr.trackId, hr.title); }
        }
        Text {
            x: 8; width: 64; anchors.verticalCenter: parent.verticalCenter
            text: hr.when
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; features: ({ "tnum": 1 }) }
        }
        Item {
            x: 76; width: 40; height: 40; anchors.verticalCenter: parent.verticalCenter
            Rectangle { anchors.fill: parent; radius: 4; color: Theme.surfaceCard }
            RoundedImage {
                anchors.fill: parent
                radius: 4
                backdrop: hr.current ? Qt.tint(Theme.bg, Theme.accentTint) : (hrMouse.containsMouse || hrCoverMouse.containsMouse ? Theme.rowHover : Theme.bg)
                visible: hr.artHash.length > 0 || (hr.external && hr.imageUrl.length > 0)
                source: hr.external ? hr.imageUrl : (hr.artHash.length > 0 ? "image://art/" + hr.artHash + "/256" : "")
                sourceSize: Qt.size(80, 80)
            }
            Rectangle {
                anchors.fill: parent; radius: 4; color: "#99000000"
                visible: hr.playable && (hrCoverMouse.containsMouse || hr.current)
                PlayingBars { anchors.centerIn: parent; visible: hr.current && !hrCoverMouse.containsMouse; running: Player.playing; size: 16 }
                Icon {
                    anchors.centerIn: parent
                    visible: hrCoverMouse.containsMouse
                    name: hr.current && Player.playing ? "pause" : "play"
                    size: 16; filled: true; color: Theme.textPrimary
                }
            }
            MouseArea { id: hrCoverMouse; anchors.fill: parent; enabled: hr.playable; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: hr.play() }
        }
        Column {
            x: 132; width: hr.flexible * 0.55
            anchors.verticalCenter: parent.verticalCenter
            spacing: 1
            Text {
                width: parent.width; elide: Text.ElideRight
                text: hr.title
                color: hr.current ? Theme.accent : Theme.textPrimary
                font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: hr.current ? Font.DemiBold : Font.Medium }
            }
            LinkText {
                maxWidth: parent.width
                size: Theme.sizeBody - 1
                font.weight: Font.Normal
                color: Theme.textSecondary
                text: hr.artist
                onClicked: hr.artistClicked(hr.artist)
            }
        }
        LinkText {
            x: 132 + hr.flexible * 0.55 + 12
            anchors.verticalCenter: parent.verticalCenter
            maxWidth: hr.flexible * 0.45 - 12
            size: Theme.sizeBody - 1
            font.weight: Font.Normal
            color: Theme.textSecondary
            text: hr.album
            onClicked: hr.albumClicked()
        }
        // hover tools: more (the track menu), remove from history (a play of a missing file can still be removed)
        Row {
            anchors { right: statusText.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
            visible: hrMouse.containsMouse || moreMouse.containsMouse || removeMouse.containsMouse
            Item {
                visible: hr.playable
                width: 32; height: 32
                Rectangle { anchors.fill: parent; radius: 16; color: moreMouse.containsMouse ? Theme.surfaceCard : "transparent" }
                Icon { anchors.centerIn: parent; name: "more"; size: 16; strokeWidth: 3; color: moreMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary }
                MouseArea { id: moreMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: TrackActions.trackMenu(hr.trackId, hr.title) }
            }
            Item {
                visible: hr.removable
                width: 32; height: 32
                Rectangle { anchors.fill: parent; radius: 16; color: removeMouse.containsMouse ? Theme.surfaceCard : "transparent" }
                Icon { anchors.centerIn: parent; name: "close"; size: 14; color: removeMouse.containsMouse ? Theme.textPrimary : Theme.textSecondary }
                MouseArea { id: removeMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: hr.removeRequested() }
            }
        }
        Text {
            id: statusText
            anchors { right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
            width: 130; horizontalAlignment: Text.AlignRight
            elide: Text.ElideLeft
            text: hr.status
            color: hr.statusAccent ? Theme.accent : Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; weight: hr.statusAccent ? Font.DemiBold : Font.Normal; features: ({ "tnum": 1 }) }
        }
    }
}
