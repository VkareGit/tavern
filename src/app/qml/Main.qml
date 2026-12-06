// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Dialogs
import QtQuick.Layouts
import Tavern

// The main window: a picture of the tavern, a sentence on where things
// stand, and buttons for everything that can be done now (buttons first,
// keyboard second). Every decision (which action comes next,
// which are allowed, whether quitting needs a question) is the backend's;
// this file only says the state in words and binds the keys. Settings open
// as a second page of the same window; before the Tavern folder is chosen
// the first-run page stands where the main page does.
ApplicationWindow {
    id: win
    objectName: "mainWindow"
    width: 960
    height: 600
    minimumWidth: 760
    minimumHeight: 600
    visible: true
    title: "Tavern"
    color: Ink.window

    Material.theme: Material.Dark
    Material.accent: theme.accentInk
    Material.background: Ink.window
    Material.foreground: Ink.text
    Material.roundedScale: Material.MediumScale

    property bool settingsOpen: false
    // No Tavern folder yet: the first-run page instead of the
    // main page, and no action but choosing one.
    readonly property bool firstRun: backend.folder.firstRun
    // The login page: while the backend logs in through a real
    // login component, it takes the window, with the picture dimmed behind.
    readonly property bool loginOpen: backend.loginState === Backend.LoggingIn
                                      && backend.loginComponent.toString() !== ""
    // The Tavern folder the settings name is not there:
    // the main page offers to find it or to start over, and nothing else.
    readonly property bool folderMissing: backend.folder.missing
    readonly property bool popupOpen: shortcutOverlay.opened || quitDialog.opened || forgetMoveDialog.opened || startOverDialog.opened
                                      || settingsPage.dialogOpen
    // The action keys work only where their buttons are, on the main page;
    // on the login page every key belongs to Blizzard's form.
    readonly property bool actionKeys: !popupOpen && !settingsOpen && !loginOpen && !firstRun
    readonly property int primary: backend.primaryAction
    readonly property var store: backend.settings
    property bool quitConfirmed: false

    function allowed(action) {
        return backend.allowedActions.indexOf(action) >= 0
    }

    function actionLabel(action) {
        switch (action) {
        // After the game refused the saved login: log in again, or try the
        // saved login once more.
        case Backend.LogIn: return win.loginRefused ? qsTr("Log in again") : qsTr("Log in")
        case Backend.Install: return qsTr("Install")
        case Backend.Update: return qsTr("Update")
        case Backend.Play: return win.loginRefused ? qsTr("Play anyway") : qsTr("Play")
        case Backend.Stop: return qsTr("Stop")
        case Backend.Cancel: return qsTr("Cancel")
        case Backend.Verify: return qsTr("Check files")
        case Backend.LogOut: return qsTr("Log out")
        }
        return ""
    }

    function actionIcon(action) {
        switch (action) {
        case Backend.LogIn: return "logIn"
        case Backend.Install: return "install"
        case Backend.Update: return "update"
        case Backend.Play: return "play"
        case Backend.Stop: return "stop"
        case Backend.Cancel: return "cancel"
        case Backend.Verify: return "verify"
        case Backend.LogOut: return "logOut"
        }
        return ""
    }

    function actionKey(action) {
        switch (action) {
        case Backend.LogIn: return "L"
        case Backend.Install: return "I"
        case Backend.Update: return "I"
        case Backend.Play: return "P"
        case Backend.Stop: return "S"
        case Backend.Cancel: return "C"
        case Backend.Verify: return "V"
        case Backend.LogOut: return "Shift+L"
        }
        return ""
    }

    function shortcutHint(key) {
        return qsTr("Shortcut: %1").arg(key)
    }

    // Numbers and sizes through the language's locale; reading
    // translator.language makes every binding that formats re-run when the
    // language changes.
    function size(bytes) {
        return translator.language, Qt.locale().formattedDataSize(bytes, 1, Locale.DataSizeSIFormat)
    }
    function count(value) {
        return translator.language, Number(value).toLocaleString(Qt.locale(), 'f', 0)
    }
    function duration(seconds) {
        if (seconds < 60)
            return qsTr("%1 s").arg(count(Math.max(1, seconds)))
        const minutes = Math.ceil(seconds / 60)
        if (minutes < 60)
            return qsTr("%1 min").arg(count(minutes))
        return qsTr("%1 h %2 min").arg(count(Math.floor(minutes / 60))).arg(count(minutes % 60))
    }

    readonly property bool installBusy: backend.installState === Backend.Installing
                                        || backend.installState === Backend.Verifying
    // A check of the files that ends at once (every size and time unchanged,
    // nothing to read) would flash its progress card for a few milliseconds,
    // so the card of a check appears only once it has run for a moment.
    readonly property bool verifying: backend.installState === Backend.Verifying
    property bool checkShown: false
    onVerifyingChanged: if (!verifying) checkShown = false
    Timer {
        interval: 400
        running: win.verifying && !win.checkShown
        onTriggered: win.checkShown = true
    }
    readonly property bool updating: backend.installState === Backend.Installing && backend.installedVersion !== ""
    readonly property bool gameUp: backend.gameState !== Backend.Stopped
    // The game refused the saved login (backend.h loginRefused); said only
    // while that login is still the saved one.
    readonly property bool loginRefused: backend.loginRefused && backend.loginState === Backend.LoggedIn

    function headline() {
        if (folderMissing)
            return qsTr("The Tavern folder is missing")
        switch (backend.gameState) {
        case Backend.Starting: return qsTr("Starting Hearthstone…")
        case Backend.Running: return qsTr("Hearthstone is running")
        case Backend.Stopping: return qsTr("Closing Hearthstone…")
        }
        switch (backend.installState) {
        case Backend.Unknown: return qsTr("Looking for Hearthstone…")
        // The state of a first start: a welcome rather than a problem.
        case Backend.NotInstalled: return qsTr("Welcome to Tavern")
        case Backend.Installing: return updating ? qsTr("Updating Hearthstone") : qsTr("Installing Hearthstone")
        case Backend.Verifying: return qsTr("Checking the game files")
        case Backend.UpdateAvailable: return qsTr("An update is ready")
        }
        switch (backend.loginState) {
        case Backend.LoggedOut: return qsTr("Log in to play")
        case Backend.LoggingIn: return qsTr("Logging in…")
        }
        if (win.loginRefused)
            return qsTr("Log in again to play")
        return qsTr("Ready to play")
    }

    function detail() {
        if (folderMissing)
            return qsTr("Tavern keeps the game in %1, but that folder is not there, or another folder has taken its place. If it is on a disk that is not connected, connect it. If the folder is somewhere else now, find it; or start over with a new folder.").arg(backend.folder.current)
        switch (backend.gameState) {
        case Backend.Starting: return qsTr("The game window opens in a moment.")
        case Backend.Running: return qsTr("Tavern stays out of the way while you play.")
        case Backend.Stopping: return qsTr("Waiting for the game to close.")
        }
        switch (backend.installState) {
        case Backend.Unknown: return qsTr("Tavern is looking at what is on this computer.")
        case Backend.NotInstalled:
            return qsTr("Hearthstone is not installed yet. Tavern downloads it straight from Blizzard's servers and sets it up to run on Linux.")
        case Backend.Installing:
            if (updating)
                return qsTr("The version you have stays untouched until the new one is complete.")
            return backend.loginState === Backend.LoggedIn ? qsTr("Hearthstone is ready to play as soon as the download is done.")
                                                           : qsTr("You can log in while the download runs.")
        case Backend.Verifying: return qsTr("Every file is compared with Blizzard's checksums; damaged ones are downloaded again.")
        case Backend.UpdateAvailable: return qsTr("Blizzard has released a new version of Hearthstone. Update it to keep playing.")
        }
        switch (backend.loginState) {
        case Backend.LoggedOut: return qsTr("Hearthstone is installed. Log in with your Battle.net account to start playing.")
        case Backend.LoggingIn: return qsTr("Finish logging in on the Battle.net page.")
        }
        if (win.loginRefused)
            return qsTr("Battle.net did not accept your saved login the last time the game started.")
        return qsTr("Everything is set. Have a good game!")
    }

    function gameChip() {
        switch (backend.gameState) {
        case Backend.Starting: return qsTr("Starting")
        case Backend.Running: return qsTr("Playing")
        case Backend.Stopping: return qsTr("Closing")
        }
        switch (backend.installState) {
        case Backend.Unknown: return qsTr("Looking")
        case Backend.NotInstalled: return qsTr("Not installed")
        case Backend.Installing: return updating ? qsTr("Updating") : qsTr("Downloading")
        case Backend.Verifying: return qsTr("Checking files")
        case Backend.UpdateAvailable: return qsTr("Update available")
        }
        return qsTr("Installed")
    }

    function loginChip() {
        switch (backend.loginState) {
        case Backend.LoggingIn: return qsTr("Logging in")
        case Backend.LoggedIn: return win.loginRefused ? qsTr("Login not accepted") : qsTr("Logged in")
        }
        return qsTr("Not logged in")
    }

    function regionName(code) {
        switch (code) {
        case "eu": return qsTr("Europe")
        case "us": return qsTr("Americas")
        case "kr": return qsTr("Asia")
        }
        return code
    }

    // Versions are detail: one small line at the foot of the window.
    function versionLine() {
        const installed = backend.installedVersion, available = backend.availableVersion
        let text
        if (installed !== "" && available !== "" && installed !== available)
            text = qsTr("Installed %1 · newest %2").arg(installed).arg(available)
        else if (installed !== "")
            text = qsTr("Hearthstone %1").arg(installed)
        else if (available !== "")
            text = qsTr("Newest version %1").arg(available)
        else
            return regionName(store.region)
        return text + " · " + regionName(store.region)
    }

    function errorTitle() {
        switch (backend.errorKind) {
        case Backend.Network: return qsTr("Tavern could not reach Blizzard's servers.")
        case Backend.DiskFull: return qsTr("There is not enough free disk space.")
        case Backend.FileAccess: return qsTr("Tavern could not read or write a file.")
        case Backend.Damaged: return qsTr("Some game files are damaged.")
        case Backend.Login: return backend.loginAvailable ? qsTr("Battle.net did not accept the login.")
                                                          : qsTr("Logging in from Tavern is not available.")
        case Backend.Launch: return qsTr("Hearthstone did not start.")
        case Backend.Unsupported: return qsTr("This game version needs a newer Tavern.")
        case Backend.Busy: return qsTr("Another Tavern is using the game folder.")
        }
        return qsTr("Something went wrong inside Tavern.")
    }

    function errorAdvice() {
        switch (backend.errorKind) {
        case Backend.Network: return qsTr("Check your internet connection, then try again.")
        case Backend.DiskFull: return qsTr("Free up space on the disk that holds the game, then try again.")
        case Backend.FileAccess: return qsTr("Check that the folder named in the details exists and that you may write to it, then try again.")
        case Backend.Damaged: return qsTr("Check the files: Tavern downloads the damaged ones again.")
        case Backend.Login: return backend.loginAvailable ? qsTr("Log in again.")
                                                          : qsTr("Its login part could not be loaded (the details say why). Tavern still installs, updates and checks the game, and uses a login already saved beside the game.")
        case Backend.Launch: return qsTr("Try again. If it keeps failing, look at the command before the game in the settings, or check the files.")
        case Backend.Unsupported: return qsTr("Your installed game was not changed.")
        case Backend.Busy: return qsTr("Wait until it has finished, or close it, then try again.")
        }
        return qsTr("Try again. If it happens again, keep the details for a bug report.")
    }

    // A failure whose remedy is simply doing the same again: the main button
    // then says so, and stays the one place to act.
    readonly property bool retryOffered: backend.errorKind !== Backend.NoError
        && [Backend.Network, Backend.DiskFull, Backend.FileAccess, Backend.Launch, Backend.Internal, Backend.Busy].indexOf(backend.errorKind) >= 0
        && [Backend.Install, Backend.Update, Backend.Play].indexOf(primary) >= 0

    // The fix the error card offers itself, when it is not the main button.
    readonly property string errorFix: backend.errorKind === Backend.Damaged && allowed(Backend.Verify) ? "verify"
                                     : backend.errorKind === Backend.Launch ? "settings"
                                     : backend.errorKind === Backend.Unsupported ? "release" : ""

    function primaryText() {
        if (primary === Backend.None)
            return backend.gameState === Backend.Stopping ? qsTr("Closing…") : qsTr("Please wait…")
        return retryOffered ? qsTr("Try again") : actionLabel(primary)
    }

    function progressFirstLine() {
        // A check of the files: compared by size and time, then read.
        if (backend.progressStage !== Backend.Transfer && backend.filesTotal > 0)
            return qsTr("Checking files… %1 of %2").arg(count(backend.filesDone)).arg(count(backend.filesTotal))
        if (backend.bytesTotal > 0) {
            const bytes = qsTr("%1 of %2").arg(size(backend.bytesDone)).arg(size(backend.bytesTotal))
            return backend.bytesPerSecond > 0 ? qsTr("%1 · %2/s").arg(bytes).arg(size(backend.bytesPerSecond)) : bytes
        }
        if (backend.filesTotal > 0)
            return qsTr("%1 of %Ln files", "", backend.filesTotal).arg(count(backend.filesDone))
        return backend.installState === Backend.Verifying ? qsTr("Listing the files to check…")
                                                          : qsTr("Working out what to download…")
    }

    function progressSecondLine() {
        if (backend.progressStage !== Backend.Transfer)
            return backend.bytesTotal > 0 ? qsTr("%1 of %2").arg(size(backend.bytesDone)).arg(size(backend.bytesTotal)) : ""
        return backend.bytesTotal > 0 && backend.filesTotal > 0
            ? qsTr("%1 of %Ln files", "", backend.filesTotal).arg(count(backend.filesDone)) : ""
    }

    function progressTimeLeft() {
        return backend.secondsLeft >= 0 ? qsTr("About %1 left").arg(duration(backend.secondsLeft)) : ""
    }

    // The order secondary actions are offered in; the main action is never
    // repeated there, and
    // the error card's own fix is not repeated either.
    // Play is here only when it is not the main action and still allowed:
    // after the game refused the saved login, beside "Log in again".
    readonly property var secondaryActions: [Backend.Play, Backend.LogIn, Backend.Verify, Backend.LogOut].filter(
        action => action !== win.primary && win.allowed(action) && !(action === Backend.Verify && win.errorFix === "verify"))

    readonly property var shortcutEntries: [
        { row: 0, keys: ["Space", "Enter"], label: qsTr("Press the focused button; the main one if none is") },
        { row: 1, keys: ["P"], label: qsTr("Play") },
        { row: 2, keys: ["I"], label: qsTr("Install or update") },
        { row: 3, keys: ["S"], label: qsTr("Stop the game") },
        { row: 4, keys: ["C"], label: qsTr("Cancel the install, check or login") },
        { row: 5, keys: ["V"], label: qsTr("Check files") },
        { row: 6, keys: ["L"], label: qsTr("Log in") },
        { row: 7, keys: ["Shift+L"], label: qsTr("Log out") },
        { row: 8, keys: ["Ctrl+,"], label: qsTr("Open the settings") },
        { row: 9, keys: ["Tab"], label: qsTr("Move between buttons and fields") },
        { row: 10, keys: ["Esc"], label: qsTr("Go back, close a list or dismiss a message") },
        { row: 11, keys: ["?"], label: qsTr("Show this list") },
        { row: 12, keys: ["Ctrl+Q"], label: qsTr("Quit; asks first while something runs") }
    ]

    function quitBody() {
        if (backend.folder.moving)
            return qsTr("Tavern is moving the Tavern folder. Quitting stops the move; everything stays in the old folder.")
        if (backend.gameState === Backend.Starting || backend.gameState === Backend.Running)
            return qsTr("Hearthstone is still running.")
        if (backend.installState === Backend.Verifying)
            return qsTr("Tavern is checking the game files. Quitting stops the check.")
        return updating ? qsTr("Tavern is updating the game. Quitting stops the update; the version you have stays as it is.")
                        : qsTr("Tavern is installing the game. Quitting stops the install.")
    }

    function requestQuit() {
        if (backend.quitNeedsConfirmation && !quitConfirmed) {
            quitDialog.body = quitBody()
            quitDialog.open()
            return
        }
        quitConfirmed = true
        Qt.quit()
    }

    // The window's close button (and Super+W) asks the same question as
    // Ctrl+Q; quitting is the window's job, so there is no Quit button.
    onClosing: close => {
        if (backend.quitNeedsConfirmation && !quitConfirmed) {
            close.accepted = false
            requestQuit()
        }
    }

    // "Close Tavern when the game starts": once the game is up, Tavern has
    // nothing left to show.
    Connections {
        target: backend
        function onStateChanged() {
            if (backend.gameState === Backend.Running && win.store.closeOnLaunch) {
                win.quitConfirmed = true
                Qt.quit()
            }
        }
    }

    function openSettings() {
        if (settingsOpen)
            return
        settingsOpen = true
        Qt.callLater(settingsPage.focusFirst)
    }
    function closeSettings() {
        settingsOpen = false
        Qt.callLater(focusPrimary)
    }

    function runErrorFix() {
        if (errorFix === "verify")
            backend.run(Backend.Verify)
        else if (errorFix === "settings")
            openSettings()
        else if (errorFix === "release")
            backend.openTavernReleases()
    }

    // Space and Enter press the button that has the focus, so Tab and Space
    // reach every action; with no button focused they press the main one.
    function activate() {
        const item = win.activeFocusItem
        if (item && item.isActionButton === true && item.visible && item.enabled)
            item.clicked()
        else if (win.firstRun && !quitDialog.opened)
            firstRunPage.goOn()
        else if (win.folderMissing && !quitDialog.opened)
            win.pickFolder(FolderState.Find)
        else if (!quitDialog.opened)
            backend.run(win.primary)
    }

    // The system's folder picker, for the first run and for a move.
    function pickFolder(purpose) {
        folderDialog.purpose = purpose
        const path = backend.folder.candidatePath !== "" ? backend.folder.candidatePath : ""
        if (path !== "")
            folderDialog.currentFolder = "file://" + encodeURI(path.substring(0, Math.max(1, path.lastIndexOf("/"))))
        folderDialog.open()
    }

    function focusPrimary() {
        if (firstRun && !settingsOpen)
            firstRunPage.focusPrimary()
        else if (folderMissing && !settingsOpen && !loginOpen)
            findFolderButton.forceActiveFocus(Qt.OtherFocusReason)
        else if (!settingsOpen && !loginOpen && primaryButton.visible && primaryButton.enabled)
            primaryButton.forceActiveFocus(Qt.OtherFocusReason)
    }

    // Keep the focus on a button that is still there: when the main action
    // changes (Install became Cancel), the focus moves to the new one.
    onPrimaryChanged: Qt.callLater(focusPrimary)
    onFolderMissingChanged: Qt.callLater(focusPrimary)
    onLoginOpenChanged: Qt.callLater(focusPrimary)
    Component.onCompleted: Qt.callLater(focusPrimary)
    // A button of the notice of a newer Tavern goes away as the update
    // moves on (Cancel once the new Tavern installs itself, Try again once
    // it runs): the focus it had goes back to the main action.
    function keepFocus() {
        const item = activeFocusItem
        if (!item || item === contentItem || !item.visible || !item.enabled)
            focusPrimary()
    }
    Connections {
        target: backend.tavernUpdate
        function onChanged() { Qt.callLater(win.keepFocus) }
    }

    // Also inside the quit dialog, where Enter presses its focused button
    // (Quit, unless Tab moved to Stay); Controls buttons only take Space. On
    // the settings page the controls take Space and Enter themselves.
    Shortcut { sequences: ["Space", "Return", "Enter"]; context: Qt.ApplicationShortcut
               enabled: !shortcutOverlay.opened && !win.loginOpen && (!win.settingsOpen || quitDialog.opened)
               onActivated: win.activate() }
    Shortcut { sequence: "I"; context: Qt.ApplicationShortcut; enabled: win.actionKeys
               onActivated: backend.run(win.allowed(Backend.Update) ? Backend.Update : Backend.Install) }
    Shortcut { sequence: "P"; context: Qt.ApplicationShortcut; enabled: win.actionKeys; onActivated: backend.run(Backend.Play) }
    Shortcut { sequence: "S"; context: Qt.ApplicationShortcut; enabled: win.actionKeys; onActivated: backend.run(Backend.Stop) }
    Shortcut { sequence: "C"; context: Qt.ApplicationShortcut; enabled: win.actionKeys; onActivated: backend.run(Backend.Cancel) }
    Shortcut { sequence: "V"; context: Qt.ApplicationShortcut; enabled: win.actionKeys; onActivated: backend.run(Backend.Verify) }
    Shortcut { sequence: "L"; context: Qt.ApplicationShortcut; enabled: win.actionKeys; onActivated: backend.run(Backend.LogIn) }
    Shortcut { sequence: "Shift+L"; context: Qt.ApplicationShortcut; enabled: win.actionKeys; onActivated: backend.run(Backend.LogOut) }
    Shortcut { sequences: ["Ctrl+,"]; context: Qt.ApplicationShortcut; enabled: !win.popupOpen && !win.loginOpen && !win.firstRun
               onActivated: win.settingsOpen ? win.closeSettings() : win.openSettings() }
    Shortcut { sequence: "Esc"; context: Qt.ApplicationShortcut
               enabled: !win.popupOpen && !win.loginOpen && (win.settingsOpen || backend.errorKind !== Backend.NoError)
               onActivated: win.settingsOpen ? win.closeSettings() : backend.dismissError() }
    Shortcut { sequences: ["?", "Shift+?", "F1"]; context: Qt.ApplicationShortcut; enabled: !quitDialog.opened && !win.loginOpen
               onActivated: shortcutOverlay.opened ? shortcutOverlay.close() : shortcutOverlay.open() }
    // A bare Q only on the main page, where no field takes typing.
    Shortcut { sequence: "Q"; context: Qt.ApplicationShortcut; enabled: !shortcutOverlay.opened && !win.settingsOpen && !win.loginOpen
               onActivated: quitDialog.opened ? quitDialog.confirmed() : win.requestQuit() }
    Shortcut { sequence: "Ctrl+Q"; context: Qt.ApplicationShortcut; enabled: !shortcutOverlay.opened
               onActivated: quitDialog.opened ? quitDialog.confirmed() : win.requestQuit() }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction. Running text is aligned left
    // explicitly, so mirroring moves it to the right even while a string has
    // no translation yet and is still in English.
    Item {
        id: root
        anchors.fill: parent
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        // ---- The picture, on the side away from the text. Drawn at
        // 800x450 at the default size (its file is 1600x900, so sharp at
        // scale 2) and growing with a larger window.
        Illustration {
            id: art
            objectName: "illustration"
            readonly property real scale_: Math.max(1, Math.min((win.height - 150) / 450, win.width / 960))
            width: 800 * scale_
            height: 450 * scale_
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.verticalCenterOffset: 6
            choice: win.store.illustration
            // In right-to-left languages the picture sits on the left, so it
            // is flipped to keep its dark side toward the words.
            mirrored: root.LayoutMirroring.enabled
            dimmed: win.gameUp || win.installBusy || backend.folder.moving
            flicker: win.store.firelight && !win.gameUp && !win.settingsOpen && !win.loginOpen
            // Behind the login page the picture stays, faint, so the page
            // reads as part of the same room.
            opacity: win.settingsOpen ? 0 : win.loginOpen ? 0.2 : 1
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
        }
        // The text side darkens toward the edge, so the words read over any
        // part of any picture (a test measures every text's contrast in the
        // rendered window).
        Rectangle {
            id: scrim
            anchors.fill: parent
            visible: art.visible
            opacity: art.opacity
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: root.LayoutMirroring.enabled ? 1 - 0.00 : 0.00; color: Qt.rgba(0.055, 0.055, 0.063, 0.97) }
                GradientStop { position: root.LayoutMirroring.enabled ? 1 - 0.38 : 0.38; color: Qt.rgba(0.055, 0.055, 0.063, 0.86) }
                GradientStop { position: root.LayoutMirroring.enabled ? 1 - 0.56 : 0.56; color: Qt.rgba(0.055, 0.055, 0.063, 0.45) }
                GradientStop { position: root.LayoutMirroring.enabled ? 1 - 0.74 : 0.74; color: Qt.rgba(0.055, 0.055, 0.063, 0.0) }
            }
        }

        // ---- The main page

        Item {
            id: mainPage
            objectName: "mainPage"
            anchors.fill: parent
            opacity: win.settingsOpen || win.loginOpen || win.firstRun ? 0 : 1
            // Visible from the moment it is chosen, so it can take the focus
            // while it fades in.
            visible: !(win.settingsOpen || win.loginOpen || win.firstRun) || opacity > 0
            enabled: !win.settingsOpen && !win.loginOpen && !win.firstRun
            Behavior on opacity { NumberAnimation { duration: 180 } }
            // Where the content must end: above the notice of a newer
            // Tavern when it is shown, otherwise above the version line.
            readonly property real footTop: releaseNotice.visible ? releaseNotice.y : footer.y

            RowLayout {
                id: header
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 56
                anchors.rightMargin: 28
                anchors.topMargin: 24
                spacing: 10

                AppMark { implicitWidth: 28; implicitHeight: 28 }
                Label {
                    Layout.leftMargin: 2
                    text: "Tavern"
                    color: Ink.text
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                    font.letterSpacing: 0.4
                }
                Item { Layout.fillWidth: true }
                // Battle.net's shop, as the in-game one is closed under
                // Tavern: a quiet way there, never in the main action's row.
                // Its sentence shows on hover and on keyboard focus alike.
                ActionButton {
                    objectName: "shopButton"
                    text: qsTr("Shop")
                    iconName: "external"
                    toolTipText: qsTr("Opens the Battle.net shop in your browser. The in-game shop is closed in Tavern.")
                    ToolTip.visible: (hovered || visualFocus) && toolTipText !== ""
                    Accessible.description: toolTipText
                    onClicked: backend.openShop()
                }
                ActionButton {
                    objectName: "settingsButton"
                    text: qsTr("Settings")
                    iconName: "settings"
                    toolTipText: win.shortcutHint("Ctrl+,")
                    onClicked: win.openSettings()
                }
                IconButton {
                    objectName: "shortcutsButton"
                    iconName: "help"
                    toolTipText: qsTr("Keyboard shortcuts (%1)").arg("?")
                    onClicked: shortcutOverlay.open()
                }
            }

            ColumnLayout {
                id: content
                anchors.left: parent.left
                anchors.top: header.bottom
                anchors.leftMargin: 56
                width: Math.min(460, parent.width * 0.5)
                // The headline keeps one place in every state, so the window
                // does not jump when a progress card or an error appears; it
                // moves up only when the window is too short for everything.
                // At rest the block sits a little below the top, so the words
                // and the picture share a centre.
                anchors.topMargin: Math.max(24, Math.min(92, mainPage.footTop - header.y - header.height - content.implicitHeight - 28))
                spacing: 0

                Label {
                    objectName: "headline"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: win.headline()
                    color: Ink.text
                    font.pixelSize: 34
                    font.weight: Font.DemiBold
                    font.letterSpacing: -0.4
                    lineHeight: 1.05
                    wrapMode: Text.Wrap
                }
                Label {
                    objectName: "detail"
                    Layout.fillWidth: true
                    Layout.topMargin: 10
                    horizontalAlignment: Text.AlignLeft
                    text: win.detail()
                    color: Ink.muted
                    font.pixelSize: 15
                    lineHeight: 1.15
                    wrapMode: Text.Wrap
                }

                Flow {
                    Layout.fillWidth: true
                    Layout.topMargin: 18
                    spacing: 8
                    // At the narrowest window the notice of a waiting move
                    // takes the chips' place (its buttons wrap there), and so
                    // does an error: in a wide font (DejaVu Sans, Debian's and
                    // Ubuntu's default) the panel with its details open and
                    // the buttons below it otherwise reach the version line.
                    visible: !win.folderMissing
                             && !((backend.folder.pendingMove || backend.errorKind !== Backend.NoError) && content.width < 420)
                    StatusChip {
                        objectName: "gameStatus"
                        text: win.gameChip()
                        ready: backend.installState === Backend.Installed || backend.gameState === Backend.Running
                        busy: win.installBusy || backend.gameState === Backend.Starting || backend.gameState === Backend.Stopping
                              || backend.installState === Backend.Unknown
                    }
                    StatusChip {
                        objectName: "loginStatus"
                        text: win.loginChip()
                        ready: backend.loginState === Backend.LoggedIn && !win.loginRefused
                        busy: backend.loginState === Backend.LoggingIn
                    }
                }

                ProgressBlock {
                    objectName: "progress"
                    Layout.fillWidth: true
                    Layout.topMargin: 22
                    // From the state itself: through installBusy and verifying
                    // a check's start would show the card for one update.
                    visible: backend.installState === Backend.Installing
                             || (backend.installState === Backend.Verifying && win.checkShown)
                    fraction: backend.fraction
                    percentText: backend.fraction >= 0 ? qsTr("%1%").arg(win.count(Math.floor(backend.fraction * 100))) : ""
                    timeLeft: win.progressTimeLeft()
                    firstLine: win.progressFirstLine()
                    secondLine: win.progressSecondLine()
                }

                ErrorPanel {
                    objectName: "errorPanel"
                    Layout.fillWidth: true
                    Layout.topMargin: 22
                    visible: backend.errorKind !== Backend.NoError
                    title: win.errorTitle()
                    message: backend.errorMessage
                    advice: win.errorAdvice()
                    fixText: win.errorFix === "verify" ? win.actionLabel(Backend.Verify)
                           : win.errorFix === "settings" ? qsTr("Open settings")
                           : win.errorFix === "release" ? qsTr("Get the newer Tavern") : ""
                    fixIcon: win.errorFix === "verify" ? "verify" : win.errorFix === "settings" ? "settings"
                           : win.errorFix === "release" ? "install" : ""
                    fixToolTip: win.errorFix === "verify" ? win.shortcutHint("V")
                              : win.errorFix === "settings" ? win.shortcutHint("Ctrl+,")
                              : win.errorFix === "release" ? qsTr("Opens the release page in your browser") : ""
                    onFix: win.runErrorFix()
                    onDismissed: backend.dismissError()
                }

                // A move of the folder that waits for a disk: said with its place on every start, the engine's
                // whole sentence as the details, and the way out.
                Notice {
                    objectName: "pendingMoveNotice"
                    Layout.fillWidth: true
                    Layout.topMargin: 22
                    visible: backend.folder.pendingMove
                    title: qsTr("The folder move is not finished")
                    body: qsTr("Tavern finishes it by itself once it can reach %1 again. Until then you can play as usual.").arg(backend.folder.pendingWaitingFor)
                    details: backend.folder.pendingDetail
                    actionText: qsTr("Stop waiting…")
                    actionIcon: "cancel"
                    onAction: forgetMoveDialog.open()
                }

                // The missing folder's two ways on, and why the last try
                // did not work.
                Label {
                    objectName: "missingError"
                    Layout.fillWidth: true
                    Layout.topMargin: 18
                    horizontalAlignment: Text.AlignLeft
                    visible: win.folderMissing && backend.folder.failure !== "" && !startOverCheck.visible
                    text: backend.folder.failure === "not-the-missing-folder"
                          ? qsTr("That is not the Tavern folder Tavern is missing. Choose the folder itself, or start over.")
                          : qsTr("That did not work: %1").arg(backend.folder.failureDetail)
                    color: Ink.dangerInk
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                // A folder refused for starting over: why, as the other
                // pages say it, and the new folder inside it that would do.
                FolderCheckPanel {
                    id: startOverCheck
                    objectName: "startOverCheck"
                    Layout.fillWidth: true
                    Layout.topMargin: 18
                    visible: win.folderMissing && refused && !backend.folder.moving
                             && backend.folder.purpose === FolderState.Replace
                             && backend.folder.checkState === FolderState.Refused
                    finding: backend.folder.finding
                    realPath: backend.folder.realPath
                    freeBytes: backend.folder.freeBytes
                    neededBytes: backend.folder.neededBytes
                    downloadBytes: backend.folder.downloadBytes
                    suggestion: backend.folder.suggestion
                    onUseReal: backend.folder.useRealPath()
                    onUseSuggestion: backend.folder.useSuggestion()
                }
                Flow {
                    objectName: "missingActions"
                    Layout.fillWidth: true
                    Layout.topMargin: 26
                    spacing: 10
                    visible: win.folderMissing
                    PrimaryButton {
                        id: findFolderButton
                        objectName: "findFolderButton"
                        // A little narrower at the narrowest window, so
                        // "Start over…" stays beside it in a wide font
                        // (DejaVu Sans) instead of dropping below the window.
                        leftPadding: content.width < 420 ? 20 : 26
                        rightPadding: content.width < 420 ? 22 : 30
                        text: qsTr("Find it…")
                        iconName: "folder"
                        enabled: !backend.folder.moving
                        onClicked: win.pickFolder(FolderState.Find)
                    }
                    Item {
                        implicitWidth: startOverButton.implicitWidth
                        implicitHeight: findFolderButton.implicitHeight
                        width: implicitWidth
                        height: implicitHeight
                        ActionButton {
                            id: startOverButton
                            objectName: "startOverButton"
                            anchors.verticalCenter: parent.verticalCenter
                            text: qsTr("Start over…")
                            iconName: "update"
                            enabled: !backend.folder.moving
                            onClicked: startOverDialog.open()
                        }
                    }
                }

                // The main action and, beside it, the smaller ones; they wrap
                // under it when a language makes the row too long.
                Flow {
                    objectName: "actions"
                    Layout.fillWidth: true
                    Layout.topMargin: 26
                    spacing: 10
                    visible: !win.folderMissing

                    PrimaryButton {
                        id: primaryButton
                        objectName: "primaryButton"
                        text: win.primaryText()
                        iconName: win.primary === Backend.None ? "" : win.retryOffered ? "update" : win.actionIcon(win.primary)
                        tonal: win.primary === Backend.Stop || win.primary === Backend.Cancel || win.primary === Backend.None
                        enabled: win.primary !== Backend.None
                        toolTipText: win.primary === Backend.None ? "" : win.shortcutHint(win.actionKey(win.primary))
                        onClicked: backend.run(win.primary)
                    }
                    Repeater {
                        model: win.secondaryActions
                        // Centred on the main button's height.
                        delegate: Item {
                            required property int modelData
                            implicitWidth: secondary.implicitWidth
                            implicitHeight: primaryButton.implicitHeight
                            width: implicitWidth
                            height: implicitHeight
                            ActionButton {
                                id: secondary
                                anchors.verticalCenter: parent.verticalCenter
                                objectName: win.actionIcon(parent.modelData) + "Button"
                                text: win.actionLabel(parent.modelData)
                                iconName: win.actionIcon(parent.modelData)
                                toolTipText: win.shortcutHint(win.actionKey(parent.modelData))
                                onClicked: backend.run(parent.modelData)
                            }
                        }
                    }
                }
            }

            Label {
                id: footer
                objectName: "versionLine"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.leftMargin: 56
                anchors.rightMargin: 28
                anchors.bottomMargin: 22
                horizontalAlignment: Text.AlignLeft
                text: win.versionLine()
                color: Ink.faint
                font.pixelSize: 12
                elide: Text.ElideRight
            }

            // A newer Tavern: a quiet line just above the version line,
            // with the button that updates Tavern, and its progress while
            // it does.
            ReleaseNotice {
                id: releaseNotice
                objectName: "tavernReleaseNotice"
                anchors.left: parent.left
                anchors.bottom: footer.top
                anchors.leftMargin: 48
                anchors.bottomMargin: 12
                maximumWidth: parent.width - 48 - 16
                visible: (backend.newerTavernVersion !== "" || backend.tavernUpdate.stage !== TavernUpdate.Idle) && !win.folderMissing
                         && !updateNotice.visible
                onOpenRelease: backend.openTavernRelease()
                // The notice goes, and with it the button that had the
                // focus: the focus goes back to the main action.
                onNotNow: {
                    backend.dismissTavernRelease()
                    Qt.callLater(win.focusPrimary)
                }
            }
            // The downloaded newer Tavern offers to update the installed
            // one, in the same place.
            UpdateNotice {
                id: updateNotice
                objectName: "updateNotice"
                anchors.left: parent.left
                anchors.bottom: footer.top
                anchors.leftMargin: 48
                anchors.bottomMargin: 12
                maximumWidth: parent.width - 48 - 16
                visible: backend.thisTavern.updateNoticeVisible && !win.firstRun && !win.folderMissing
                onFinished: Qt.callLater(win.focusPrimary)
            }
        }

        // ---- The first run: where the Tavern folder goes, in
        // the main page's place and over the same picture.

        FirstRunPage {
            id: firstRunPage
            anchors.fill: parent
            opacity: win.firstRun ? 1 : 0
            visible: opacity > 0
            enabled: win.firstRun
            Behavior on opacity { NumberAnimation { duration: 180 } }
            onPickFolder: win.pickFolder(FolderState.Choose)
        }

        // ---- The login page: the backend's login component
        // (src/login LoginView.qml) with the backend's login controller as
        // its "controller", in the window's colours. It slides in a little
        // from the picture's side while the main page fades out.

        Item {
            id: loginPage
            objectName: "loginPage"
            anchors.fill: parent
            opacity: win.loginOpen ? 1 : 0
            visible: opacity > 0
            enabled: win.loginOpen
            Behavior on opacity { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
            transform: Translate {
                x: (win.loginOpen ? 0 : 28) * (root.LayoutMirroring.enabled ? -1 : 1)
                Behavior on x { NumberAnimation { duration: 320; easing.type: Easing.OutCubic } }
            }

            Loader {
                id: loginSlot
                objectName: "loginSlot"
                anchors.fill: parent
                // Kept while the page fades out, so the last state stays on
                // screen instead of vanishing under the fade.
                active: win.loginOpen || (loginPage.opacity > 0 && status === Loader.Ready)
                source: active ? backend.loginComponent : ""
                onLoaded: {
                    item.controller = Qt.binding(() => backend.loginController)
                    item.accent = Qt.binding(() => theme.accent)
                    item.accentForeground = Qt.binding(() => theme.accentForeground)
                    item.accentInk = Qt.binding(() => theme.accentInk)
                    item.ground = Ink.window
                    item.surface = Ink.raised
                    item.line = Ink.line
                    item.textColor = Ink.text
                    item.muted = Ink.muted
                    item.faint = Ink.faint
                    item.warning = Ink.warning
                    item.danger = Ink.dangerInk
                }
            }
        }

        // ---- The settings page

        SettingsPage {
            id: settingsPage
            anchors.fill: parent
            opacity: win.settingsOpen ? 1 : 0
            visible: win.settingsOpen || opacity > 0
            enabled: win.settingsOpen
            Behavior on opacity { NumberAnimation { duration: 180 } }
            onBack: win.closeSettings()
            onPickFolder: win.pickFolder(FolderState.Move)
            onForgetMove: forgetMoveDialog.open()
            Connections {
                target: win
                function onActiveFocusItemChanged() { settingsPage.reveal(win.activeFocusItem) }
            }
        }
    }

    ShortcutOverlay {
        id: shortcutOverlay
        entries: win.shortcutEntries
        onClosed: Qt.callLater(win.focusPrimary)
    }

    FolderDialog {
        id: folderDialog
        objectName: "folderDialog"
        property int purpose: FolderState.Choose
        title: purpose === FolderState.Move ? qsTr("Move the Tavern folder to")
             : purpose === FolderState.Find ? qsTr("Find the Tavern folder")
             : purpose === FolderState.Replace ? qsTr("Choose a new Tavern folder")
             : qsTr("Choose the Tavern folder")
        onAccepted: {
            if (purpose === FolderState.Find)
                backend.folder.findMissingUrl(selectedFolder)
            else if (purpose === FolderState.Replace)
                backend.folder.replaceMissingUrl(selectedFolder)
            else
                backend.folder.considerUrl(selectedFolder, purpose)
        }
    }

    // Forgetting a move that waits for a disk: what stays where, first.
    ConfirmDialog {
        id: forgetMoveDialog
        objectName: "forgetMoveDialog"
        title: qsTr("Stop waiting for the move?")
        body: qsTr("Tavern forgets the unfinished move and no longer looks after what it left behind. That may include a copy of your saved login: remove it yourself once you no longer need it. What stays where:")
        details: backend.folder.pendingLeftBehind
        confirmText: qsTr("Forget the move")
        cancelText: qsTr("Keep waiting")
        onConfirmed: backend.folder.forgetMove()
        onClosed: Qt.callLater(win.focusPrimary)
    }

    // Starting over while the folder is missing: the cost, before the
    // folder picker.
    ConfirmDialog {
        id: startOverDialog
        objectName: "startOverDialog"
        title: qsTr("Start over with a new folder?")
        body: qsTr("Tavern stops looking for %1 and keeps everything in the folder you choose next. A game that is not in that folder is downloaded again, and you log in again. If the old folder comes back, Tavern leaves it as it is.").arg(backend.folder.current)
        confirmText: qsTr("Choose a folder…")
        onConfirmed: win.pickFolder(FolderState.Replace)
        onClosed: Qt.callLater(win.focusPrimary)
    }

    QuitDialog {
        id: quitDialog
        onConfirmed: {
            win.quitConfirmed = true
            close()
            Qt.quit()
        }
        onClosed: Qt.callLater(win.focusPrimary)
    }
}
