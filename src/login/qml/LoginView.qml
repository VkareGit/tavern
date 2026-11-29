import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtWebEngine
import Tavern.Login

// The Battle.net login inside Tavern (task 35). While the controller is
// Browsing it shows the login page in a WebEngineView with a session of its
// own; otherwise it shows where the login stands in a sentence with buttons
// for what can be done now. Every decision (what the page may show, where
// the login ends, what is saved) is LoginController's; this file hands it
// the view's events and shows its state.
//
// The host sets `controller` and binds the accent colours to its theme
// (theme.accent, theme.accentForeground, theme.accentInk), and closes the
// view on closeRequested.
Item {
    id: root
    objectName: "loginView"

    property LoginController controller
    property color accent: "#FFD60A"
    property color accentForeground: "#111111"
    property color accentInk: "#FFD60A"
    // The window's ground (src/app Ink.window) shows wherever the page is
    // transparent: Blizzard's form draws light text on a transparent ground.
    property color ground: "#0e0e10"
    signal closeRequested()

    readonly property int state_: controller ? controller.state : LoginController.Idle
    readonly property bool browsing: state_ === LoginController.Browsing
    readonly property string sentence: controller ? fill(qsTr(controller.message), controller.messageArgument) : ""
    // Puts the argument into a sentence that has a place for one.
    function fill(text, argument) {
        return text.indexOf("%1") >= 0 ? text.arg(argument) : text
    }

    implicitWidth: 960
    implicitHeight: 640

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
        const first = panelButtons.children.length > 0 ? firstVisibleButton() : null
        if (first)
            first.forceActiveFocus(Qt.TabFocusReason)
    }
    function firstVisibleButton() {
        for (let i = 0; i < panelButtons.children.length; ++i) {
            const b = panelButtons.children[i]
            if (b.visible && b.isLoginButton === true)
                return b
        }
        return null
    }
    function close() {
        if (controller)
            controller.acknowledge()
        root.closeRequested()
    }

    Component.onCompleted: syncView()
    Connections {
        target: root.controller
        function onChanged() { Qt.callLater(root.syncView) }
        function onLoadInView(url) {
            if (webLoader.item)
                webLoader.item.url = url
        }
    }

    Shortcut {
        sequence: "Escape"
        enabled: root.visible && root.controller !== null
        onActivated: {
            if (root.browsing || root.state_ === LoginController.WaitingForBrowser)
                root.controller.cancel()
            else
                root.close()
        }
    }

    Rectangle {
        anchors.fill: parent
        color: root.ground
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 14

        // Title, the address being shown, and the actions of a running login.
        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Label {
                text: qsTr("Log in to Battle.net")
                color: "#efeff2"
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
            Rectangle {
                objectName: "addressChip"
                visible: root.browsing && root.controller.currentHost !== ""
                implicitHeight: 30
                implicitWidth: chip.implicitWidth + 24
                radius: height / 2
                color: Qt.rgba(0.075, 0.075, 0.087, 0.86)
                border.width: 1
                border.color: "#2b2b32"
                Row {
                    id: chip
                    anchors.centerIn: parent
                    spacing: 6
                    LoginIcon {
                        anchors.verticalCenter: parent.verticalCenter
                        name: root.controller && root.controller.currentSecure ? "lock" : "warning"
                        width: 14
                        height: 14
                        color: root.controller && root.controller.currentSecure ? "#b4b4be" : "#f2b35b"
                    }
                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        text: root.controller ? root.controller.currentHost : ""
                        color: "#b4b4be"
                        font.pixelSize: 13
                    }
                }
                Accessible.name: text
                readonly property string text: root.controller && root.controller.currentSecure
                                               ? qsTr("Secure connection to %1").arg(root.controller.currentHost)
                                               : qsTr("Connection to %1 is not secure").arg(
                                                     root.controller ? root.controller.currentHost : "")
            }
            Item { Layout.fillWidth: true }
            LoginButton {
                objectName: "systemBrowserButton"
                visible: root.browsing
                text: qsTr("Use the system browser")
                iconName: "external"
                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                onClicked: root.controller.openInSystemBrowser()
            }
            LoginButton {
                objectName: "cancelBrowsingButton"
                visible: root.browsing
                text: qsTr("Cancel")
                iconName: "cancel"
                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                onClicked: root.controller.cancel()
            }
        }

        // Something the page tried that the login view does not do.
        Rectangle {
            objectName: "noticeBar"
            Layout.fillWidth: true
            visible: root.controller !== null && root.controller.notice !== LoginController.None
            implicitHeight: noticeRow.implicitHeight + 20
            radius: 14
            color: Qt.rgba(0.12, 0.09, 0.05, 0.95)
            border.width: 1
            border.color: Qt.rgba(0.95, 0.70, 0.36, 0.45)
            RowLayout {
                id: noticeRow
                anchors.fill: parent
                anchors.margins: 10
                anchors.leftMargin: 16
                spacing: 10
                LoginIcon { name: "warning"; width: 18; height: 18; color: "#f2b35b" }
                Label {
                    objectName: "noticeText"
                    Layout.fillWidth: true
                    text: root.controller ? root.fill(qsTr(root.controller.noticeMessage), root.controller.noticeHost) : ""
                    color: "#efeff2"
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

        // The page, or where the login stands.
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 18
            color: root.ground
            border.width: 1
            border.color: "#2b2b32"

            Loader {
                id: webLoader
                anchors.fill: parent
                anchors.margins: 6
                active: root.viewWanted
                visible: active
                sourceComponent: webComponent
            }

            Rectangle {
                objectName: "loadProgress"
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.leftMargin: 18
                anchors.topMargin: 2
                height: 3
                radius: 1.5
                color: root.accentInk
                visible: webLoader.item !== null && webLoader.item.loading
                width: webLoader.item ? (parent.width - 36) * webLoader.item.loadProgress / 100 : 0
            }

            ScrollView {
                id: panelScroll
                anchors.fill: parent
                anchors.margins: 24
                visible: !root.viewWanted
                contentWidth: availableWidth

                ColumnLayout {
                    width: panelScroll.availableWidth
                    spacing: 14

                    Item { Layout.preferredHeight: Math.max(0, (panelScroll.availableHeight - panelColumn.implicitHeight) / 2 - 20) }

                    ColumnLayout {
                        id: panelColumn
                        Layout.alignment: Qt.AlignHCenter
                        Layout.maximumWidth: 560
                        Layout.fillWidth: true
                        spacing: 14

                        LoginIcon {
                            Layout.alignment: Qt.AlignHCenter
                            Layout.preferredWidth: 40
                            Layout.preferredHeight: 40
                            strokeWidth: 1.6
                            name: root.state_ === LoginController.Failed ? "warning"
                                : root.state_ === LoginController.LoggedIn
                                  || (root.state_ === LoginController.Idle && root.controller && root.controller.loggedIn) ? "check"
                                : root.state_ === LoginController.WaitingForBrowser ? "external"
                                : root.state_ === LoginController.Cancelled ? "cancel" : "logIn"
                            color: root.state_ === LoginController.Failed ? "#ff9295" : root.accentInk
                        }
                        Label {
                            objectName: "panelTitle"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            color: "#efeff2"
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
                            color: "#b4b4be"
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
                            color: "#9a9aa4"
                            font.pixelSize: 12
                            text: root.controller && root.controller.detail !== ""
                                  ? qsTr("Details: %1").arg(root.controller.detail) : ""
                        }

                        // The fallback only comes back if the desktop sends
                        // blizzard-hearthstone:// to Tavern.
                        Rectangle {
                            objectName: "handlerWarning"
                            Layout.fillWidth: true
                            visible: root.state_ === LoginController.WaitingForBrowser && root.controller
                                     && (root.controller.systemHandlerStatus === LoginController.Other
                                         || root.controller.systemHandlerStatus === LoginController.Missing)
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
                                    wrapMode: Text.Wrap
                                    color: "#efeff2"
                                    font.pixelSize: 13
                                    text: root.controller && root.controller.systemHandlerStatus === LoginController.Other
                                          ? qsTr("Logins from the browser go to %1, not to Tavern, so this login cannot come back here.").arg(root.controller.systemHandler)
                                          : qsTr("No program on this computer receives logins from the browser yet, so this login cannot come back here.")
                                }
                                LoginButton {
                                    objectName: "makeHandlerButton"
                                    Layout.alignment: Qt.AlignLeft
                                    readonly property bool isLoginButton: true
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
                            Layout.maximumWidth: 560
                            Layout.preferredWidth: Math.min(560, implicitWidth)
                            spacing: 10

                            readonly property int failure: root.controller ? root.controller.failure : 0
                            readonly property bool deadEnd: root.state_ === LoginController.Failed
                                                            && (failure === LoginController.AccountLinkingRequired
                                                                || failure === LoginController.AccountCreationStarted)
                            readonly property bool idle: root.state_ === LoginController.Idle
                            readonly property bool canLogIn: root.controller !== null && root.controller.hasProfile

                            LoginButton {
                                objectName: "accountSiteButton"
                                readonly property bool isLoginButton: true
                                visible: panelButtons.deadEnd
                                filled: true
                                text: qsTr("Open account.battle.net")
                                iconName: "external"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.controller.openAccountSite()
                            }
                            LoginButton {
                                objectName: "logInButton"
                                readonly property bool isLoginButton: true
                                visible: panelButtons.canLogIn && panelButtons.idle && !root.controller.loggedIn
                                filled: true
                                text: qsTr("Log in")
                                iconName: "logIn"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.controller.start()
                            }
                            LoginButton {
                                objectName: "doneButton"
                                readonly property bool isLoginButton: true
                                visible: root.state_ === LoginController.LoggedIn
                                filled: true
                                text: qsTr("Done")
                                iconName: "check"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.close()
                            }
                            LoginButton {
                                objectName: "retryButton"
                                readonly property bool isLoginButton: true
                                visible: panelButtons.canLogIn && (root.state_ === LoginController.Cancelled
                                         || (root.state_ === LoginController.Failed
                                             && panelButtons.failure !== LoginController.LogoutFailed))
                                filled: !panelButtons.deadEnd
                                text: qsTr("Try again")
                                iconName: "retry"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.controller.start()
                            }
                            LoginButton {
                                objectName: "logOutRetryButton"
                                readonly property bool isLoginButton: true
                                visible: root.state_ === LoginController.Failed
                                         && panelButtons.failure === LoginController.LogoutFailed
                                filled: true
                                text: qsTr("Log out")
                                iconName: "logOut"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.controller.logOut()
                            }
                            LoginButton {
                                objectName: "switchAccountButton"
                                readonly property bool isLoginButton: true
                                visible: panelButtons.canLogIn && panelButtons.idle && root.controller.loggedIn
                                text: qsTr("Switch account")
                                iconName: "swap"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.controller.switchAccount()
                            }
                            LoginButton {
                                objectName: "logOutButton"
                                readonly property bool isLoginButton: true
                                visible: panelButtons.canLogIn && panelButtons.idle && root.controller.loggedIn
                                text: qsTr("Log out")
                                iconName: "logOut"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.controller.logOut()
                            }
                            LoginButton {
                                objectName: "logInHereButton"
                                readonly property bool isLoginButton: true
                                visible: root.state_ === LoginController.WaitingForBrowser
                                text: qsTr("Log in here instead")
                                iconName: "logIn"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.controller.start()
                            }
                            LoginButton {
                                objectName: "browserButton"
                                readonly property bool isLoginButton: true
                                visible: panelButtons.canLogIn
                                         && ((panelButtons.idle && !root.controller.loggedIn)
                                             || root.state_ === LoginController.WaitingForBrowser
                                             || (root.state_ === LoginController.Failed && !panelButtons.deadEnd
                                                 && panelButtons.failure !== LoginController.LogoutFailed
                                                 && panelButtons.failure !== LoginController.BrowserUnavailable
                                                 && panelButtons.failure !== LoginController.CallbackChannelUnavailable))
                                text: root.state_ === LoginController.WaitingForBrowser
                                      ? qsTr("Open the browser again") : qsTr("Log in with the system browser")
                                iconName: "external"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.controller.openInSystemBrowser()
                            }
                            LoginButton {
                                objectName: "cancelWaitingButton"
                                readonly property bool isLoginButton: true
                                visible: root.state_ === LoginController.WaitingForBrowser
                                text: qsTr("Cancel")
                                iconName: "cancel"
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.controller.cancel()
                            }
                            LoginButton {
                                objectName: "closeButton"
                                readonly property bool isLoginButton: true
                                visible: root.state_ !== LoginController.WaitingForBrowser
                                         && root.state_ !== LoginController.LoggedIn && !root.browsing
                                text: qsTr("Close")
                                accent: root.accent; accentForeground: root.accentForeground; accentInk: root.accentInk
                                onClicked: root.close()
                            }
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
            backgroundColor: root.ground
            focus: true

            // Every address in a scheme Chromium does not know (the callback
            // blizzard-hearthstone://, wtcg://, battlenet://) is put to
            // onNavigationRequested, where the controller takes the callback
            // and rejects the rest, so none is ever handed to the desktop.
            // With DisallowUnknownUrlSchemes Chromium would drop the callback
            // without asking (measured with Qt WebEngine 6.12, task 35), and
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

            onNavigationRequested: (request) => root.controller.handleNavigation(request)
            onNewWindowRequested: (request) => root.controller.handleNewWindow(request)
            onLoadingChanged: (info) => root.controller.handleLoading(info)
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
