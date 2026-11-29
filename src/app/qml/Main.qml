import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Tavern

// The main window: where things stand and the one next step. Every decision
// (which action comes next, which are allowed, whether quitting needs a
// question) is the backend's; this file only lays the state out in words and
// binds the keys.
ApplicationWindow {
    id: win
    objectName: "mainWindow"
    width: 800
    height: 540
    minimumWidth: 600
    minimumHeight: 540
    visible: true
    title: "Tavern"
    color: Ink.window

    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.background: Ink.window
    Material.foreground: Ink.text
    Material.roundedScale: theme.radius

    readonly property bool popupOpen: shortcutOverlay.opened || quitDialog.opened
    readonly property int primary: backend.primaryAction
    property bool quitConfirmed: false

    function allowed(action) {
        return backend.allowedActions.indexOf(action) >= 0
    }

    function actionLabel(action) {
        switch (action) {
        case Backend.LogIn: return qsTr("Log in")
        case Backend.Install: return qsTr("Install")
        case Backend.Update: return qsTr("Update")
        case Backend.Play: return qsTr("Play")
        case Backend.Stop: return qsTr("Stop")
        case Backend.Cancel: return qsTr("Cancel")
        case Backend.Verify: return qsTr("Verify files")
        case Backend.LogOut: return qsTr("Log out")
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
    readonly property bool updating: backend.installState === Backend.Installing && backend.installedVersion !== ""

    function headline() {
        switch (backend.gameState) {
        case Backend.Starting: return qsTr("Starting Hearthstone…")
        case Backend.Running: return qsTr("Hearthstone is running")
        case Backend.Stopping: return qsTr("Stopping Hearthstone…")
        }
        switch (backend.installState) {
        case Backend.Unknown: return qsTr("Checking the installation…")
        case Backend.NotInstalled: return qsTr("Hearthstone is not installed")
        case Backend.Installing: return updating ? qsTr("Updating Hearthstone") : qsTr("Installing Hearthstone")
        case Backend.Verifying: return qsTr("Verifying game files")
        case Backend.UpdateAvailable: return qsTr("An update is ready")
        }
        switch (backend.loginState) {
        case Backend.LoggedOut: return qsTr("Log in to play")
        case Backend.LoggingIn: return qsTr("Logging in…")
        }
        return qsTr("Ready to play")
    }

    function detail() {
        const installed = backend.installedVersion, available = backend.availableVersion
        switch (backend.gameState) {
        case Backend.Starting: return qsTr("Waiting for the game to open its window.")
        case Backend.Running: return qsTr("Tavern stays out of the way while you play.")
        case Backend.Stopping: return qsTr("Waiting for the game to close.")
        }
        switch (backend.installState) {
        case Backend.Unknown: return qsTr("Looking at what is on disk.")
        case Backend.NotInstalled:
            return available !== "" ? qsTr("Tavern downloads version %1 from Blizzard's servers.").arg(available)
                                    : qsTr("Tavern downloads it from Blizzard's servers.")
        case Backend.Installing:
            return updating ? qsTr("From version %1 to %2. The installed game stays as it is until the new one is complete.").arg(installed).arg(available)
                            : qsTr("Version %1, straight from Blizzard's servers.").arg(available)
        case Backend.Verifying: return qsTr("Comparing every file with Blizzard's checksums.")
        case Backend.UpdateAvailable: return qsTr("Version %1 replaces %2.").arg(available).arg(installed)
        }
        switch (backend.loginState) {
        case Backend.LoggedOut: return qsTr("Hearthstone %1 is installed. Log in with your Battle.net account.").arg(installed)
        case Backend.LoggingIn: return qsTr("Finish logging in in the Battle.net window.")
        }
        return qsTr("Hearthstone %1 is installed and you are logged in.").arg(installed)
    }

    function gameStatus() {
        switch (backend.gameState) {
        case Backend.Starting: return qsTr("Starting")
        case Backend.Running: return qsTr("Running · %1").arg(backend.installedVersion)
        case Backend.Stopping: return qsTr("Stopping")
        }
        switch (backend.installState) {
        case Backend.Unknown: return qsTr("Checking")
        case Backend.NotInstalled: return qsTr("Not installed")
        case Backend.Installing: return updating ? qsTr("Updating to %1").arg(backend.availableVersion)
                                                 : qsTr("Installing %1").arg(backend.availableVersion)
        case Backend.Verifying: return qsTr("Verifying · %1").arg(backend.installedVersion)
        case Backend.UpdateAvailable: return qsTr("Update to %1 available").arg(backend.availableVersion)
        }
        return qsTr("Installed · %1").arg(backend.installedVersion)
    }

    function loginStatus() {
        switch (backend.loginState) {
        case Backend.LoggingIn: return qsTr("Logging in")
        case Backend.LoggedIn: return qsTr("Logged in")
        }
        return qsTr("Logged out")
    }

    function errorTitle() {
        switch (backend.errorKind) {
        case Backend.Network: return qsTr("Tavern could not reach Blizzard's servers.")
        case Backend.DiskFull: return qsTr("There is not enough free disk space.")
        case Backend.FileAccess: return qsTr("Tavern could not read or write a file.")
        case Backend.Damaged: return qsTr("Some game files are damaged.")
        case Backend.Login: return qsTr("Battle.net did not accept the login.")
        case Backend.Launch: return qsTr("Hearthstone did not start.")
        case Backend.Unsupported: return qsTr("This game version is not supported yet.")
        }
        return qsTr("Something went wrong inside Tavern.")
    }

    function errorAdvice() {
        switch (backend.errorKind) {
        case Backend.Network: return qsTr("Check the internet connection, then try again.")
        case Backend.DiskFull: return qsTr("Free up space on the disk that holds the game, then try again.")
        case Backend.FileAccess: return qsTr("Check that the folder named above exists and that you may write to it.")
        case Backend.Damaged: return qsTr("Verify the files to download the damaged ones again.")
        case Backend.Login: return qsTr("Log in again.")
        case Backend.Launch: return qsTr("Try again. If it keeps failing, verify the game files.")
        case Backend.Unsupported: return qsTr("The installed game was not changed. A newer Tavern is needed for this version.")
        }
        return qsTr("Try again. If it happens again, keep the message above for the bug report.")
    }

    function progressFirstLine() {
        if (backend.bytesTotal > 0) {
            const bytes = qsTr("%1 of %2").arg(size(backend.bytesDone)).arg(size(backend.bytesTotal))
            return backend.bytesPerSecond > 0 ? qsTr("%1 at %2/s").arg(bytes).arg(size(backend.bytesPerSecond)) : bytes
        }
        if (backend.filesTotal > 0)
            return qsTr("%1 of %Ln files", "", backend.filesTotal).arg(count(backend.filesDone))
        return backend.installState === Backend.Verifying ? qsTr("Listing the files to check…")
                                                          : qsTr("Working out what to download…")
    }

    function progressSecondLine() {
        const parts = []
        if (backend.bytesTotal > 0 && backend.filesTotal > 0)
            parts.push(qsTr("%1 of %Ln files", "", backend.filesTotal).arg(count(backend.filesDone)))
        if (backend.secondsLeft >= 0)
            parts.push(qsTr("%1 left").arg(duration(backend.secondsLeft)))
        return parts.join("  ·  ")
    }

    // The order the footer offers secondary actions in; the main action is
    // never repeated there.
    readonly property var secondaryActions: [Backend.LogIn, Backend.Verify, Backend.LogOut].filter(
        action => action !== win.primary && win.allowed(action))

    readonly property var shortcutEntries: [
        { row: 0, keys: ["Space", "Enter"], label: qsTr("Press the focused button; the main action by default") },
        { row: 1, keys: ["I"], label: qsTr("Install or update") },
        { row: 2, keys: ["P"], label: qsTr("Play") },
        { row: 3, keys: ["S"], label: qsTr("Stop the game") },
        { row: 4, keys: ["C"], label: qsTr("Cancel the install, verify or login") },
        { row: 5, keys: ["V"], label: qsTr("Verify files") },
        { row: 6, keys: ["L"], label: qsTr("Log in") },
        { row: 7, keys: ["Shift+L"], label: qsTr("Log out") },
        { row: 8, keys: ["Tab"], label: qsTr("Move the focus between buttons") },
        { row: 9, keys: ["Esc"], label: qsTr("Dismiss the error or close this list") },
        { row: 10, keys: ["?"], label: qsTr("Show or hide this list") },
        { row: 11, keys: ["Q"], label: qsTr("Quit, asking first while something runs") }
    ]

    function quitBody() {
        if (backend.gameState === Backend.Starting || backend.gameState === Backend.Running)
            return qsTr("Hearthstone is still running.")
        if (backend.installState === Backend.Verifying)
            return qsTr("Tavern is verifying the game files. Quitting stops the check.")
        return updating ? qsTr("Tavern is updating the game. Quitting stops the update; the installed version stays as it is.")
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

    // The compositor's close (Super+W) asks the same question as Q.
    onClosing: close => {
        if (backend.quitNeedsConfirmation && !quitConfirmed) {
            close.accepted = false
            requestQuit()
        }
    }

    // Space and Enter press the button that has the focus, so Tab and Space
    // reach every action; with no button focused they press the main one.
    function activate() {
        const item = win.activeFocusItem
        if (item && item.isActionButton === true && item.visible && item.enabled)
            item.clicked()
        else if (!quitDialog.opened)
            backend.run(win.primary)
    }

    function focusPrimary() {
        if (primaryButton.visible)
            primaryButton.forceActiveFocus(Qt.OtherFocusReason)
    }

    // Keep the focus on a button that is still there: when the main action
    // changes (Install became Cancel), the focus moves to the new one.
    onPrimaryChanged: Qt.callLater(focusPrimary)
    Component.onCompleted: Qt.callLater(focusPrimary)

    // Also inside the quit dialog, where Enter presses its focused button
    // (Quit, unless Tab moved to Stay); Controls buttons only take Space.
    Shortcut { sequences: ["Space", "Return", "Enter"]; context: Qt.ApplicationShortcut; enabled: !shortcutOverlay.opened
               onActivated: win.activate() }
    Shortcut { sequence: "I"; context: Qt.ApplicationShortcut; enabled: !win.popupOpen
               onActivated: backend.run(win.allowed(Backend.Update) ? Backend.Update : Backend.Install) }
    Shortcut { sequence: "P"; context: Qt.ApplicationShortcut; enabled: !win.popupOpen; onActivated: backend.run(Backend.Play) }
    Shortcut { sequence: "S"; context: Qt.ApplicationShortcut; enabled: !win.popupOpen; onActivated: backend.run(Backend.Stop) }
    Shortcut { sequence: "C"; context: Qt.ApplicationShortcut; enabled: !win.popupOpen; onActivated: backend.run(Backend.Cancel) }
    Shortcut { sequence: "V"; context: Qt.ApplicationShortcut; enabled: !win.popupOpen; onActivated: backend.run(Backend.Verify) }
    Shortcut { sequence: "L"; context: Qt.ApplicationShortcut; enabled: !win.popupOpen; onActivated: backend.run(Backend.LogIn) }
    Shortcut { sequence: "Shift+L"; context: Qt.ApplicationShortcut; enabled: !win.popupOpen; onActivated: backend.run(Backend.LogOut) }
    Shortcut { sequence: "Esc"; context: Qt.ApplicationShortcut; enabled: !win.popupOpen && backend.errorKind !== Backend.NoError
               onActivated: backend.dismissError() }
    Shortcut { sequences: ["?", "Shift+?", "F1"]; context: Qt.ApplicationShortcut; enabled: !quitDialog.opened
               onActivated: shortcutOverlay.opened ? shortcutOverlay.close() : shortcutOverlay.open() }
    Shortcut { sequences: ["Q", "Ctrl+Q"]; context: Qt.ApplicationShortcut; enabled: !shortcutOverlay.opened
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

        RowLayout {
            id: header
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.leftMargin: 40
            anchors.rightMargin: 30
            anchors.topMargin: 26
            spacing: 12

            AppMark { implicitWidth: 26; implicitHeight: 26 }
            Label {
                text: "Tavern"
                color: Ink.text
                font.pixelSize: 15
                font.weight: Font.DemiBold
                font.letterSpacing: 0.4
            }
            Item { Layout.fillWidth: true }
            QuietButton {
                objectName: "shortcutsButton"
                text: qsTr("Shortcuts")
                keys: "?"
                focusPolicy: Qt.TabFocus
                onClicked: shortcutOverlay.open()
            }
        }

        ColumnLayout {
            id: content
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: header.bottom
            anchors.leftMargin: 40
            anchors.rightMargin: 40
            // The headline keeps one place in every state, so the window does
            // not jump when a progress bar or an error appears; it moves up
            // only when the window is too short for everything.
            anchors.topMargin: Math.max(20, Math.min(64, footer.y - header.y - header.height - content.implicitHeight - 24))
            spacing: 0

            Label {
                objectName: "headline"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                Layout.maximumWidth: 600
                text: win.headline()
                color: Ink.text
                font.pixelSize: 32
                font.weight: Font.DemiBold
                font.letterSpacing: -0.3
                wrapMode: Text.Wrap
            }
            Label {
                objectName: "detail"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                Layout.maximumWidth: 600
                Layout.topMargin: 10
                text: win.detail()
                color: Ink.muted
                font.pixelSize: 15
                lineHeight: 1.15
                wrapMode: Text.Wrap
            }

            ProgressBlock {
                objectName: "progress"
                Layout.fillWidth: true
                Layout.maximumWidth: 600
                Layout.topMargin: 30
                visible: win.installBusy
                fraction: backend.fraction
                percentText: backend.fraction >= 0 ? qsTr("%1%").arg(win.count(Math.floor(backend.fraction * 100))) : ""
                firstLine: win.progressFirstLine()
                secondLine: win.progressSecondLine()
            }

            ErrorPanel {
                objectName: "errorPanel"
                Layout.fillWidth: true
                Layout.maximumWidth: 600
                Layout.topMargin: 26
                visible: backend.errorKind !== Backend.NoError
                title: win.errorTitle()
                message: backend.errorMessage
                advice: win.errorAdvice()
                onDismissed: backend.dismissError()
            }

            PrimaryButton {
                id: primaryButton
                objectName: "primaryButton"
                Layout.topMargin: 30
                visible: win.primary !== Backend.None
                text: win.actionLabel(win.primary)
                keys: "Space"
                onClicked: backend.run(win.primary)
            }

            ColumnLayout {
                Layout.topMargin: 34
                Layout.fillWidth: true
                Layout.maximumWidth: 600
                spacing: 8
                StatusRow {
                    objectName: "gameStatus"
                    Layout.fillWidth: true
                    label: qsTr("Game")
                    value: win.gameStatus()
                    ready: backend.installState === Backend.Installed
                    busy: win.installBusy || backend.gameState !== Backend.Stopped
                }
                StatusRow {
                    objectName: "loginStatus"
                    Layout.fillWidth: true
                    label: "Battle.net"
                    value: win.loginStatus()
                    ready: backend.loginState === Backend.LoggedIn
                    busy: backend.loginState === Backend.LoggingIn
                }
            }
        }

        Item {
            id: footer
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 58

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 1
                color: Ink.line
            }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 30
                anchors.rightMargin: 30
                spacing: 6
                Repeater {
                    model: win.secondaryActions
                    delegate: QuietButton {
                        required property int modelData
                        objectName: "secondary" + win.actionKey(modelData).replace("+", "")
                        text: win.actionLabel(modelData)
                        keys: win.actionKey(modelData)
                        onClicked: backend.run(modelData)
                    }
                }
                Item { Layout.fillWidth: true }
                QuietButton {
                    objectName: "quitButton"
                    text: qsTr("Quit")
                    keys: "Q"
                    onClicked: win.requestQuit()
                }
            }
        }
    }

    ShortcutOverlay {
        id: shortcutOverlay
        entries: win.shortcutEntries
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
