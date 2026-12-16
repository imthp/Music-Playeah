import QtQuick
import QtQuick.Dialogs
import MusicPlayeah

// Milestone 3a test view: add/remove music folders, scan with a progress bar and cancel, and
// show the counts. Enough to check "done when": the library scans, a rescan is fast, a missing
// folder marks tracks missing, and the window never freezes. The real library UI is milestone 4.
Item {
    id: page

    readonly property int pad: 24
    // M7b: Settings also holds the metadata switches until the real settings page (M10).
    signal reviewComposersRequested()
    property int missingComposers: 0
    function countMissing() { missingComposers = Library.albumsWithoutComposer().length; }
    onVisibleChanged: if (visible) countMissing()
    Component.onCompleted: countMissing()
    Connections { target: Library; function onRevisionChanged() { if (page.visible) page.countMissing(); } }

    // ---------------------------------------------------------------- small components

    component Label: Text {
        color: Theme.textPrimary
        font { family: Theme.fontFamily; pixelSize: Theme.sizeBody }
        elide: Text.ElideRight
    }

    component CapsLabel: Text {
        color: Theme.textTertiary
        font { family: Theme.fontFamily; pixelSize: Theme.sizeCaps; weight: Font.DemiBold; letterSpacing: 0.8; capitalization: Font.AllUppercase }
    }

    // A one-line text field with a placeholder (Last.fm key and secret, M8a). `secret`: shown as dots.
    component Field: Rectangle {
        id: field
        property alias text: input.text
        property string placeholder
        property bool secret: false
        property bool hasValue: false     // something is already saved: the placeholder says so
        signal accepted()
        width: 300; height: Theme.hitTarget
        radius: Theme.radiusInput
        color: Theme.surfaceCard
        border { width: 1; color: input.activeFocus ? Theme.textTertiary : Theme.borderButton }
        TextInput {
            id: input
            anchors { fill: parent; leftMargin: 14; rightMargin: 14 }
            verticalAlignment: TextInput.AlignVCenter
            echoMode: field.secret ? TextInput.Password : TextInput.Normal
            color: Theme.textPrimary
            selectByMouse: true
            clip: true
            font { family: Theme.fontFamily; pixelSize: Theme.sizeBody }
            onAccepted: field.accepted()
        }
        Text {
            anchors { fill: parent; leftMargin: 14 }
            verticalAlignment: Text.AlignVCenter
            visible: input.text.length === 0
            text: field.hasValue ? field.placeholder + " saved" : field.placeholder
            color: Theme.textTertiary
            font { family: Theme.fontFamily; pixelSize: Theme.sizeBody }
        }
    }

    component Pill: Rectangle {
        id: pill
        property string text
        property bool primary: false
        signal clicked()

        implicitWidth: pillLabel.implicitWidth + 32
        height: Theme.hitTarget
        radius: height / 2
        opacity: enabled ? 1.0 : 0.4
        color: primary ? Theme.accent : (pillMouse.containsMouse ? Theme.surfaceInput : "transparent")
        border { color: primary ? "transparent" : Theme.borderButton; width: 1 }

        Text {
            id: pillLabel
            anchors.centerIn: parent
            text: pill.text
            color: pill.primary ? Theme.accentText : Theme.textPrimary
            font { family: Theme.fontFamily; pixelSize: Theme.sizeBody; weight: Font.DemiBold }
        }
        MouseArea {
            id: pillMouse
            anchors.fill: parent
            enabled: pill.enabled
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: pill.clicked()
        }
    }

    component Stat: Column {
        property string label
        property int value: 0
        property bool highlight: false
        spacing: 2
        Text {
            text: parent.value.toLocaleString(Qt.locale(), "f", 0)
            color: parent.highlight && parent.value > 0 ? Theme.accent : Theme.textPrimary
            font { family: Theme.fontFamily; pixelSize: Theme.sizeTitle; weight: Font.Bold; features: ({ "tnum": 1 }) }
        }
        CapsLabel { text: parent.label }
    }

    FolderDialog {
        id: folderDialog
        title: "Choose a music folder"
        onAccepted: Library.addFolder(selectedFolder)
    }

    // ---------------------------------------------------------------- content

    // The page grew past the window (Last.fm, loved tracks, artist info...) and ran over the footer: it scrolls now. The
    // problems list below keeps a few rows of its own when there are problems to show.
    Flickable {
        id: scroller
        anchors { left: parent.left; right: parent.right; top: parent.top }
        height: Math.min(contentHeight, Math.max(120, page.height - footer.height - 20 - (Library.problems.length > 0 ? 90 : 0)))
        contentWidth: width
        contentHeight: top.height + 2 * page.pad
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick

    Column {
        id: top
        anchors { left: parent.left; right: parent.right; top: parent.top; margins: page.pad }
        spacing: 20

        Row {
            spacing: 12
            Pill {
                text: "Add music folder…"
                primary: true
                enabled: Library.available && !Library.scanning
                onClicked: folderDialog.open()
            }
            Pill {
                text: "Rescan"
                enabled: Library.available && !Library.scanning && Library.folders.length > 0
                onClicked: Library.scan()
            }
            Pill {
                text: "Cancel"
                visible: Library.scanning
                onClicked: Library.cancelScan()
            }
        }

        Label {
            width: parent.width
            visible: Library.errorText.length > 0
            text: Library.errorText
            color: Theme.accent
            wrapMode: Text.Wrap
            elide: Text.ElideNone
        }

        // Watched folders
        Column {
            width: parent.width
            spacing: 8
            CapsLabel { text: "Watched folders" }
            Label {
                visible: Library.folders.length === 0
                text: "No folders yet. Add the folder (or folders) that hold your music."
                color: Theme.textSecondary
            }
            Repeater {
                model: Library.folders
                delegate: Rectangle {
                    required property string modelData
                    width: parent.width
                    height: Theme.hitTarget
                    radius: Theme.radiusCard
                    color: Theme.surfaceCard
                    Label {
                        anchors { left: parent.left; leftMargin: 16; right: removePill.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
                        text: modelData
                    }
                    Pill {
                        id: removePill
                        anchors { right: parent.right; rightMargin: 4; verticalCenter: parent.verticalCenter }
                        height: Theme.hitTarget - 8
                        text: "Remove"
                        enabled: !Library.scanning
                        onClicked: Library.removeFolder(modelData)
                    }
                }
            }
        }

        // Progress
        Column {
            width: parent.width
            spacing: 8
            visible: Library.scanning

            Rectangle {
                id: bar
                width: parent.width
                height: 6
                radius: 3
                color: Theme.borderButton
                clip: true

                Rectangle {
                    visible: !Library.indeterminate
                    width: bar.width * Library.progress
                    height: bar.height
                    radius: bar.radius
                    color: Theme.accent
                }
                Rectangle {
                    id: chunk
                    visible: Library.indeterminate
                    width: bar.width * 0.25
                    height: bar.height
                    radius: bar.radius
                    color: Theme.accent
                    SequentialAnimation on x {
                        running: Library.indeterminate && Library.scanning
                        loops: Animation.Infinite
                        NumberAnimation { from: -chunk.width; to: bar.width; duration: 1200; easing.type: Easing.InOutQuad }
                    }
                }
            }
            Label {
                width: parent.width
                text: Library.progressText
                color: Theme.textSecondary
                font.pixelSize: Theme.sizeMeta
            }
        }

        // Counts
        Row {
            spacing: 48
            Stat { label: "Tracks"; value: Library.trackCount }
            Stat { label: "Albums"; value: Library.albumCount }
            Stat { label: "Artists"; value: Library.artistCount }
            Stat { label: "Missing"; value: Library.missingCount; highlight: true }
        }

        Label {
            width: parent.width
            visible: Library.summaryText.length > 0
            text: Library.summaryText
            color: Theme.textSecondary
            wrapMode: Text.Wrap
            elide: Text.ElideNone
        }

        // Metadata (M7b): composers to suggest, and the Discogs token.
        Column {
            width: parent.width
            spacing: 10
            CapsLabel { text: "Metadata" }
            Row {
                spacing: 16
                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    text: page.missingComposers === 0 ? "Every album with works has a composer."
                        : page.missingComposers + (page.missingComposers === 1 ? " album has" : " albums have") + " works without a composer tag."
                    color: Theme.textSecondary
                }
                Pill {
                    visible: page.missingComposers > 0
                    text: "Suggest composers…"
                    enabled: !Library.scanning
                    onClicked: page.reviewComposersRequested()
                }
            }
            Row {
                spacing: 12
                Rectangle {
                    width: 340; height: Theme.hitTarget
                    radius: Theme.radiusInput
                    color: Theme.surfaceCard
                    border { width: 1; color: token.activeFocus ? Theme.textTertiary : Theme.borderButton }
                    TextInput {
                        id: token
                        anchors { fill: parent; leftMargin: 14; rightMargin: 14 }
                        verticalAlignment: TextInput.AlignVCenter
                        echoMode: TextInput.Password
                        color: Theme.textPrimary
                        selectByMouse: true
                        clip: true
                        font { family: Theme.fontFamily; pixelSize: Theme.sizeBody }
                        onAccepted: if (text.trim().length > 0) { Library.setDiscogsToken(text); text = ""; }
                    }
                    Label {
                        anchors { fill: parent; leftMargin: 14 }
                        verticalAlignment: Text.AlignVCenter
                        visible: token.text.length === 0
                        text: Library.discogsTokenSet ? "Discogs token saved" : "Discogs personal token (optional)"
                        color: Theme.textTertiary
                    }
                }
                Pill { text: "Save"; enabled: token.text.trim().length > 0; onClicked: { Library.setDiscogsToken(token.text); token.text = ""; } }
                Pill { text: "Remove"; visible: Library.discogsTokenSet; onClicked: Library.setDiscogsToken("") }
            }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: "Discogs is untested: it was built from Discogs' documentation without trying the real service, so it may fail or crash the app. MusicBrainz needs no token."
                color: Theme.textTertiary
                font.pixelSize: Theme.sizeMeta
            }
        }

        // Last.fm (M8a): the user's own API account, login, scrobbling.
        Column {
            width: parent.width
            spacing: 10
            CapsLabel { text: "Last.fm" }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: Lastfm.state === "connected" ? "Logged in as " + Lastfm.userName + (Lastfm.lastScrobble.length > 0 ? " · last scrobble: " + Lastfm.lastScrobble : "")
                    : Lastfm.state === "needsLogin" ? "Last.fm no longer accepts the login. Log in again: the " + Lastfm.queued + " waiting scrobbles are kept."
                    : Lastfm.state === "waiting" ? "A page opened in your browser. Approve the app there, then press \"I approved it\"."
                    : Lastfm.state === "ready" ? "Your API key is saved. Log in to start scrobbling."
                    : "Create a free API account at last.fm/api/account/create (any name), then paste its API key and shared secret here."
                color: Theme.textSecondary
            }
            Row {
                spacing: 12
                visible: !Lastfm.configured || keyField.text.length > 0 || secretField.text.length > 0
                Field { id: keyField; placeholder: "API key"; hasValue: Lastfm.configured; onAccepted: secretField.forceActiveFocus() }
                Field { id: secretField; placeholder: "Shared secret"; secret: true; hasValue: Lastfm.configured; onAccepted: saveKeys.clicked() }
                Pill {
                    id: saveKeys
                    text: "Save"
                    enabled: keyField.text.trim().length > 0 && secretField.text.trim().length > 0
                    onClicked: if (Lastfm.saveCredentials(keyField.text, secretField.text)) { keyField.text = ""; secretField.text = ""; }
                }
            }
            Row {
                spacing: 12
                Pill {
                    visible: Lastfm.state === "ready" || Lastfm.state === "needsLogin" || Lastfm.state === "waiting"
                    primary: Lastfm.state !== "waiting"
                    text: Lastfm.state === "waiting" ? "Open the page again" : "Log in to Last.fm"
                    enabled: !Lastfm.busy
                    onClicked: Lastfm.beginLogin()
                }
                Pill { visible: Lastfm.state === "waiting"; primary: true; text: "I approved it"; enabled: !Lastfm.busy; onClicked: Lastfm.finishLogin() }
                Pill { visible: Lastfm.state === "waiting"; text: "Cancel"; onClicked: Lastfm.cancelLogin() }
                Pill {
                    visible: Lastfm.state === "connected"
                    text: Lastfm.scrobbling ? "Scrobbling: on" : "Scrobbling: off"
                    onClicked: Lastfm.scrobbling = !Lastfm.scrobbling
                }
                Pill { visible: Lastfm.state === "connected" && Lastfm.queued > 0; text: "Send " + Lastfm.queued + " waiting now"; enabled: !Lastfm.busy; onClicked: Lastfm.flushNow() }
                Pill { visible: Lastfm.state === "connected" || Lastfm.state === "needsLogin"; text: "Log out"; onClicked: Lastfm.logout() }
                Pill { visible: Lastfm.configured && Lastfm.state !== "waiting"; text: "Remove key"; onClicked: Lastfm.clearCredentials() }
            }
            Label {
                width: parent.width
                visible: Lastfm.errorText.length > 0
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: Lastfm.errorText
                color: "#E57373"
            }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: "Scrobbles use your corrected tags. Plays made offline wait here and are sent later. Last.fm support is untested against the real service. The key, secret and login are kept in this PC's user settings."
                color: Theme.textTertiary
                font.pixelSize: Theme.sizeMeta
            }

            // Listening history (M8b, D69): read the account's scrobbles back, so listening elsewhere shows in the stats.
            CapsLabel { visible: Lastfm.configured; text: "Listening elsewhere" }
            Label {
                visible: Lastfm.configured
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: Lastfm.importing ? Lastfm.importText
                    : Lastfm.importSummary.length > 0 ? Lastfm.importSummary
                    : "Read your Last.fm history once, and everything you play elsewhere (Tidal, your phone) shows up in History & Stats. Songs you own are matched to your library; the rest is kept as “not in your library”. Nothing is ever written to Last.fm."
                color: Theme.textSecondary
            }
            Row {
                spacing: 12
                visible: Lastfm.configured && !Lastfm.loggedIn && !Lastfm.importing
                Field {
                    id: importUserField
                    placeholder: "Your Last.fm user name"
                    hasValue: Lastfm.importUser.length > 0
                    onAccepted: Lastfm.setImportUser(text)
                    Component.onCompleted: text = Lastfm.importUser
                }
                Pill { text: "Save name"; enabled: importUserField.text.trim().length > 0; onClicked: Lastfm.setImportUser(importUserField.text) }
            }
            Rectangle {
                visible: Lastfm.importing && Lastfm.importProgress >= 0
                width: Math.min(parent.width, 340); height: 6; radius: 3
                color: Theme.surfaceCard
                Rectangle { width: parent.width * Lastfm.importProgress; height: parent.height; radius: 3; color: Theme.accent }
            }
            Row {
                spacing: 12
                visible: Lastfm.configured
                Pill {
                    visible: !Lastfm.importing && !Lastfm.importComplete
                    primary: true
                    text: Lastfm.importSummary.length > 0 ? "Carry on importing" : "Import my Last.fm history"
                    enabled: Lastfm.importUser.length > 0
                    onClicked: Lastfm.importHistory(false)
                }
                Pill { visible: !Lastfm.importing && Lastfm.importComplete; text: "Check for new scrobbles now"; onClicked: Lastfm.pullNow() }
                Pill { visible: !Lastfm.importing && Lastfm.importComplete; text: "Read everything again"; onClicked: Lastfm.importHistory(true) }
                Pill { visible: Lastfm.importing; text: "Cancel"; onClicked: Lastfm.cancelImport() }
                Pill {
                    id: forgetPill
                    property bool sure: false
                    visible: !Lastfm.importing && Lastfm.importSummary.length > 0
                    text: sure ? "Really forget it? Click again" : "Forget imported listening"
                    onClicked: {
                        if (sure) { sure = false; Lastfm.forgetImported(); }
                        else { sure = true; forgetTimer.restart(); }
                    }
                    Timer { id: forgetTimer; interval: 4000; onTriggered: forgetPill.sure = false }
                }
            }
            // Whether History & Stats counts it (moved here from the stats page).
            Item {
                visible: Library.externalPlays > 0
                width: extRow.width; height: Math.max(extRow.height, Theme.hitTarget)
                MouseArea {
                    anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                    onClicked: Library.includeExternal = !Library.includeExternal
                }
                Row {
                    id: extRow
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 10
                    Rectangle {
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
                        text: "Count listening outside this app in History & Stats · " + Number(Library.externalPlays).toLocaleString(Qt.locale(), "f", 0)
                              + (Library.externalPlays === 1 ? " play" : " plays") + " from Last.fm"
                        color: Theme.textSecondary
                        font { family: Theme.fontFamily; pixelSize: Theme.sizeBody - 1 }
                    }
                }
            }
            Label {
                width: parent.width
                visible: Lastfm.importError.length > 0
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: Lastfm.importError
                color: "#E57373"
            }
            Label {
                visible: Lastfm.configured
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: "Needs the API key, not a login, and a public listening history on Last.fm. New scrobbles are fetched every 30 minutes once the history has been read. Your own plays that this app scrobbled are not counted twice. Untested against the real service."
                color: Theme.textTertiary
                font.pixelSize: Theme.sizeMeta
            }

            // Loved tracks (M9, D95): hearts on tracks <-> Last.fm "loved". Off by default.
            CapsLabel { visible: Lastfm.configured; text: "Loved tracks" }
            Label {
                visible: Lastfm.configured
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: Lastfm.syncLoved
                      ? "On: a heart on a track also loves it on Last.fm, and removing the heart un-loves it" + (Lastfm.lovedQueued > 0 ? " (" + Lastfm.lovedQueued + " waiting to be sent)." : ".")
                      : "Off. Turn it on to send your track hearts to Last.fm as loved tracks. Reading your loved tracks (below) works either way and only ever adds hearts."
                color: Theme.textSecondary
            }
            Row {
                spacing: 12
                visible: Lastfm.configured
                Pill {
                    primary: Lastfm.syncLoved
                    text: Lastfm.syncLoved ? "Sync hearts with Last.fm: on" : "Sync hearts with Last.fm: off"
                    onClicked: Lastfm.syncLoved = !Lastfm.syncLoved
                }
                Pill { text: "Read my loved tracks"; enabled: !Lastfm.lovedBusy && Lastfm.importUser.length > 0; onClicked: Lastfm.importLoved() }
                Pill { text: "Send my hearts now"; enabled: Lastfm.loggedIn && !Lastfm.lovedBusy; onClicked: Lastfm.sendLikes() }
            }
            Label {
                width: parent.width
                visible: Lastfm.configured && Lastfm.lovedStatus.length > 0
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: Lastfm.lovedStatus
                color: Theme.textSecondary
            }
            Label {
                visible: Lastfm.configured
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: "Sending needs a login; reading needs only the API key and a user name. Untested against the real service."
                color: Theme.textTertiary
                font.pixelSize: Theme.sizeMeta
            }

            // Artist and composer info from the web (M9, D93).
            CapsLabel { text: "Artist and composer info" }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: Library.onlineInfo
                      ? "On: Artist and Composer pages show a short biography, dates and tags from MusicBrainz and Wikipedia (Last.fm when those have nothing), and a photo. Fetched when a page is opened, kept for 30 days."
                      : "Off: no requests are made for artist or composer info. What was fetched before stays until you forget it."
                color: Theme.textSecondary
            }
            Row {
                spacing: 12
                Pill {
                    primary: Library.onlineInfo
                    text: Library.onlineInfo ? "Artist info online: on" : "Artist info online: off"
                    onClicked: Library.onlineInfo = !Library.onlineInfo
                }
                Pill {
                    id: forgetInfoPill
                    property bool sure: false
                    text: sure ? "Really forget it? Click again" : "Forget fetched info and photos"
                    onClicked: {
                        if (sure) { sure = false; Library.forgetArtistInfo(); }
                        else { sure = true; forgetInfoTimer.restart(); }
                    }
                    Timer { id: forgetInfoTimer; interval: 4000; onTriggered: forgetInfoPill.sure = false }
                }
            }
            Label {
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                text: "Photos you chose yourself are never replaced or removed. Wikipedia text is CC BY-SA and is shown with its source. Untested against the real services."
                color: Theme.textTertiary
                font.pixelSize: Theme.sizeMeta
            }
        }
    }

    }
    VScrollBar { flickable: scroller; anchors { left: scroller.right; leftMargin: -page.pad; top: scroller.top; bottom: scroller.bottom } }

    // Unavailable folders, unreadable files, scan errors
    ListView {
        id: problems
        anchors { left: parent.left; right: parent.right; top: scroller.bottom; bottom: footer.top; leftMargin: page.pad; rightMargin: page.pad; topMargin: 12; bottomMargin: 8 }
        clip: true
        spacing: 4
        model: Library.problems
        boundsBehavior: Flickable.StopAtBounds
        delegate: Label {
            required property string modelData
            width: ListView.view.width
            text: modelData
            color: Theme.textTertiary
            font.pixelSize: Theme.sizeMeta
        }
    }
    VScrollBar { flickable: problems; anchors { left: problems.right; leftMargin: 4; top: problems.top; bottom: problems.bottom } }

    Label {
        id: footer
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom; leftMargin: page.pad; rightMargin: page.pad; bottomMargin: 12 }
        text: "Database: " + Library.databasePath
        color: Theme.textTertiary
        font.pixelSize: Theme.sizeMeta
        elide: Text.ElideMiddle
    }
}
