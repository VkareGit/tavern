// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtWebEngine
import Tavern.Login

// The Battle.net login inside Tavern, drawn as a page of the
// window: on the text side a heading, a sentence and the buttons for what
// can be done besides typing (go back, the system browser, help for a
// Google or Apple sign-in); on the picture's side a rounded panel that
// holds Blizzard's own login page while the controller is Browsing, and
// otherwise where the login stands, with what can be done now.
//
// Every decision (what the page may show, where the login ends, what is
// saved) is LoginController's; this file hands it the view's events and
// shows its state. The fields for e-mail, password, codes and the bot check
// are Blizzard's page itself; Tavern adds only the colour scheme and, when
// the setting is on, the cosmetic style of pagestyle.h.
//
// The host sets `controller`, binds the colours to its theme and closes the
// page on closeRequested. In the window, src/app's WebLogin ends the login
// by itself after a success or a cancel; here "Back" acknowledges.
Item {
    id: root
    objectName: "loginView"

    property LoginController controller
    property color accent: "#FFD60A"
    property color accentForeground: "#111111"
    property color accentInk: "#FFD60A"
    // The window's ground and the panel's surface (src/app Ink.window and
    // Ink.raised); the page's transparent ground shows the panel.
    property color ground: "#0e0e10"
    property color surface: "#16161a"
    property color line: "#2b2b32"
    property color textColor: "#efeff2"
    property color muted: "#b4b4be"
    property color faint: "#9a9aa4"
    property color warning: "#f2b35b"
    property color danger: "#ff9295"
    property string fontFamily: Qt.application.font.family
    signal closeRequested()

    readonly property int state_: controller ? controller.state : LoginController.Idle
    readonly property bool browsing: state_ === LoginController.Browsing
    readonly property bool waiting: state_ === LoginController.WaitingForBrowser
    readonly property bool failed: state_ === LoginController.Failed
    readonly property int failure: controller ? controller.failure : LoginController.None
    readonly property bool deadEnd: failed && (failure === LoginController.AccountLinkingRequired
                                               || failure === LoginController.AccountCreationStarted)
    readonly property bool canLogIn: controller !== null && controller.hasProfile
    readonly property string sentence: controller ? fill(qsTr(controller.message), controller.messageArgument) : ""
    // The page is shown once its first load ended well; until then the
    // panel shows a calm "opening" state instead of a half-drawn page.
    readonly property bool pageShown: browsing && webLoader.item !== null && webLoader.item.shownOnce
    property bool helpOpen: false

    // Puts the argument into a sentence that has a place for one.
    function fill(text, argument) {
        return text.indexOf("%1") >= 0 ? text.arg(argument) : text
    }

    implicitWidth: 960
    implicitHeight: 600

    // The web view is made and destroyed outside the controller's signals:
    // a callback ends the login from inside the view's own navigation
    // handler, and the view must not be destroyed while it is in there.
    property bool viewWanted: false
    property int viewSession: -1
    function syncView() {
        const want = controller !== null && controller.state === LoginController.Browsing
        if (want && viewWanted && viewSession !== controller.session) {
            // A new login while one is shown: a new view and a new session.
            viewWanted = false
            Qt.callLater(syncView)
            return
        }
        viewSession = want ? controller.session : -1
        viewWanted = want
        if (!want)
            Qt.callLater(focusPanel)
    }
    function focusPanel() {
        if (!root.visible)
            return
        for (const candidate of [accountSiteButton, retryButton, logOutRetryButton, doneButton, logInButton,
                                 browserButton, backButton]) {
            if (candidate.visible && candidate.enabled) {
                candidate.forceActiveFocus(Qt.OtherFocusReason)
                return
            }
        }
    }
    function close() {
        helpOpen = false
        if (controller)
            controller.acknowledge()
        root.closeRequested()
    }
    // Back: stops a running login, or leaves the page after one ended.
    function back() {
        if (helpOpen) {
            helpOpen = false
            return
        }
        if (controller && (browsing || waiting))
            controller.cancel()
        else
            close()
    }

    Component.onCompleted: syncView()
    Connections {
        target: root.controller
        function onChanged() {
            if (!root.browsing)
                root.helpOpen = false
            Qt.callLater(root.syncView)
        }
        function onLoadInView(url) {
            if (webLoader.item)
                webLoader.item.url = url
        }
    }

    Shortcut {
        sequence: "Escape"
        enabled: root.visible && root.controller !== null
        onActivated: root.back()
    }

    // ---- The text side: what this is and what can be done besides typing.

    ColumnLayout {
        id: side
        objectName: "loginSide"
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.leftMargin: 56
        anchors.topMargin: 24
        anchors.bottomMargin: 28
        width: Math.max(236, Math.min(320, root.width * 0.32))
        spacing: 0

        LoginButton {
            id: backButton
            objectName: "loginBackButton"
            text: qsTr("Back")
            iconName: "back"
            toolTipText: (root.browsing || root.waiting ? qsTr("Stop logging in and go back") : qsTr("Go back"))
                         + " (" + qsTr("Shortcut: %1").arg("Esc") + ")"
            accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
            onClicked: root.back()
        }

        Item { Layout.fillHeight: true; Layout.maximumHeight: 64; Layout.minimumHeight: 20 }

        Label {
            objectName: "loginHeadline"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Log in to Battle.net")
            color: root.textColor
            font.pixelSize: 30
            font.weight: Font.DemiBold
            font.letterSpacing: -0.3
            lineHeight: 1.05
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "loginSentence"
            Layout.fillWidth: true
            Layout.topMargin: 10
            horizontalAlignment: Text.AlignLeft
            text: root.waiting
                  ? qsTr("Your browser shows the same Battle.net page. When you finish there, Tavern moves on by itself.")
                  : qsTr("Battle.net's own page is on the right. Tavern does not read what you type there: it keeps only the login Battle.net hands back, in your Tavern folder.")
            color: root.muted
            font.pixelSize: 15
            lineHeight: 1.15
            wrapMode: Text.Wrap
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: 24
            spacing: 10

            LoginButton {
                id: systemBrowserButton
                objectName: "systemBrowserButton"
                Layout.maximumWidth: side.width
                visible: root.canLogIn && (root.browsing
                         || (root.state_ === LoginController.Idle && !root.controller.loggedIn)
                         || (root.failed && root.failure !== LoginController.LogoutFailed
                             && root.failure !== LoginController.BrowserUnavailable
                             && root.failure !== LoginController.CallbackChannelUnavailable))
                text: qsTr("Log in with the system browser")
                iconName: "external"
                toolTipText: qsTr("Opens the same Battle.net page in your web browser; Tavern waits for it to come back.")
                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                onClicked: root.controller.openInSystemBrowser()
            }
            LoginButton {
                id: helpButton
                objectName: "helpButton"
                Layout.maximumWidth: side.width
                visible: root.browsing || root.deadEnd
                text: qsTr("Logging in with Google or Apple?")
                iconName: "help"
                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                onClicked: root.helpOpen = !root.helpOpen
            }
        }

        Item { Layout.fillHeight: true }
    }

    // ---- The panel: Blizzard's page, or where the login stands.

    Rectangle {
        id: panel
        objectName: "loginPanel"
        anchors.left: side.right
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.leftMargin: 32
        anchors.rightMargin: 28
        anchors.topMargin: 24
        anchors.bottomMargin: 24
        radius: 18
        color: root.surface
        border.width: 1
        border.color: root.line

        // The page, inset so its square corners stay inside the rounded
        // panel; its ground is the panel's colour, so the edge is invisible.
        Loader {
            id: webLoader
            anchors.fill: parent
            anchors.margins: 8
            anchors.topMargin: 50
            active: root.viewWanted
            visible: active
            sourceComponent: webComponent
            opacity: root.pageShown && !root.helpOpen ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
        }

        // The address being shown, as a quiet chip at the panel's top.
        Rectangle {
            objectName: "addressChip"
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.leftMargin: 14
            anchors.topMargin: 12
            visible: root.browsing && root.controller.currentHost !== ""
            implicitHeight: 28
            implicitWidth: chip.implicitWidth + 22
            radius: height / 2
            color: root.ground
            border.width: 1
            border.color: root.line
            Row {
                id: chip
                anchors.centerIn: parent
                spacing: 6
                LoginIcon {
                    anchors.verticalCenter: parent.verticalCenter
                    name: root.controller && root.controller.currentSecure ? "lock" : "warning"
                    width: 14
                    height: 14
                    color: root.controller && root.controller.currentSecure ? root.muted : root.warning
                }
                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.controller ? root.controller.currentHost : ""
                    color: root.muted
                    font.pixelSize: 12
                }
            }
            Accessible.name: text
            readonly property string text: root.controller && root.controller.currentSecure
                                           ? qsTr("Secure connection to %1").arg(root.controller.currentHost)
                                           : qsTr("Connection to %1 is not secure").arg(
                                                 root.controller ? root.controller.currentHost : "")
        }

        // Progress of a page after the first, a hairline under the chip.
        Rectangle {
            objectName: "loadProgress"
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.leftMargin: 18
            anchors.topMargin: 46
            height: 2
            radius: 1
            color: root.accentInk
            visible: root.pageShown && webLoader.item !== null && webLoader.item.loading
            width: webLoader.item ? (parent.width - 36) * webLoader.item.loadProgress / 100 : 0
        }

        // The first load: a calm breathing mark and one line.
        Column {
            objectName: "loadingState"
            anchors.centerIn: parent
            visible: root.browsing && !root.pageShown
            spacing: 18
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 10
                Repeater {
                    model: 3
                    delegate: Rectangle {
                        required property int index
                        width: 9
                        height: 9
                        radius: 4.5
                        color: root.accentInk
                        opacity: 0.25
                        SequentialAnimation on opacity {
                            running: root.browsing && !root.pageShown && root.visible
                            loops: Animation.Infinite
                            PauseAnimation { duration: index * 180 }
                            NumberAnimation { to: 0.9; duration: 420; easing.type: Easing.InOutSine }
                            NumberAnimation { to: 0.25; duration: 420; easing.type: Easing.InOutSine }
                            PauseAnimation { duration: (2 - index) * 180 }
                        }
                    }
                }
            }
            Label {
                objectName: "loadingText"
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Opening Battle.net's login page…")
                color: root.muted
                font.pixelSize: 14
            }
        }

        // Something the page tried that the login view does not do.
        Rectangle {
            objectName: "noticeBar"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.margins: 12
            visible: root.controller !== null && root.controller.notice !== LoginController.None
            implicitHeight: noticeRow.implicitHeight + 20
            radius: 14
            color: Qt.rgba(0.12, 0.09, 0.05, 0.97)
            border.width: 1
            border.color: Qt.rgba(0.95, 0.70, 0.36, 0.45)
            RowLayout {
                id: noticeRow
                anchors.fill: parent
                anchors.margins: 10
                anchors.leftMargin: 16
                spacing: 10
                LoginIcon { name: "warning"; width: 18; height: 18; color: root.warning }
                Label {
                    objectName: "noticeText"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: root.controller ? root.fill(qsTr(root.controller.noticeMessage), root.controller.noticeHost) : ""
                    color: root.textColor
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                LoginButton {
                    objectName: "noticeOpenButton"
                    visible: root.controller !== null && root.controller.noticeCanOpen
                    text: qsTr("Open in browser")
                    iconName: "external"
                    accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                    onClicked: root.controller.openNoticeInBrowser()
                }
                LoginButton {
                    objectName: "noticeDismissButton"
                    text: qsTr("Dismiss")
                    accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                    onClicked: root.controller.dismissNotice()
                }
            }
        }

        // Where the login stands, when no page is shown.
        Flickable {
            id: stateScroll
            objectName: "stateCard"
            anchors.fill: parent
            anchors.margins: 24
            visible: !root.viewWanted
            clip: true
            contentWidth: width
            contentHeight: Math.max(height, stateColumn.implicitHeight)
            boundsBehavior: Flickable.StopAtBounds

            ColumnLayout {
                id: stateColumn
                width: Math.min(stateScroll.width, 460)
                x: (stateScroll.width - width) / 2
                y: Math.max(0, (stateScroll.height - implicitHeight) / 2)
                spacing: 12

                Rectangle {
                    Layout.alignment: Qt.AlignHCenter
                    Layout.bottomMargin: 4
                    implicitWidth: 64
                    implicitHeight: 64
                    radius: 32
                    color: root.failed ? Qt.rgba(1, 0.57, 0.58, 0.10) : Qt.rgba(root.accentInk.r, root.accentInk.g, root.accentInk.b, 0.10)
                    LoginIcon {
                        anchors.centerIn: parent
                        width: 30
                        height: 30
                        strokeWidth: 1.8
                        name: root.failed ? "warning"
                            : root.state_ === LoginController.LoggedIn
                              || (root.state_ === LoginController.Idle && root.controller && root.controller.loggedIn) ? "check"
                            : root.waiting ? "external"
                            : root.state_ === LoginController.Cancelled ? "cancel" : "logIn"
                        color: root.failed ? root.danger : root.accentInk
                    }
                }
                Label {
                    objectName: "panelTitle"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: root.textColor
                    font.pixelSize: 22
                    font.weight: Font.DemiBold
                    text: {
                        switch (root.state_) {
                        case LoginController.WaitingForBrowser: return qsTr("Waiting for the browser")
                        case LoginController.LoggedIn: return qsTr("Logged in")
                        case LoginController.Cancelled: return qsTr("Login cancelled")
                        case LoginController.Failed: return qsTr("The login did not finish")
                        case LoginController.Browsing: return qsTr("Opening the login page")
                        default: return root.controller && root.controller.loggedIn ? qsTr("Logged in")
                                                                                    : qsTr("Not logged in")
                        }
                    }
                }
                Label {
                    objectName: "panelMessage"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: root.muted
                    font.pixelSize: 15
                    lineHeight: 1.15
                    text: root.sentence
                }
                Label {
                    objectName: "panelDetail"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WrapAnywhere
                    visible: text !== ""
                    color: root.faint
                    font.pixelSize: 12
                    text: root.controller && root.controller.detail !== ""
                          ? qsTr("Details: %1").arg(root.controller.detail) : ""
                }

                // The fallback only comes back if the desktop sends
                // blizzard-hearthstone:// to Tavern.
                Rectangle {
                    objectName: "handlerWarning"
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    visible: root.waiting && root.controller
                             && (root.controller.systemHandlerStatus === LoginController.Other
                                 || root.controller.systemHandlerStatus === LoginController.Missing
                                 || root.controller.systemHandlerStatus === LoginController.Outdated
                                 || root.controller.systemHandlerStatus === LoginController.Moved
                                 || root.controller.systemHandlerStatus === LoginController.Blocked
                                 || root.controller.systemHandlerStatus === LoginController.Unwritable)
                    implicitHeight: handlerColumn.implicitHeight + 28
                    radius: 14
                    color: Qt.rgba(0.12, 0.09, 0.05, 0.95)
                    border.width: 1
                    border.color: Qt.rgba(0.95, 0.70, 0.36, 0.45)
                    ColumnLayout {
                        id: handlerColumn
                        anchors.fill: parent
                        anchors.margins: 14
                        spacing: 10
                        Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            wrapMode: Text.Wrap
                            color: root.textColor
                            font.pixelSize: 13
                            text: !root.controller ? ""
                                  : root.controller.systemHandlerStatus === LoginController.Other
                                  ? qsTr("Logins from the browser go to %1, not to Tavern, so this login cannot come back here.").arg(root.controller.systemHandler)
                                  : root.controller.systemHandlerStatus === LoginController.Outdated
                                  ? qsTr("Logins from the browser still go to the entry an earlier Tavern used, so this login cannot come back here. Send them to Tavern once more.")
                                  : root.controller.systemHandlerStatus === LoginController.Moved
                                  ? qsTr("Logins from the browser still go to Tavern where it was before it was moved or deleted, so this login cannot come back here. Send them to this Tavern.")
                                  : root.controller.systemHandlerStatus === LoginController.Blocked
                                  ? qsTr("A file Tavern did not make is where Tavern's login entry belongs, so Tavern left it as it is and this login cannot come back here. Move that file away, then try again.")
                                  : root.controller.systemHandlerStatus === LoginController.Unwritable
                                  ? qsTr("Tavern could not write its login entry in your data folder, so this login cannot come back here.")
                                  : qsTr("No program on this computer receives logins from the browser yet, so this login cannot come back here.")
                        }
                        Label {
                            objectName: "handlerDetail"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            wrapMode: Text.WrapAnywhere
                            visible: text !== ""
                            color: root.faint
                            font.pixelSize: 12
                            text: root.controller && root.controller.systemHandlerDetail !== ""
                                  ? qsTr("Details: %1").arg(root.controller.systemHandlerDetail) : ""
                        }
                        LoginButton {
                            objectName: "makeHandlerButton"
                            Layout.alignment: Qt.AlignLeft
                            text: qsTr("Send browser logins to Tavern")
                            iconName: "swap"
                            accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                            onClicked: root.controller.makeTavernSystemHandler()
                        }
                    }
                }

                Flow {
                    id: panelButtons
                    objectName: "panelButtons"
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 8
                    Layout.maximumWidth: stateColumn.width
                    Layout.preferredWidth: Math.min(stateColumn.width, implicitWidth)
                    spacing: 10

                    readonly property bool idle: root.state_ === LoginController.Idle

                    LoginButton {
                        id: accountSiteButton
                        objectName: "accountSiteButton"
                        visible: root.deadEnd
                        filled: true
                        text: qsTr("Open account.battle.net")
                        iconName: "external"
                        accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                        onClicked: root.controller.openAccountSite()
                    }
                    LoginButton {
                        id: logInButton
                        objectName: "logInButton"
                        visible: root.canLogIn && panelButtons.idle && !root.controller.loggedIn
                        filled: true
                        text: qsTr("Log in")
                        iconName: "logIn"
                        accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                        onClicked: root.controller.start()
                    }
                    LoginButton {
                        id: doneButton
                        objectName: "doneButton"
                        visible: root.state_ === LoginController.LoggedIn
                        filled: true
                        text: qsTr("Continue")
                        iconName: "check"
                        accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                        onClicked: root.close()
                    }
                    LoginButton {
                        id: retryButton
                        objectName: "retryButton"
                        visible: root.canLogIn && (root.state_ === LoginController.Cancelled
                                 || (root.failed && root.failure !== LoginController.LogoutFailed))
                        filled: !root.deadEnd
                        text: qsTr("Try again")
                        iconName: "retry"
                        accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                        onClicked: root.controller.start()
                    }
                    LoginButton {
                        id: logOutRetryButton
                        objectName: "logOutRetryButton"
                        visible: root.failed && root.failure === LoginController.LogoutFailed
                        filled: true
                        text: qsTr("Log out")
                        iconName: "logOut"
                        accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                        onClicked: root.controller.logOut()
                    }
                    LoginButton {
                        objectName: "switchAccountButton"
                        visible: root.canLogIn && panelButtons.idle && root.controller.loggedIn
                        text: qsTr("Switch account")
                        iconName: "swap"
                        accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                        onClicked: root.controller.switchAccount()
                    }
                    LoginButton {
                        objectName: "logOutButton"
                        visible: root.canLogIn && panelButtons.idle && root.controller.loggedIn
                        text: qsTr("Log out")
                        iconName: "logOut"
                        accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                        onClicked: root.controller.logOut()
                    }
                    LoginButton {
                        id: browserButton
                        objectName: "browserButton"
                        visible: root.waiting
                        filled: true
                        text: qsTr("Open the browser again")
                        iconName: "external"
                        accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                        onClicked: root.controller.openInSystemBrowser()
                    }
                    LoginButton {
                        objectName: "logInHereButton"
                        visible: root.waiting
                        text: qsTr("Log in here instead")
                        iconName: "logIn"
                        accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                        onClicked: root.controller.start()
                    }
                }
            }
        }

        // Help for a sign-in through Google, Apple or another service, which
        // Battle.net may stop at "link your account": over
        // the page, which stays as it is underneath.
        Rectangle {
            id: help
            objectName: "loginHelp"
            anchors.fill: parent
            radius: panel.radius
            color: root.surface
            border.width: 1
            border.color: root.line
            visible: opacity > 0
            opacity: root.helpOpen ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 180 } }

            Flickable {
                id: helpScroll
                anchors.fill: parent
                anchors.margins: 24
                clip: true
                contentWidth: width
                contentHeight: Math.max(height, helpColumn.implicitHeight)
                boundsBehavior: Flickable.StopAtBounds
                ColumnLayout {
                    id: helpColumn
                    width: Math.min(helpScroll.width, 460)
                    x: (helpScroll.width - width) / 2
                    y: Math.max(0, (helpScroll.height - implicitHeight) / 2)
                    spacing: 12
                    Label {
                        objectName: "helpTitle"
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: qsTr("Google, Apple and other accounts")
                        color: root.textColor
                        font.pixelSize: 20
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: qsTr("The buttons for Google, Apple and other services work here. If Battle.net then asks you to link that sign-in to a Battle.net account, the login cannot finish inside Tavern: Battle.net sends that step to its account site.")
                        color: root.muted
                        font.pixelSize: 14
                        lineHeight: 1.15
                        wrapMode: Text.Wrap
                    }
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: qsTr("Link it once at account.battle.net in your browser, then log in here with your Battle.net e-mail and password. Or log in with the system browser, where the whole flow works.")
                        color: root.muted
                        font.pixelSize: 14
                        lineHeight: 1.15
                        wrapMode: Text.Wrap
                    }
                    Flow {
                        Layout.fillWidth: true
                        Layout.topMargin: 8
                        spacing: 10
                        LoginButton {
                            objectName: "helpAccountSiteButton"
                            visible: root.helpOpen
                            filled: true
                            text: qsTr("Open account.battle.net")
                            iconName: "external"
                            accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                            onClicked: root.controller.openAccountSite()
                        }
                        LoginButton {
                            objectName: "helpCloseButton"
                            visible: root.helpOpen
                            text: qsTr("Back to the login")
                            iconName: "back"
                            accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                            onClicked: root.helpOpen = false
                        }
                    }
                }
            }
        }
    }

    Component {
        id: webComponent
        WebEngineView {
            id: web
            objectName: "loginWebView"
            // A new off-the-record session for this view; it belongs to the
            // view and ends with it.
            profile: root.controller.createWebProfile(web)
            // Transparent, so the panel itself is the ground: with an opaque
            // colour Chromium paints its own dark base (#121212) under a page
            // in the dark colour scheme, a darker box inside the panel
            // (seen in tests/login's screenshots).
            backgroundColor: "transparent"
            focus: true
            // Set when the first page of this session has loaded.
            property bool shownOnce: false

            // The colour scheme always, the cosmetic style when the setting
            // is on (pagestyle.h); main frame only, in an isolated world, so
            // the page's scripts never meet them.
            userScripts.collection: {
                const scripts = [{
                    name: "tavern-color-scheme",
                    sourceCode: root.controller.colorSchemeScript,
                    injectionPoint: WebEngineScript.DocumentReady,
                    worldId: WebEngineScript.ApplicationWorld,
                    runsOnSubFrames: false
                }]
                if (root.controller.pageStyleEnabled)
                    scripts.push({
                        name: "tavern-page-style",
                        sourceCode: root.controller.pageStyleScript(root.fontFamily),
                        injectionPoint: WebEngineScript.DocumentReady,
                        worldId: WebEngineScript.ApplicationWorld,
                        runsOnSubFrames: false
                    })
                return scripts
            }

            // Every address in a scheme Chromium does not know (the callback
            // blizzard-hearthstone://, wtcg://, battlenet://) is put to
            // onNavigationRequested, where the controller takes the callback
            // and rejects the rest, so none is ever handed to the desktop.
            // With DisallowUnknownUrlSchemes Chromium would drop the callback
            // without asking (measured with Qt WebEngine 6.12), and
            // registering the schemes with QWebEngineUrlScheme only catches a
            // 302, not a script's redirect.
            settings.unknownUrlSchemePolicy: WebEngineSettings.AllowAllUnknownUrlSchemes
            // window.open must reach onNewWindowRequested (a callback can come
            // that way); no window is ever opened.
            settings.javascriptCanOpenWindows: true
            settings.pluginsEnabled: false
            settings.pdfViewerEnabled: false
            settings.screenCaptureEnabled: false
            settings.navigateOnDropEnabled: false
            settings.webRTCPublicInterfacesOnly: true
            settings.playbackRequiresUserGesture: true
            settings.focusOnNavigationEnabled: true

            onNavigationRequested: (request) => root.controller.handleNavigation(request, web)
            onNewWindowRequested: (request) => root.controller.handleNewWindow(request)
            onLoadingChanged: (info) => {
                if (info.status === WebEngineView.LoadSucceededStatus)
                    shownOnce = true
                root.controller.handleLoading(info)
            }
            onRenderProcessTerminated: (status, code) => root.controller.handleRenderProcessEnded(status, code)
            onWebAuthUxRequested: (request) => {
                request.cancel()
                root.controller.handleSecurityKeyRequest()
            }
            onPermissionRequested: (permission) => permission.deny()
            onFullScreenRequested: (request) => request.reject()
            onRegisterProtocolHandlerRequested: (request) => request.reject()
            onFileDialogRequested: (request) => {
                request.accepted = true
                request.dialogReject()
            }
            onDesktopMediaRequested: (request) => request.cancel()
            // The page's console stays out of Tavern's output: a page may
            // print an address with a token in it.
            onJavaScriptConsoleMessage: (level, message, line, source) => {}

            Component.onCompleted: {
                url = root.controller.loginUrl
                forceActiveFocus()
            }
        }
    }
}
