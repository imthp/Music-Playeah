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
// too (a switch in Settings → Last.fm, `Library.includeExternal`). Such rows ({external: true}) show Last.fm's cover and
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
    // Content grows with the window up to `maxContent`; past that it is centred (sideGap on each side).
    readonly property real maxContent: 1800
    readonly property real sideGap: Theme.pagePaddingSides + Math.max(0, (width - 2 * Theme.pagePaddingSides - maxContent - 10) / 2)
    readonly property real contentWidth: Math.min(list.width - 10, maxContent)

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
    // Stats come back from the stats thread (Library.statsReady / hourStatsReady); only the newest request is used, and
    // what is shown stays until the answer comes, so the page never blanks or blocks.
    property int statsRequest: -1
    property int hourRequest: -1
    property int barsRequest: -1
    function loadStats() {
        statsRequest = zoom ? Library.requestRangeStats(zoom.from, zoom.to, zoom.previousFrom)
                            : Library.requestStats(saved.period);
    }
    function loadHour() {
        if (hoursTotal <= 0) { hourRequest = -1; hourDetail = ({}); return; }
        hourRequest = zoom ? Library.requestRangeHourStats(zoom.from, zoom.to, shownFrom, shownTo)
                           : Library.requestHourStats(saved.period, shownFrom, shownTo);
    }
    property bool barsPending: false   // the bars shown are the old range's until the new ones come: not clickable
    function loadBars() { barsPending = true; barsRequest = Library.requestBars(viewFrom, viewTo, barUnit); }
    Connections {
        target: Library
        function onStatsReady(request, result) {
            if (request === page.barsRequest) { page.bars = result.bars || page.bars; page.barsPending = false; return; }
            if (Object.keys(result).length === 0) return;
            if (request !== page.statsRequest) return;
            page.stats = result;
            page.loadHour();
        }
        function onHourStatsReady(request, result) { if (request === page.hourRequest) page.hourDetail = result; }
    }

    // ---- the time range: a named period (tabs, remembered), or a zoom into it (until cleared) -------------------
    // The bars always show the range the stats are for: Week / Month by day, Year by week, All time by month. Clicking
    // a bar zooms into it (a month or a week -> its days, a day -> its hours); dragging across bars zooms into that
    // stretch. The chip ("All time › March 2024 ×") goes back to the tab.
    property var bars: []           // [{label, short, from, to, ms, today}], oldest first
    property var zoom: null         // {from, to, unit, title, compare, previousFrom} or null
    function dayStart(offsetDays) {
        const d = new Date();
        d.setHours(0, 0, 0, 0);
        d.setDate(d.getDate() + offsetDays);
        return Math.round(d.getTime() / 1000);
    }
    readonly property int periodDays: ({ week: 7, month: 30, year: 365 })[saved.period] || 0
    readonly property real viewFrom: zoom ? zoom.from : (periodDays > 0 ? dayStart(1 - periodDays) : 0)
    readonly property real viewTo: zoom ? zoom.to : dayStart(1)
    readonly property string barUnit: zoom ? zoom.unit : ({ week: "day", month: "day", year: "week" })[saved.period] || "month"
    readonly property var unitNames: ({ hour: "hour", day: "day", week: "week", month: "month" })

    function fmt(seconds, format) { return Qt.formatDate(new Date(seconds * 1000), format); }
    // "Mar 3 – 9, 2024", "Mar 30 – Apr 12, 2024", "Dec 28, 2023 – Jan 3, 2024"
    function spanName(from, to) {
        const a = new Date(from * 1000), b = new Date((to - 1) * 1000);
        if (a.getFullYear() !== b.getFullYear()) return fmt(from, "MMM d, yyyy") + " – " + fmt(to - 1, "MMM d, yyyy");
        if (a.getMonth() !== b.getMonth()) return fmt(from, "MMM d") + " – " + fmt(to - 1, "MMM d, yyyy");
        return fmt(from, "MMM d") + " – " + fmt(to - 1, "d, yyyy");
    }
    // Click on bar `first` alone, or a drag from `first` to `last`.
    function zoomInto(first, last) {
        if (barsPending || first < 0 || last >= bars.length) return;
        const a = bars[first], b = bars[last];
        if (first === last) {
            if (barUnit === "hour") {   // the smallest step: pick that hour on the clock instead
                const h = new Date(a.from * 1000).getHours();
                if (!(page.picked && page.selFrom === h && page.selTo === h)) page.select(h, h);
                return;
            }
            if (barUnit === "month") {
                const prev = first > 0 ? bars[first - 1] : null;
                setZoom({ from: a.from, to: a.to, unit: "day", title: fmt(a.from, "MMMM yyyy"),
                          compare: prev ? "vs " + fmt(prev.from, "MMM") : "vs the month before", previousFrom: prev ? prev.from : 0 });
            } else if (barUnit === "week") {
                setZoom({ from: a.from, to: a.to, unit: "day", title: spanName(a.from, a.to), compare: "vs the week before", previousFrom: 0 });
            } else {
                setZoom({ from: a.from, to: a.to, unit: "hour", title: fmt(a.from, "dddd, MMMM d, yyyy"), compare: "vs the day before", previousFrom: 0 });
            }
            return;
        }
        const from = a.from, to = b.to;
        const days = Math.round((to - from) / 86400);
        const unit = days <= 62 ? "day" : days <= 730 ? "week" : "month";
        const title = barUnit === "month" ? (fmt(from, "yyyy") === fmt(to - 1, "yyyy") ? fmt(from, "MMM") + " – " + fmt(to - 1, "MMM yyyy")
                                                                                       : fmt(from, "MMM yyyy") + " – " + fmt(to - 1, "MMM yyyy"))
                                          : spanName(from, to);
        const count = last - first + 1;
        setZoom({ from: from, to: to, unit: unit, title: title, compare: "vs the " + count + " " + unitNames[barUnit] + "s before", previousFrom: 0 });
    }
    function setZoom(z) {
        zoom = z;
        loadBars();
        loadStats();
    }
    function clearZoom() {
        if (!zoom) return;
        zoom = null;
        loadBars();
        loadStats();
    }
    readonly property string periodLabel: ({ week: "Week", month: "Month", year: "Year" })[saved.period] || "All time"
    readonly property string rangeTitle: zoom ? zoom.title
        : ({ week: "Last 7 days", month: "Last 30 days", year: "Last 12 months" })[saved.period] || "All time"
    readonly property string rangeDates: {
        if (!stats.to) return "";
        if (stats.period === "all") return stats.firstPlayAt ? "Since " + fmt(stats.firstPlayAt, "MMMM d, yyyy") : "";
        if (zoom && zoom.unit === "hour") return "";
        return spanName(stats.from, stats.to);
    }
    // What the listening time is compared with.
    readonly property string compareLabel: zoom ? zoom.compare
        : ({ week: "vs the 7 days before", month: "vs the 30 days before", year: "vs the year before" })[saved.period] || ""
    readonly property string barsHint: ({
        month: "Click a month to zoom in · drag across months for a stretch",
        week: "Click a week to zoom in · drag across weeks for a stretch",
        day: "Click a day to zoom in · drag across days for a stretch",
        hour: "Click an hour to see what you played then"
    })[barUnit] || ""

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
        loadBars();
        loadStats();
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
        if (saved.period === key && !zoom) return;
        zoom = null;
        saved.period = key;
        loadBars();
        loadStats();
    }
    property bool shown: false
    function firstShow() {
        reload();
        shown = true;
        Qt.callLater(list.positionViewAtBeginning);
    }
    onVisibleChanged: if (visible && (dirty || !shown)) { if (shown) reloadKeepScroll(); else firstShow(); }
    Component.onCompleted: if (visible) firstShow()
    // A scan or an import can change things many times in a row: reload once things settle.
    function changed() { if (page.visible) reloadTimer.restart(); else page.dirty = true; }
    Timer { id: reloadTimer; interval: 300; onTriggered: page.reloadKeepScroll() }
    Connections { target: Library; function onHistoryChanged() { page.changed(); } }
    Connections { target: Library; function onRevisionChanged() { page.changed(); } }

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

    // The figures under the range title: {value, unit (smaller, after the value), label (StyledText)}.
    readonly property var figures: {
        const t = totals;
        const s = stats.streak || ({});
        const out = [];
        let listened = "listened";
        if (stats.previous && stats.previous.listeningMs > 0 && compareLabel.length > 0) {
            const pct = Math.round(((t.listeningMs || 0) - stats.previous.listeningMs) * 100 / stats.previous.listeningMs);
            listened += " · " + (pct === 0 ? "same " : "<font color='" + (pct > 0 ? Theme.success : Theme.textSecondary) + "'>"
                                 + (pct > 0 ? "+" : "−") + Math.abs(pct) + "%</font> ") + compareLabel;
        }
        out.push({ value: listening(t.listeningMs), unit: "", label: listened });
        out.push({ value: number(t.plays), unit: "", label: "plays" });
        out.push({ value: number(t.artists), unit: "", label: t.newArtists > 0 && stats.period !== "all" ? "artists · " + number(t.newArtists) + " new" : "artists" });
        out.push({ value: number(t.days), unit: " / " + number(spanDays), label: "days with music" });
        out.push({ value: Format.plural(s.days || 0, "day"), unit: "", label: "longest streak" });
        if (hoursTotal > 0) {
            const name = busiestBand.name;
            out.push({ value: name.charAt(0).toUpperCase() + name.slice(1) + "s", unit: "", label: "when you listen most" });
        }
        return out;
    }
    // Monday-first listening per weekday, and how many of each weekday the range holds (for "on average").
    readonly property var weekdays: stats.weekdays || []
    readonly property var weekdayNames: ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"]
    readonly property var weekdayCounts: {
        const out = [0, 0, 0, 0, 0, 0, 0];
        const from = stats.period === "all" ? (stats.firstPlayAt || 0) : (stats.from || 0);
        const to = Math.min(stats.to || 0, Date.now() / 1000);
        if (to <= from) return out;
        const d = new Date(from * 1000); d.setHours(12, 0, 0, 0);
        for (let i = 0; i < 20000 && d.getTime() / 1000 < to; ++i) { out[(d.getDay() + 6) % 7] += 1; d.setDate(d.getDate() + 1); }
        return out;
    }
    readonly property int busiestWeekday: {
        let best = -1;
        const avg = (i) => weekdays[i] / Math.max(1, weekdayCounts[i]);
        for (let i = 0; i < weekdays.length; ++i) if (weekdays[i] > 0 && (best < 0 || avg(i) > avg(best))) best = i;
        return best;
    }

    // History rows with day headings: {kind: "day", label} | {kind: "play", item, index}. "Now playing" is in the header,
    // so a new track does not rebuild the list.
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
        anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: page.sideGap; rightMargin: page.sideGap + 10; topMargin: Theme.pagePaddingTop }
        showBack: false
        onSearchRequested: (text) => page.searchRequested(text)
    }

    ListView {
        id: list
        anchors { left: parent.left; right: parent.right; top: topBar.bottom; bottom: parent.bottom; leftMargin: page.sideGap; rightMargin: page.sideGap }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        bottomMargin: Theme.pagePaddingBottom
        cacheBuffer: 1200
        reuseItems: true
        model: page.rows
        // The header (all the stats) changes height when new stats arrive; the list keeps contentY, so the view would
        // jump. While the header is in view, keep the same distance from its top instead (a change below the view's
        // top then moves nothing in view); while the history is in view (contentY >= 0), its rows stay put on their own.
        property real headerOffset: 0
        property bool keeping: false
        onContentYChanged: if (!keeping) headerOffset = contentY - originY
        onOriginYChanged: {
            if (contentY < 0) {
                keeping = true;
                contentY = originY + headerOffset;
                keeping = false;
            } else {
                headerOffset = contentY - originY;
            }
        }

        header: Column {
            id: head
            width: page.contentWidth
            spacing: 48
            readonly property bool wide: width >= 760
            readonly property real half: wide ? (width - 48) / 2 : width
            // Ranked lists (tracks, works): 1 column narrow, 2 wide, 3 on a big window.
            readonly property int listColumns: width >= 1400 ? 3 : wide ? 2 : 1
            readonly property real listCell: (width - (listColumns - 1) * 48) / listColumns

            // ---- title, named periods (or the zoom), the bars ------------------------------------------------
            Column {
                width: parent.width
                spacing: 18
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
                                readonly property bool on: !page.zoom && saved.period === modelData.key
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
                        // Where the bars are zoomed to, with the way back to the tab: "All time › March 2024 ×".
                        Rectangle {
                            visible: !!page.zoom
                            anchors.verticalCenter: parent.verticalCenter
                            width: chipText.implicitWidth + 14 + 28; height: 30; radius: 15
                            color: Theme.accentTint
                            Text {
                                id: chipText
                                x: 14; anchors.verticalCenter: parent.verticalCenter
                                textFormat: Text.StyledText
                                text: "<font color='" + Qt.darker(Theme.accent, 1.25) + "'>" + page.periodLabel + "  ›</font>  " + page.rangeTitle
                                color: Theme.accent
                                font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1; weight: Font.DemiBold }
                            }
                            Item {
                                anchors { right: parent.right; rightMargin: 2; verticalCenter: parent.verticalCenter }
                                width: 26; height: 26
                                Rectangle { anchors.fill: parent; radius: 13; color: Theme.accent; opacity: chipClose.containsMouse ? 0.2 : 0 }
                                Icon { anchors.centerIn: parent; name: "close"; size: 12; color: Theme.accent }
                                MouseArea { id: chipClose; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: page.clearZoom() }
                            }
                        }
                    }
                }
                Column {
                    width: parent.width
                    spacing: 8
                    visible: page.bars.length > 0
                    Item {
                        width: parent.width; height: barsLabel.height
                        Row {
                            spacing: 10
                            SectionLabel { id: barsLabel; text: "Every " + page.unitNames[page.barUnit] + (page.zoom ? " · " + page.rangeTitle : "") }
                            Text {
                                anchors.baseline: barsLabel.baseline
                                text: page.barsHint
                                color: Theme.textTertiary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                            }
                        }
                        Text {
                            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                            visible: (page.totals.plays || 0) > 0 && !(page.zoom && page.zoom.unit === "hour")
                            text: page.listening((page.totals.listeningMs || 0) / Math.max(1, page.spanDays)) + " a day on average"
                            color: Theme.textTertiary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; features: ({ "tnum": 1 }) }
                        }
                    }
                    BarChart {
                        width: parent.width
                        height: 122
                        opacity: page.barsPending ? 0.6 : 1
                        values: page.bars.map(b => b.ms)
                        labels: page.bars.map(b => b.label)
                        highlight: page.bars.findIndex(b => b.today)
                        selectable: !page.barsPending
                        gap: values.length > 60 ? 2 : values.length > 32 ? 3 : 4
                        tip: (i) => labels[i] + " · " + page.listening(values[i]) + (page.barUnit !== "hour" ? " · click to zoom in" : "")
                        onRangePicked: (first, last) => page.zoomInto(first, last)
                    }
                    Item {
                        width: parent.width; height: 14
                        readonly property var bs: page.bars
                        Text { text: parent.bs.length > 0 ? parent.bs[0].short : ""; color: Theme.textTertiary; font { family: Theme.fontUi; pixelSize: Theme.sizeCaps } }
                        Text { anchors.horizontalCenter: parent.horizontalCenter; text: parent.bs.length > 2 ? parent.bs[Math.floor(parent.bs.length / 2)].short : ""; color: Theme.textTertiary; font { family: Theme.fontUi; pixelSize: Theme.sizeCaps } }
                        Text { anchors.right: parent.right; text: parent.bs.length < 2 ? "" : parent.bs[parent.bs.length - 1].today && page.barUnit === "day" ? "Today" : parent.bs[parent.bs.length - 1].short; color: Theme.textTertiary; font { family: Theme.fontUi; pixelSize: Theme.sizeCaps } }
                    }
                }
            }

            // ---- the range: its name, dates and figures (beside the name when they fit, else under it) ------------
            Item {
                id: rangeHead
                width: parent.width
                readonly property bool hasFigures: (page.totals.plays || 0) > 0
                readonly property bool beside: rangeName.width + 64 + figuresMeasure.implicitWidth <= width
                height: beside ? Math.max(rangeName.height, figures.height) : rangeName.height + (hasFigures || emptyNote.visible ? 16 + Math.max(figures.height, emptyNote.height) : 0)
                Column {
                    id: rangeName
                    spacing: 2
                    Text {
                        text: page.rangeTitle
                        color: Theme.textPrimary
                        font { family: Theme.fontDisplay; pixelSize: 40; weight: Font.Bold; letterSpacing: -1 }
                    }
                    Text {
                        text: page.rangeDates
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
                    }
                }
                // The figures on one line, unseen: how wide they want to be.
                Row {
                    id: figuresMeasure
                    visible: false
                    spacing: 44
                    Repeater { model: page.figures; delegate: Figure {} }
                }
                Flow {
                    id: figures
                    visible: rangeHead.hasFigures
                    x: rangeHead.beside ? rangeName.width + 64 : 0
                    // beside: bottoms lined up with the dates; under: 16 px below the name
                    y: rangeHead.beside ? Math.max(0, rangeName.height - height) : rangeName.height + 16
                    width: rangeHead.width - x
                    spacing: 44
                    Repeater { model: page.figures; delegate: Figure {} }
                }
                Text {
                    id: emptyNote
                    visible: !rangeHead.hasFigures && !!page.stats.to
                    x: rangeHead.beside ? rangeName.width + 64 : 0
                    y: rangeHead.beside ? rangeName.height - height : rangeName.height + 16
                    text: "Nothing played in this time."
                    color: Theme.textTertiary
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                }
            }

            // ---- TOP TRACKS (#1 as a large cover, the next seven beside it) | TOP ARTISTS ----------------------
            Item {
                id: topRow
                width: parent.width
                visible: (page.stats.tracks || []).length > 0 || (page.stats.artists || []).length > 0
                readonly property bool side: width >= 1100      // artists beside the tracks; else under them
                readonly property real tracksWidth: side ? (width - 48) * 2 / 3 : width
                readonly property real artistsWidth: side ? width - tracksWidth - 48 : width
                height: side ? Math.max(tracksCol.height, artistsCol.height) : tracksCol.height + (artistsCol.visible ? 56 + artistsCol.height : 0)

                Column {
                    id: tracksCol
                    width: topRow.tracksWidth
                    spacing: 16
                    visible: (page.stats.tracks || []).length > 0
                    readonly property var tracks: page.stats.tracks || []
                    readonly property real heroSize: Math.round(Math.min(378, Math.max(220, width * 0.42)))
                    readonly property bool besides: width >= 640   // the next seven beside the large cover
                    SectionLabel { text: "Top tracks" }
                    Flow {
                        width: parent.width
                        spacing: 28
                        HeroTrack {
                            width: tracksCol.besides ? tracksCol.heroSize : parent.width
                            height: tracksCol.heroSize
                            track: tracksCol.tracks[0] || ({})
                            current: !track.external && track.id === page.currentTrackId
                            onPlay: { const i = page.playableIndex(tracksCol.tracks, track); if (i >= 0) Player.playTracks(page.playable(tracksCol.tracks), i, "Top tracks"); }
                            onOpenExternal: page.openSong(track)
                        }
                        Column {
                            width: tracksCol.besides ? parent.width - tracksCol.heroSize - 29 : parent.width
                            Repeater {
                                model: tracksCol.tracks.slice(1, 8)
                                delegate: StatsTrackRow {
                                    required property var modelData
                                    required property int index
                                    width: parent.width
                                    height: tracksCol.besides ? Math.max(48, Math.floor(tracksCol.heroSize / 7)) : 56
                                    rank: index + 2
                                    trackId: modelData.id
                                    title: modelData.title
                                    subtitle: modelData.artist || modelData.albumArtist || ""
                                    artHash: modelData.albumArtHash || ""
                                    external: !!modelData.external
                                    imageUrl: modelData.imageUrl || ""
                                    count: page.number(modelData.periodPlays)
                                    current: !modelData.external && modelData.id === page.currentTrackId
                                    onPlay: { const i = page.playableIndex(tracksCol.tracks, modelData); if (i >= 0) Player.playTracks(page.playable(tracksCol.tracks), i, "Top tracks"); }
                                    onOpenExternal: page.openSong(modelData)
                                }
                            }
                        }
                    }
                }

                Column {
                    id: artistsCol
                    x: topRow.side ? topRow.tracksWidth + 48 : 0
                    y: topRow.side ? 0 : tracksCol.height + 56
                    width: topRow.artistsWidth
                    spacing: 16
                    visible: (page.stats.artists || []).length > 0
                    SectionLabel { text: "Top artists" }
                    Row {
                        spacing: 18
                        bottomPadding: 6
                        Rectangle {
                            width: 72; height: 72; radius: 36
                            color: Theme.surfaceCard
                            Text {
                                anchors.centerIn: parent
                                text: Format.initials(page.leadArtist.name || "")
                                color: Theme.textTertiary
                                font { family: Theme.fontDisplay; pixelSize: 24; weight: Font.DemiBold }
                            }
                        }
                        Column {
                            anchors.verticalCenter: parent.verticalCenter
                            width: artistsCol.width - 72 - 18
                            spacing: 4
                            LinkText {
                                maxWidth: parent.width
                                size: 22
                                font.family: Theme.fontDisplay
                                font.weight: Font.Bold
                                text: page.leadArtist.name || ""
                                onClicked: page.openArtist(page.leadArtist)
                            }
                            Text {
                                width: parent.width; elide: Text.ElideRight
                                readonly property var a: page.leadArtist
                                text: Format.plural(a.plays || 0, "play") + " · " + page.listening(a.listeningMs)
                                      + ((page.totals.listeningMs || 0) > 0 ? " · " + page.percent((a.listeningMs || 0) / page.totals.listeningMs) : "")
                                      + (a.external ? " · Not in your library" : "")
                                color: Theme.textTertiary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1; features: ({ "tnum": 1 }) }
                            }
                        }
                    }
                    Column {
                        width: parent.width
                        Repeater {
                            model: (page.stats.artists || []).slice(1, 7)
                            delegate: RankRow {
                                required property var modelData
                                required property int index
                                width: artistsCol.width
                                rank: index + 2
                                name: modelData.name
                                subtitle: modelData.external ? "Not in your library" : ""
                                value: page.number(modelData.plays)
                                onClicked: page.openArtist(modelData)
                            }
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
                    // One row of 6-8 covers about 200 px wide; narrow: two rows of 3.
                    columns: head.wide ? Math.max(6, Math.min(8, Math.round(width / 210))) : 3
                    spacing: 20
                    readonly property real cell: (width - (columns - 1) * spacing) / columns
                    Repeater {
                        model: (page.stats.albums || []).slice(0, head.wide ? albumGrid.columns : 6)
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
                    columns: head.listColumns
                    columnSpacing: 48
                    flow: Grid.TopToBottom
                    rows: Math.ceil((page.stats.works || []).length / columns)
                    Repeater {
                        model: page.stats.works || []
                        delegate: RankRow {
                            required property var modelData
                            required property int index
                            width: head.listCell
                            height: 56
                            rank: index + 1
                            showCover: true
                            artHash: modelData.artHash || ""
                            onCoverClicked: if (modelData.albumId) page.albumClicked({ id: modelData.albumId })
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

            // ---- WHEN YOU LISTEN: the clock | by weekday | what you played then ----------------------------------
            Column {
                width: parent.width
                spacing: 16
                visible: page.hoursTotal > 0
                Item {
                    width: parent.width; height: whenLabel.height
                    SectionLabel { id: whenLabel; text: "When you listen · " + page.rangeTitle }
                    Text {
                        anchors { right: parent.right; baseline: whenLabel.baseline }
                        visible: parent.width >= 700
                        text: page.picked ? "" : "Click an hour, or drag around the clock for a stretch"
                        color: Theme.textTertiary
                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                    }
                }
                Item {
                    id: whenRow
                    width: parent.width
                    readonly property bool wide3: width >= 1000   // clock | weekdays | detail; else stacked
                    readonly property real clockSize: 260
                    // By weekday says little for less than two weeks.
                    readonly property bool showWeek: page.spanDays >= 14 && page.weekdays.length === 7
                    readonly property real weekWidth: 260
                    readonly property real weekSpace: showWeek ? weekWidth + 56 : 0
                    height: wide3 ? Math.max(clockCol.height, showWeek ? weekCol.height : 0, dayDetail.height)
                                  : clockCol.height + 32 + (showWeek ? weekCol.height + 32 : 0) + dayDetail.height
                    Column {
                        id: clockCol
                        width: whenRow.clockSize
                        spacing: 12
                        DayClock { width: whenRow.clockSize; height: whenRow.clockSize }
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
                        id: weekCol
                        visible: whenRow.showWeek
                        x: whenRow.wide3 ? whenRow.clockSize + 56 : 0
                        y: whenRow.wide3 ? 0 : clockCol.height + 32
                        width: whenRow.wide3 ? whenRow.weekWidth : Math.min(parent.width, 360)
                        spacing: 8
                        Text {
                            text: "By weekday"
                            color: Theme.textTertiary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
                        }
                        BarChart {
                            width: parent.width
                            height: 150
                            values: page.weekdays
                            labels: page.weekdayNames
                            highlight: page.busiestWeekday
                            highlightColor: Theme.textSecondary
                            selectable: false
                            gap: 8
                            tip: (i) => labels[i] + "s · " + page.listening(values[i] / Math.max(1, page.weekdayCounts[i])) + " on average"
                        }
                        Item {
                            width: parent.width; height: 14
                            Repeater {
                                model: ["M", "T", "W", "T", "F", "S", "S"]
                                delegate: Text {
                                    required property string modelData
                                    required property int index
                                    readonly property real slot: (weekCol.width + 8) / 7
                                    x: index * slot + (slot - 8) / 2 - implicitWidth / 2
                                    text: modelData
                                    color: Theme.textTertiary
                                    font { family: Theme.fontUi; pixelSize: Theme.sizeCaps }
                                }
                            }
                        }
                        Text {
                            visible: page.busiestWeekday >= 0
                            width: parent.width; wrapMode: Text.WordWrap
                            topPadding: 4
                            text: page.busiestWeekday < 0 ? "" : page.weekdayNames[page.busiestWeekday] + "s are your biggest day: "
                                  + page.listening(page.weekdays[page.busiestWeekday] / Math.max(1, page.weekdayCounts[page.busiestWeekday])) + " on average."
                            color: Theme.textTertiary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
                        }
                    }
                    Column {
                        id: dayDetail
                        x: whenRow.wide3 ? whenRow.clockSize + 56 + whenRow.weekSpace : 0
                        y: whenRow.wide3 ? 0 : clockCol.height + 32 + (whenRow.showWeek ? weekCol.height + 32 : 0)
                        width: whenRow.wide3 ? parent.width - x : parent.width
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

            // ---- History heading, and what is playing now ---------------------------------------------------
            Column {
                width: parent.width
                Text {
                    text: "History"
                    color: Theme.textPrimary
                    font { family: Theme.fontDisplay; pixelSize: Theme.sizeSection; weight: Font.Bold }
                }
                Item {
                    visible: !!page.currentTrackId
                    width: parent.width; height: 40
                    DayHeading { text: "Now playing" }
                }
                HistoryRow {
                    visible: !!page.currentTrackId
                    width: parent.width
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
        }

        delegate: Item {
            id: cell
            required property var modelData
            readonly property string kind: modelData.kind || ""
            width: page.contentWidth
            height: kind === "day" ? 40 : 52
            Loader {
                anchors.fill: parent
                sourceComponent: cell.kind === "day" ? dayC : playC
            }
            Component {
                id: dayC
                Item { DayHeading { text: cell.modelData.label } }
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
    // "TODAY", "NOW PLAYING": sits at the bottom of a 40 px slot.
    component DayHeading: Text {
        anchors { left: parent.left; leftMargin: 8; bottom: parent.bottom; bottomMargin: 8 }
        color: Theme.textSecondary
        font { family: Theme.fontUi; pixelSize: Theme.sizeCaps; weight: Font.DemiBold; capitalization: Font.AllUppercase; letterSpacing: 0.6 }
    }
    // One of the figures under the range's name: a value (with a lighter unit, " / 31") over its label.
    component Figure: Column {
        required property var modelData
        spacing: 2
        Text {
            textFormat: Text.StyledText
            text: modelData.value + (modelData.unit ? "<font color='" + Theme.textTertiary + "'>" + modelData.unit + "</font>" : "")
            color: Theme.textPrimary
            font { family: Theme.fontUi; pixelSize: 22; weight: Font.DemiBold; features: ({ "tnum": 1 }) }
        }
        Text {
            textFormat: Text.StyledText
            text: modelData.label
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta + 1 }
        }
    }
    component SectionLabel: Text {
        color: Theme.textTertiary
        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; weight: Font.DemiBold; capitalization: Font.AllUppercase; letterSpacing: 1.0 }
    }

    // rank · [cover] · name (link) over an optional subtitle (link) · value, with a hairline. Double-click plays (works).
    component RankRow: Item {
        id: rr
        property int rank: 0
        property string name
        property string subtitle
        property string value
        property bool showCover: false   // a 40 px cover after the rank (works: their most heard recording)
        property string artHash
        signal coverClicked()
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
        Item {
            id: rrCover
            visible: rr.showCover
            x: 34; width: 40; height: 40; anchors.verticalCenter: parent.verticalCenter
            Rectangle { anchors.fill: parent; radius: 4; color: Theme.avatarBg }
            RoundedImage {
                anchors.fill: parent
                radius: 4
                backdrop: Theme.bg
                visible: rr.artHash.length > 0
                source: rr.artHash.length > 0 ? "image://art/" + rr.artHash + "/256" : ""
                sourceSize: Qt.size(80, 80)
            }
            MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: rr.coverClicked() }
        }
        Column {
            x: rr.showCover ? 34 + 40 + 12 : 38; width: parent.width - x - rrValue.width - 14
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

    // Bars from the bottom, scaled to the largest value. Hovering a bar shows `tip(i)` above it. With `selectable`, a click
    // or a drag across bars emits rangePicked(first, last) (the bars under the drag light up while dragging).
    // `highlight` (one bar) and `selFrom..selTo` (the range shown: the rest dims; accent when `selAccent`) colour bars;
    // with `peakAccent` the tallest bar is accent. A zero is a thin line on the baseline, so empty days still read as days.
    component BarChart: Item {
        id: chart
        property var values: []
        property var labels: []
        property int highlight: -1
        property color highlightColor: Theme.accent
        property int selFrom: -1
        property int selTo: -1
        property bool selAccent: true
        property bool peakAccent: false
        property bool selectable: true
        property real gap: 4
        property string caption
        property var tip: null
        signal rangePicked(int first, int last)
        property int hovered: -1
        property int dragFrom: -1
        property int dragTo: -1
        readonly property bool dragging: dragFrom >= 0
        readonly property int showFrom: dragging ? Math.min(dragFrom, dragTo) : selFrom
        readonly property int showTo: dragging ? Math.max(dragFrom, dragTo) : selTo
        function indexAt(x) {
            if (values.length === 0) return -1;
            return step > 0 ? Math.max(0, Math.min(values.length - 1, Math.round((x - barWidth / 2) / step))) : 0;
        }
        readonly property real peakValue: Math.max.apply(null, values.concat([0]))
        // Each bar's share of the tallest, from the values alone: delegates made for new values never see the old peak
        // (which drew one huge bar for a moment when the values grew).
        readonly property var shares: { const p = Math.max(1, Math.max.apply(null, values.concat([0]))); return values.map(v => v / p); }
        readonly property int peakIndex: peakValue > 0 ? values.indexOf(peakValue) : -1
        property real maxBar: 64
        readonly property real barWidth: values.length > 0 ? Math.min(maxBar, Math.max(1, (width - (values.length - 1) * gap) / values.length)) : 0
        // From one bar's left edge to the next: the bars always span the whole width (few bars: wider gaps).
        readonly property real step: values.length > 1 ? (width - barWidth) / (values.length - 1) : 0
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
            model: chart.shares
            delegate: Item {
                id: barItem
                required property var modelData
                required property int index
                readonly property bool inSel: chart.showFrom >= 0 && index >= chart.showFrom && index <= chart.showTo
                x: index * chart.step
                y: chart.plotTop
                width: chart.barWidth
                height: chart.plotHeight
                Rectangle {
                    anchors.bottom: parent.bottom
                    width: parent.width
                    height: barItem.modelData > 0 ? Math.max(3, parent.height * Math.min(1, barItem.modelData)) : 2
                    radius: Math.min(3, width / 2)
                    readonly property color base: barItem.modelData <= 0 ? Theme.track
                         : barItem.inSel && (chart.selAccent || chart.dragging) ? Theme.accent
                         : barItem.index === chart.highlight ? chart.highlightColor
                         : chart.peakAccent && barItem.index === chart.peakIndex ? Theme.accent
                         : chart.hovered === barItem.index ? "#6E6E7A" : "#4A4A54"
                    // Outside a picked range: blended toward the card (not opacity: the two overlapping halves would show).
                    color: chart.showFrom >= 0 && !barItem.inSel ? Qt.tint(Theme.surfaceCard, Qt.rgba(base.r, base.g, base.b, 0.4)) : base
                    Behavior on height { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
                    // square bottom corners
                    Rectangle { anchors { left: parent.left; right: parent.right; bottom: parent.bottom } height: Math.min(parent.height, parent.radius); color: parent.color }
                }
            }
        }
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: chart.selectable ? Qt.PointingHandCursor : Qt.ArrowCursor
            preventStealing: true
            onPositionChanged: (m) => {
                chart.hovered = m.y >= chart.plotTop - 8 || chart.dragging ? chart.indexAt(m.x) : -1;
                if (chart.dragging) chart.dragTo = chart.indexAt(m.x);
            }
            onExited: chart.hovered = -1
            onPressed: (m) => {
                if (!chart.selectable) return;
                chart.dragFrom = chart.indexAt(m.x);
                chart.dragTo = chart.dragFrom;
            }
            onReleased: {
                if (chart.dragging) chart.rangePicked(chart.showFrom, chart.showTo);
                chart.dragFrom = -1;
                chart.dragTo = -1;
            }
            onCanceled: { chart.dragFrom = -1; chart.dragTo = -1; }
        }
        // tooltip
        Rectangle {
            id: tipBox
            visible: chart.hovered >= 0 && chart.tip !== null && chart.hovered < chart.values.length
            readonly property real barCenter: chart.hovered * chart.step + chart.barWidth / 2
            readonly property real barTop: chart.plotTop + chart.plotHeight
                                           - (chart.shares[chart.hovered] > 0 ? Math.max(3, chart.plotHeight * Math.min(1, chart.shares[chart.hovered])) : 2)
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

    // The #1 track: its cover, large, with the title and artist · album over a dark fade at the bottom. A click plays it
    // (a song from elsewhere opens on Last.fm); right-click: the track menu.
    component HeroTrack: Item {
        id: hero
        property var track: ({})
        property bool current: false
        readonly property bool external: !!track.external
        signal play()
        signal openExternal()
        readonly property string cover: external ? (track.imageUrl || "").replace("/front-250", "/front-500")
                                      : (track.albumArtHash ? "image://art/" + track.albumArtHash + "/600" : "")
        Rectangle { anchors.fill: parent; radius: 10; color: Theme.surfaceCard }
        Text {
            visible: hero.cover.length === 0
            anchors.centerIn: parent
            text: Format.initials(hero.track.title || "")
            color: Theme.textTertiary
            font { family: Theme.fontDisplay; pixelSize: 56; weight: Font.DemiBold }
        }
        RoundedImage {
            anchors.fill: parent
            radius: 10
            backdrop: Theme.bg
            visible: hero.cover.length > 0
            source: hero.cover
            sourceSize: Qt.size(600, 600)
        }
        // A fade to the page colour under the text, edge to edge.
        Rectangle {
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
            height: parent.height * 0.46
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(Theme.bg.r, Theme.bg.g, Theme.bg.b, 0) }
                GradientStop { position: 1.0; color: Qt.rgba(Theme.bg.r, Theme.bg.g, Theme.bg.b, 0.92) }
            }
        }
        // The corners again, over the fade: the same ring as RoundedImage's (page colour outside a 10 px radius).
        Rectangle {
            anchors { fill: parent; margins: -10 }
            radius: 20
            color: "transparent"
            border { width: 10; color: Theme.bg }
            antialiasing: true
        }
        Rectangle {
            anchors.fill: parent; radius: 10
            color: "transparent"
            border { width: hero.current ? 2 : 0; color: Theme.accent }
        }
        PlayingBars { visible: hero.current; anchors { right: parent.right; top: parent.top; margins: 16 } running: Player.playing; size: 18 }
        Column {
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom; leftMargin: 18; rightMargin: 18; bottomMargin: 16 }
            spacing: 4
            Text {
                width: parent.width; elide: Text.ElideRight
                text: hero.track.title || ""
                color: hero.current ? Theme.accent : Theme.textPrimary
                font { family: Theme.fontDisplay; pixelSize: 26; weight: Font.Bold; letterSpacing: -0.3 }
            }
            Item {
                width: parent.width; height: heroMeta.implicitHeight
                Text {
                    id: heroMeta
                    width: parent.width - heroCount.implicitWidth - 12; elide: Text.ElideRight
                    text: [hero.track.artist || hero.track.albumArtist || "", hero.external ? "Not in your library" : (hero.track.albumTitle || hero.track.album || "")]
                          .filter(x => x.length > 0).join(" · ")
                    color: Theme.textMuted
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1 }
                }
                Text {
                    id: heroCount
                    anchors.right: parent.right
                    text: Format.plural(hero.track.periodPlays || 0, "play")
                    color: Theme.textMuted
                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody - 1; features: ({ "tnum": 1 }) }
                }
            }
        }
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onClicked: (m) => {
                if (m.button === Qt.RightButton) { if (!hero.external) TrackActions.trackMenu(hero.track.id, hero.track.title); }
                else if (hero.external) hero.openExternal();
                else if (hero.current) Player.playPause();
                else hero.play();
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
