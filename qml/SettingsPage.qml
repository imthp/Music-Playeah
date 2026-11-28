import QtQuick
import MusicPlayeah

// Settings (M10, SPEC §10, D98): tabs. M11 added Playback (output device, exclusive mode, DoP, ReplayGain; D106–D110). Appearance (accent colour, match album art, progress bar style, fonts),
// System (media keys and the Windows overlay, tray, Discord status) and Library & services (the earlier page: music
// folders, metadata, Last.fm, artist info; LibraryTest.qml). Each tab is loaded only while shown.
Item {
    id: page
    property string tab: "appearance"
    signal reviewComposersRequested()

    readonly property int contentWidth: Math.min(720, width - 2 * Theme.pagePaddingSides)

    // ---------------------------------------------------------------- small pieces

    component Section: Column {
        property string title
        width: page.contentWidth
        spacing: 10
        Text {
            text: parent.title
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeCaps; weight: Font.DemiBold; letterSpacing: 0.8; capitalization: Font.AllUppercase }
        }
    }

    component Caption: Text {
        width: page.contentWidth
        wrapMode: Text.Wrap
        color: Theme.textTertiary
        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
    }

    component Pill: Rectangle {
        id: pill
        property string text
        signal clicked()
        implicitWidth: pillLabel.implicitWidth + 32
        height: Theme.hitTarget
        radius: height / 2
        opacity: enabled ? 1.0 : 0.4
        color: pillMouse.containsMouse ? Theme.rowHover : "transparent"
        border { color: Theme.borderButton; width: 1 }
        Text {
            id: pillLabel
            anchors.centerIn: parent
            text: pill.text
            color: Theme.textPrimary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody; weight: Font.DemiBold }
        }
        MouseArea { id: pillMouse; anchors.fill: parent; enabled: pill.enabled; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: pill.clicked() }
    }

    // A one-line field (hex colour, Discord application ID). `committed(text)` on Enter or when focus leaves.
    component Field: Rectangle {
        id: field
        property string text
        property string placeholder
        property bool monospace: false
        signal committed(string text)
        width: 240; height: Theme.hitTarget
        radius: Theme.radiusInput
        color: Theme.surfaceCard
        border { width: 1; color: input.activeFocus ? Theme.textTertiary : Theme.borderButton }
        TextInput {
            id: input
            anchors { fill: parent; leftMargin: 14; rightMargin: 14 }
            verticalAlignment: TextInput.AlignVCenter
            color: Theme.textPrimary
            selectByMouse: true
            clip: true
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody; features: ({ "tnum": 1 }) }
            text: field.text
            onAccepted: { field.committed(text); focus = false; }
            onActiveFocusChanged: if (!activeFocus && text !== field.text) field.committed(text)
        }
        Text {
            anchors { fill: parent; leftMargin: 14 }
            verticalAlignment: Text.AlignVCenter
            visible: input.text.length === 0
            text: field.placeholder
            color: Theme.textTertiary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
        }
    }

    // A thin horizontal slider over a gradient (custom colour: hue, saturation, lightness). `value` 0..1.
    component GradientSlider: Item {
        id: gs
        property real value: 0
        property var stops: []          // [{pos, color}]
        signal moved(real v)
        width: page.contentWidth; height: 28
        Canvas {
            id: barCanvas
            anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter }
            height: 10
            onPaint: {
                const ctx = getContext("2d");
                ctx.reset();
                const g = ctx.createLinearGradient(0, 0, width, 0);
                for (const st of gs.stops) g.addColorStop(st.pos, String(st.color));
                ctx.fillStyle = g;
                ctx.beginPath();
                ctx.roundedRect(0, 0, width, height, height / 2, height / 2);
                ctx.fill();
            }
            onWidthChanged: requestPaint()
        }
        onStopsChanged: barCanvas.requestPaint()
        Rectangle {
            width: 16; height: 16; radius: 8
            anchors.verticalCenter: parent.verticalCenter
            x: gs.value * (gs.width - width)
            color: Theme.knob
            border { width: 2; color: Theme.bg }
        }
        MouseArea {
            anchors { fill: parent; topMargin: -8; bottomMargin: -8 }
            cursorShape: Qt.PointingHandCursor
            function at(x) { return Math.max(0, Math.min(1, x / width)); }
            onPressed: (m) => gs.moved(at(m.x))
            onPositionChanged: (m) => { if (pressed) gs.moved(at(m.x)); }
        }
    }

    // ---------------------------------------------------------------- header

    Text {
        id: heading
        anchors { left: parent.left; top: parent.top; leftMargin: Theme.pagePaddingSides; topMargin: Theme.pagePaddingTop }
        text: "Settings"
        color: Theme.textPrimary
        font { family: Theme.fontDisplay; pixelSize: Theme.sizeTitle; weight: Font.Bold; letterSpacing: -0.4 }
    }
    SegmentedControl {
        id: tabs
        anchors { left: heading.left; top: heading.bottom; topMargin: 16 }
        model: [{ key: "appearance", label: "Appearance" }, { key: "playback", label: "Playback" }, { key: "system", label: "System" }, { key: "library", label: "Library & services" }]
        current: page.tab
        onSelected: (key) => page.tab = key
    }

    Loader {
        id: body
        anchors { left: parent.left; right: parent.right; top: tabs.bottom; bottom: parent.bottom; topMargin: 20 }
        sourceComponent: page.tab === "appearance" ? appearanceTab : page.tab === "playback" ? playbackTab
                       : page.tab === "system" ? systemTab : libraryTab
    }

    FontPickerDialog {
        id: fontPicker
        parent: page
        anchors.fill: parent
        onPicked: (family) => { if (role === "display") Appearance.fontDisplay = family; else Appearance.fontUi = family; }
    }

    // ---------------------------------------------------------------- Appearance

    Component {
        id: appearanceTab
        Item {
            Flickable {
                id: flick
                anchors.fill: parent
                contentHeight: col.height + Theme.pagePaddingBottom
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                Column {
                    id: col
                    x: Theme.pagePaddingSides
                    spacing: 36

                    // ---- accent
                    Section {
                        id: accentSection
                        title: "Accent colour"
                        property bool customOpen: false
                        // The custom picker's position (HSL); set from the current choice when it opens.
                        property real hue: 0
                        property real sat: 0.7
                        property real light: 0.6
                        function openCustom() {
                            const h = Appearance.hslOf(Appearance.accentChoice);
                            if (h.h !== undefined) { hue = h.h; sat = h.s; light = h.l; }
                            customOpen = true;
                        }
                        function applyHsl() { Appearance.accentChoice = Appearance.colorFromHsl(hue, sat, light); }
                        readonly property bool isPreset: Appearance.presets.some((p) => p.color === Appearance.accentChoice)

                        Flow {
                            width: page.contentWidth
                            spacing: 10
                            Repeater {
                                model: Appearance.presets
                                delegate: Item {
                                    id: sw
                                    required property var modelData
                                    readonly property bool on: Appearance.accentChoice === modelData.color
                                    width: Theme.hitTarget; height: Theme.hitTarget
                                    Rectangle {
                                        anchors.centerIn: parent
                                        width: 36; height: 36; radius: 18
                                        color: "transparent"
                                        border { width: 2; color: sw.on ? Theme.textPrimary : "transparent" }
                                        Rectangle { anchors.centerIn: parent; width: 28; height: 28; radius: 14; color: sw.modelData.color }
                                    }
                                    MouseArea {
                                        id: swMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: { Appearance.accentChoice = sw.modelData.color; accentSection.customOpen = false; }
                                    }
                                    ToolTipText { visible: swMouse.containsMouse; text: sw.modelData.name }
                                }
                            }
                            // Custom: a rainbow ring; selected when the choice is not a preset.
                            Item {
                                width: Theme.hitTarget; height: Theme.hitTarget
                                Rectangle {
                                    anchors.centerIn: parent
                                    width: 36; height: 36; radius: 18
                                    color: "transparent"
                                    border { width: 2; color: !accentSection.isPreset || accentSection.customOpen ? Theme.textPrimary : "transparent" }
                                    Rectangle {
                                        anchors.centerIn: parent
                                        width: 28; height: 28; radius: 14
                                        color: accentSection.isPreset ? Theme.surfaceCard : Appearance.accentChoice
                                        border { width: 1; color: Theme.borderButton }
                                        Text {
                                            anchors.centerIn: parent
                                            visible: accentSection.isPreset
                                            text: "+"
                                            color: Theme.textSecondary
                                            font { family: Theme.fontUi; pixelSize: 16; weight: Font.DemiBold }
                                        }
                                    }
                                }
                                MouseArea {
                                    id: customMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: accentSection.customOpen ? accentSection.customOpen = false : accentSection.openCustom()
                                }
                                ToolTipText { visible: customMouse.containsMouse; text: "Custom colour" }
                            }
                        }

                        // Custom picker: hue, saturation, lightness and a hex field.
                        Column {
                            visible: accentSection.customOpen
                            width: page.contentWidth
                            spacing: 10
                            GradientSlider {
                                value: accentSection.hue / 360
                                stops: [0, 1, 2, 3, 4, 5, 6].map((i) => ({ pos: i / 6, color: Qt.hsla(i / 6 % 1, 0.8, 0.6, 1) }))
                                onMoved: (v) => { accentSection.hue = v * 360; accentSection.applyHsl(); }
                            }
                            GradientSlider {
                                value: accentSection.sat
                                stops: [{ pos: 0, color: Qt.hsla(accentSection.hue / 360, 0, accentSection.light, 1) },
                                        { pos: 1, color: Qt.hsla(accentSection.hue / 360, 1, accentSection.light, 1) }]
                                onMoved: (v) => { accentSection.sat = v; accentSection.applyHsl(); }
                            }
                            GradientSlider {
                                value: accentSection.light
                                stops: [{ pos: 0, color: "#000000" },
                                        { pos: 0.5, color: Qt.hsla(accentSection.hue / 360, accentSection.sat, 0.5, 1) },
                                        { pos: 1, color: "#FFFFFF" }]
                                onMoved: (v) => { accentSection.light = v; accentSection.applyHsl(); }
                            }
                            Row {
                                spacing: 12
                                Field {
                                    width: 140
                                    text: Appearance.accentChoice
                                    placeholder: "#RRGGBB"
                                    onCommitted: (t) => {
                                        Appearance.accentChoice = t;
                                        const h = Appearance.hslOf(Appearance.accentChoice);
                                        if (h.h !== undefined) { accentSection.hue = h.h; accentSection.sat = h.s; accentSection.light = h.l; }
                                    }
                                }
                                Text {
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: page.contentWidth - 160
                                    wrapMode: Text.Wrap
                                    readonly property string usable: Appearance.usableColor(Appearance.accentChoice)
                                    text: usable !== "" && usable !== Appearance.accentChoice
                                          ? "Too dark to read on the dark background: used as " + usable + "."
                                          : "Reads well on the dark background."
                                    color: Theme.textTertiary
                                    font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                                }
                            }
                        }

                        ToggleRow {
                            width: page.contentWidth
                            text: "Match album art"
                            caption: Appearance.matchArt && Appearance.accentFromArt
                                     ? "Now taken from the playing cover. Grey or black-and-white covers keep the colour above."
                                     : "The accent follows the cover of the playing track. Grey or black-and-white covers keep the colour above."
                            checked: Appearance.matchArt
                            onToggled: (on) => Appearance.matchArt = on
                        }

                        // Live preview of the accent in use.
                        Row {
                            spacing: 14
                            Rectangle {
                                width: 44; height: 44; radius: 22
                                color: Theme.accent
                                Icon { anchors.centerIn: parent; name: "play"; size: 20; color: Theme.textOnAccent }
                            }
                            Column {
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 6
                                Rectangle {
                                    width: 220; height: 4; radius: 2; color: Theme.track
                                    Rectangle { width: parent.width * 0.4; height: parent.height; radius: 2; color: Theme.accent }
                                }
                                Text {
                                    text: "Now playing · " + Theme.accent.toString().toUpperCase()
                                    color: Theme.accent
                                    font { family: Theme.fontUi; pixelSize: Theme.sizeMeta; weight: Font.DemiBold }
                                }
                            }
                        }
                    }

                    // ---- progress bar
                    Section {
                        title: "Progress bar"
                        SegmentedControl {
                            model: [{ key: "bar", label: "Plain bar" }, { key: "waveform", label: "Waveform" }]
                            current: Appearance.progressStyle
                            onSelected: (key) => Appearance.progressStyle = key
                        }
                        Caption {
                            text: Appearance.progressStyle === "waveform"
                                  ? "In the player bar and Now Playing. A track's waveform is made the first time it plays (about a second, in the background) and kept; until then the plain bar shows."
                                  : "A thin line in the player bar and Now Playing."
                        }
                        Item {
                            width: page.contentWidth; height: 32
                            visible: Appearance.progressStyle === "waveform"
                            WaveformBars {
                                anchors.fill: parent
                                levels: Waveforms.ready ? Waveforms.levels : page.sampleLevels
                                progress: 0.35
                            }
                        }
                        Pill {
                            visible: Appearance.progressStyle === "waveform"
                            text: "Forget saved waveforms"
                            onClicked: Waveforms.forgetAll()
                        }
                    }

                    // ---- fonts
                    Section {
                        title: "Fonts"
                        Repeater {
                            model: [{ role: "display", label: "Display", sample: "Goldberg Variations", size: 26, weight: Font.Bold },
                                    { role: "ui", label: "Interface", sample: "Track 12 · 4:31 · FLAC 24/96", size: 15, weight: Font.Normal }]
                            delegate: Rectangle {
                                id: fontRow
                                required property var modelData
                                readonly property string family: modelData.role === "display" ? Appearance.fontDisplay : Appearance.fontUi
                                width: page.contentWidth
                                height: 76
                                radius: Theme.radiusCard
                                color: fontMouse.containsMouse ? Theme.rowHover : Theme.surfaceCard
                                Column {
                                    anchors { left: parent.left; leftMargin: 18; right: change.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
                                    spacing: 4
                                    Text {
                                        width: parent.width
                                        text: fontRow.modelData.label + " · " + fontRow.family
                                        elide: Text.ElideRight
                                        color: Theme.textTertiary
                                        font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                                    }
                                    Text {
                                        width: parent.width
                                        text: fontRow.modelData.sample
                                        elide: Text.ElideRight
                                        color: Theme.textPrimary
                                        font { family: fontRow.family; pixelSize: fontRow.modelData.size; weight: fontRow.modelData.weight; features: ({ "tnum": 1 }) }
                                    }
                                }
                                Text {
                                    id: change
                                    anchors { right: parent.right; rightMargin: 18; verticalCenter: parent.verticalCenter }
                                    text: "Change…"
                                    color: Theme.textSecondary
                                    font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                                }
                                MouseArea {
                                    id: fontMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: fontPicker.openFor(fontRow.modelData.role, fontRow.family)
                                }
                            }
                        }
                        Pill {
                            visible: Appearance.fontDisplay !== Appearance.bundledFont || Appearance.fontUi !== Appearance.bundledFont
                            text: "Back to Inter"
                            onClicked: Appearance.resetFonts()
                        }
                        Caption { text: "Any font installed in Windows can be used. Numbers keep even widths in every font." }
                    }
                }
            }
            SmoothScroll { anchors.fill: flick; flickable: flick }
            VScrollBar { flickable: flick; anchors { right: parent.right; rightMargin: 6; top: flick.top; bottom: flick.bottom } }
        }
    }

    // A made-up waveform for the preview while no track has one yet.
    readonly property var sampleLevels: {
        const out = [];
        for (let i = 0; i < 160; ++i) out.push(0.25 + 0.55 * Math.abs(Math.sin(i * 0.21) * Math.cos(i * 0.047)) + 0.2 * ((i * 37) % 11) / 11);
        return out;
    }


    // ---------------------------------------------------------------- Playback (M11)

    // A dB slider: -12..+12 in half-dB steps, the value written next to it.
    component DbSlider: Row {
        id: dbs
        property real value: 0
        property string label
        signal edited(real db)
        spacing: 14
        Text {
            width: 150
            anchors.verticalCenter: parent.verticalCenter
            text: dbs.label
            color: Theme.textPrimary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
        }
        LineSlider {
            width: Math.min(320, page.contentWidth - 240)
            anchors.verticalCenter: parent.verticalCenter
            value: (dbs.value + 12) / 24
            onMoved: (v) => dbs.edited(Math.round((v * 24 - 12) * 2) / 2)
            onReleased: (v) => dbs.edited(Math.round((v * 24 - 12) * 2) / 2)
        }
        Text {
            width: 70
            anchors.verticalCenter: parent.verticalCenter
            text: (dbs.value > 0 ? "+" : dbs.value < 0 ? "−" : "") + Math.abs(dbs.value).toFixed(1) + " dB"
            color: Theme.textSecondary
            font { family: Theme.fontUi; pixelSize: Theme.sizeBody; features: ({ "tnum": 1 }) }
        }
    }

    Component {
        id: playbackTab
        Item {
            Component.onCompleted: Player.refreshDevices()
            Flickable {
                id: pflick
                anchors.fill: parent
                contentHeight: pcol.height + Theme.pagePaddingBottom
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                Column {
                    id: pcol
                    x: Theme.pagePaddingSides
                    spacing: 36

                    Section {
                        title: "Output device"
                        Text {
                            width: page.contentWidth
                            wrapMode: Text.Wrap
                            text: Player.deviceText
                            color: Theme.textSecondary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                        }
                        Column {
                            width: page.contentWidth
                            spacing: 2
                            Repeater {
                                // "" = follow whatever Windows uses as the default device.
                                model: [{ id: "", name: "System default", isDefault: false }].concat(Player.outputDevices)
                                delegate: Rectangle {
                                    id: devRow
                                    required property var modelData
                                    readonly property bool on: Player.outputDevice === modelData.id
                                    width: page.contentWidth; height: Theme.hitTarget
                                    radius: 8
                                    color: devMouse.containsMouse ? Theme.rowHover : "transparent"
                                    Rectangle {
                                        id: dot
                                        anchors { left: parent.left; leftMargin: 12; verticalCenter: parent.verticalCenter }
                                        width: 16; height: 16; radius: 8
                                        color: "transparent"
                                        border { width: 2; color: devRow.on ? Theme.accent : Theme.borderButton }
                                        Rectangle { anchors.centerIn: parent; width: 8; height: 8; radius: 4; color: Theme.accent; visible: devRow.on }
                                    }
                                    Text {
                                        anchors { left: dot.right; leftMargin: 14; right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
                                        elide: Text.ElideRight
                                        text: devRow.modelData.name + (devRow.modelData.isDefault ? "  ·  current default" : "")
                                        color: Theme.textPrimary
                                        font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                                    }
                                    MouseArea {
                                        id: devMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: Player.outputDevice = devRow.modelData.id
                                    }
                                }
                            }
                        }
                        Pill { text: "Look for devices again"; onClicked: Player.refreshDevices() }
                    }

                    Section {
                        title: "Bit-perfect output"
                        ToggleRow {
                            width: page.contentWidth
                            enabled: Player.exclusiveAvailable
                            text: "Exclusive mode"
                            caption: Player.exclusiveAvailable
                                     ? "The DAC gets each track at its own sample rate and bit depth, past the Windows mixer. Other programs are silent while music plays; the device is let go when playback stops. A change of sample rate between tracks leaves a short gap. For bit-perfect sound also keep the volume at 100 % (use your amplifier's volume) and ReplayGain off."
                                     : "Not available on this system yet."
                            checked: Player.exclusive
                            onToggled: (on) => Player.exclusive = on
                        }
                        ToggleRow {
                            width: page.contentWidth
                            enabled: Player.exclusive
                            text: "Send DSD to the DAC as DoP"
                            caption: "Only for DACs that play DSD over PCM (DoP); others turn it into loud noise, so try it at low volume first. Off: DSD is converted to PCM. Volume and ReplayGain do not apply to DoP."
                            checked: Player.dop
                            onToggled: (on) => Player.dop = on
                        }
                        Caption {
                            visible: Player.outputNote.length > 0
                            text: Player.outputNote
                            color: Theme.accent
                        }
                        Caption {
                            visible: Player.signalPath.length > 0
                            text: Player.bitPerfect ? "Now playing: bit-perfect."
                                                    : "Now playing: " + (Player.signalPath.find((l) => l.label === "Result") || { value: "" }).value
                        }
                    }

                    Section {
                        title: "ReplayGain"
                        SegmentedControl {
                            model: [{ key: "off", label: "Off" }, { key: "track", label: "Track" }, { key: "album", label: "Album" }, { key: "auto", label: "Auto" }]
                            current: Player.replayGain
                            onSelected: (key) => Player.replayGain = key
                        }
                        Caption {
                            text: ({
                                off: "Files play at their own loudness.",
                                track: "Every track is brought to the same loudness.",
                                album: "Albums are brought to the same loudness; the steps between an album's tracks stay as they were mastered.",
                                auto: "Album gain while a list plays in its order, track gain while shuffle is on."
                            })[Player.replayGain] + " Uses the REPLAYGAIN_* tags in the files (R128 tags for Opus); nothing is scanned or written."
                        }
                        Column {
                            spacing: 4
                            visible: Player.replayGain !== "off"
                            DbSlider { label: "Pre-amp"; value: Player.preampDb; onEdited: (db) => Player.preampDb = db }
                            DbSlider { label: "Files without tags"; value: Player.untaggedDb; onEdited: (db) => Player.untaggedDb = db }
                        }
                        ToggleRow {
                            width: page.contentWidth
                            visible: Player.replayGain !== "off"
                            text: "Prevent clipping"
                            caption: "Lowers the gain so the file's peak stays under full scale. Without a peak tag, a track is never raised above its own level."
                            checked: Player.preventClipping
                            onToggled: (on) => Player.preventClipping = on
                        }
                    }
                }
            }
            SmoothScroll { anchors.fill: pflick; flickable: pflick }
            VScrollBar { flickable: pflick; anchors { right: parent.right; rightMargin: 6; top: pflick.top; bottom: pflick.bottom } }
        }
    }

    // ---------------------------------------------------------------- System

    Component {
        id: systemTab
        Item {
            Flickable {
                id: sflick
                anchors.fill: parent
                contentHeight: scol.height + Theme.pagePaddingBottom
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                Column {
                    id: scol
                    x: Theme.pagePaddingSides
                    spacing: 36

                    Section {
                        title: "Media keys and the Windows media overlay"
                        Text {
                            width: page.contentWidth
                            wrapMode: Text.Wrap
                            text: System.mediaSessionAvailable
                                  ? "On. Play / pause, next and previous keys work from any app; the Windows overlay and lock screen show the track and its cover. Tools that read the Windows media session (such as Music Presence for Discord) see this app as \"Music-Playeah\"."
                                  : "Not available on this system."
                            color: Theme.textPrimary
                            font { family: Theme.fontUi; pixelSize: Theme.sizeBody }
                        }
                    }

                    Section {
                        title: "Tray"
                        ToggleRow {
                            width: page.contentWidth
                            enabled: System.trayAvailable
                            text: "Show an icon in the notification area"
                            caption: System.trayAvailable ? "Click it to bring the window back; right-click for play / pause, next, previous and quit."
                                                          : "This system has no notification area."
                            checked: System.trayIcon
                            onToggled: (on) => System.trayIcon = on
                        }
                        ToggleRow {
                            width: page.contentWidth
                            enabled: System.trayAvailable && System.trayIcon
                            text: "Keep playing in the tray when the window is closed"
                            caption: "Quit from the tray icon's menu."
                            checked: System.closeToTray
                            onToggled: (on) => System.closeToTray = on
                        }
                    }

                    Section {
                        title: "Discord"
                        ToggleRow {
                            width: page.contentWidth
                            text: "Show what I'm listening to on Discord"
                            caption: "\"Listening to\" with the title, artist and time; cleared when paused. Off by default. Nothing is uploaded: the picture is the album's Cover Art Archive image when the album was matched on MusicBrainz, otherwise your Discord application's own icon."
                            checked: System.discordEnabled
                            onToggled: (on) => System.discordEnabled = on
                        }
                        Row {
                            spacing: 12
                            visible: System.discordEnabled
                            Field {
                                width: 260
                                text: System.discordAppId
                                placeholder: "Discord application ID"
                                onCommitted: (t) => System.discordAppId = t
                            }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                width: page.contentWidth - 272
                                wrapMode: Text.Wrap
                                text: ({
                                    off: "",
                                    needsId: "Needs your application ID (17 to 20 digits).",
                                    connecting: "Looking for Discord…",
                                    connected: "Connected" + (System.discordUser ? " as " + System.discordUser : "") + ".",
                                    notRunning: "Discord is not running. Trying again every 30 seconds.",
                                    rejected: "Discord did not accept this application ID.",
                                    musicPresence: "Music Presence is running and already shows your music: this status stays off to avoid two."
                                })[System.discordState] || ""
                                color: System.discordState === "connected" ? Theme.success
                                     : System.discordState === "rejected" ? Theme.accent : Theme.textSecondary
                                font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
                            }
                        }
                        Caption {
                            visible: System.discordEnabled
                            text: "Discord shows the name of the application as the activity. Create one at discord.com/developers → Applications → New Application (name it \"Music-Playeah\" or anything you like), copy its Application ID here, and optionally upload an image named app_icon under Rich Presence → Art Assets. Untested against a real Discord."
                        }
                    }
                }
            }
            SmoothScroll { anchors.fill: sflick; flickable: sflick }
            VScrollBar { flickable: sflick; anchors { right: parent.right; rightMargin: 6; top: sflick.top; bottom: sflick.bottom } }
        }
    }

    // ---------------------------------------------------------------- Library & services (the M3a–M9 page)

    Component {
        id: libraryTab
        LibraryTest {
            anchors { fill: parent; leftMargin: Theme.pagePaddingSides - 24; rightMargin: 24; bottomMargin: 12 }
            onReviewComposersRequested: page.reviewComposersRequested()
        }
    }

    component ToolTipText: Rectangle {
        property alias text: tipLabel.text
        z: 10
        anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.top; bottomMargin: 2 }
        width: tipLabel.implicitWidth + 16; height: 26; radius: 6
        color: Theme.surfaceCard
        border { width: 1; color: Theme.chipBorder }
        Text {
            id: tipLabel
            anchors.centerIn: parent
            color: Theme.textPrimary
            font { family: Theme.fontUi; pixelSize: Theme.sizeMeta }
        }
    }
}
