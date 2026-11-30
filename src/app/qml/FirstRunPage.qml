// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// The first run: where the Tavern folder goes, in the same room as
// the main page (the picture stays, the words sit where the main page's
// do). It proposes a folder and says how much room the game needs and how
// much is free there; the folder picker chooses another; one button goes
// on. An install found from before is offered to keep, so nothing is
// downloaded twice. Every decision is the backend's (folderstate.h).
// Until it is known whether a downloaded Tavern offers to install itself
// first (thistavern.h known, which waits a bounded time), only the header
// and a quiet line show, so the folder choice never flashes up before
// the offer.
Item {
    id: page
    objectName: "firstRunPage"
    readonly property var folder: backend.folder
    readonly property bool waiting: !backend.thisTavern.known
    property bool installStepSeen: false
    // "Choose another folder" on the offer to keep an earlier install.
    property bool choosingOther: false
    readonly property bool keeping: folder.found && !choosingOther && !folder.moving
    readonly property bool canGoOn: folder.checkState === FolderState.Ready && !folder.moving
    signal pickFolder()

    function size(bytes) {
        return translator.language, Qt.locale().formattedDataSize(bytes, 1, Locale.DataSizeSIFormat)
    }

    // What the main button does; Enter presses it too.
    function goOn() {
        if (waiting)
            return
        if (installStep.visible)
            return installStep.goOn()
        if (folder.moving)
            return
        if (keeping)
            folder.keepFound()
        else if (canGoOn)
            folder.choose()
    }
    function focusPrimary() {
        if (installStep.visible)
            installStep.focusPrimary()
        else if (primaryButton.visible && primaryButton.enabled)
            primaryButton.forceActiveFocus(Qt.OtherFocusReason)
        else if (chooseButton.visible)
            chooseButton.forceActiveFocus(Qt.OtherFocusReason)
    }
    onVisibleChanged: if (visible) Qt.callLater(focusPrimary)
    Connections {
        target: page.folder
        function onChanged() { Qt.callLater(page.focusPrimary) }
    }
    onWaitingChanged: if (!waiting) Qt.callLater(focusPrimary)

    function headline() {
        if (folder.moving)
            return qsTr("Moving Hearthstone")
        if (keeping)
            return qsTr("Hearthstone is already here")
        // The install step before it said the welcome already.
        if (installStepSeen)
            return qsTr("Choose the Tavern folder")
        return qsTr("Welcome to Tavern")
    }
    function detail() {
        if (folder.moving)
            return qsTr("Tavern is bringing the game you have to its new folder. Nothing is downloaded again, and the old folder stays complete until the copy is checked.")
        if (keeping)
            return qsTr("Tavern found the game you installed before. It keeps using it where it is, so nothing is downloaded again.")
        if (folder.found)
            return qsTr("Tavern moves the game you have to the folder you choose here, so nothing is downloaded again.")
        return qsTr("Choose where Tavern keeps Hearthstone. The game and everything Tavern downloads for it stay together in this one folder.")
    }
    function spaceLine() {
        // A refused folder's room is beside the point; the panel says why
        // (and says the room itself when that is the reason).
        if (folder.checkState === FolderState.Checking || folder.checkState === FolderState.Refused)
            return ""
        if (folder.holdsGame)
            return folder.freeBytes >= 0 ? qsTr("The game is already in this folder · %1 free").arg(size(folder.freeBytes))
                                         : qsTr("The game is already in this folder")
        const needed = folder.neededBytes + folder.downloadBytes
        if (folder.freeBytes < 0)
            return qsTr("Needs about %1").arg(size(needed))
        return qsTr("Needs about %1 · %2 free there").arg(size(needed)).arg(size(folder.freeBytes))
    }
    function failureAdvice() {
        switch (folder.failure) {
        case "settings": return qsTr("Tavern could not save its settings. Check that your own settings folder can be written to, then try again.")
        case "moving": return qsTr("Another Tavern window is moving its folder right now. Wait until it has finished, then try again.")
        case "game-running":
        case "install-running":
        case "selftest-running": return qsTr("Another Tavern window is using the game. Wait until it has finished, then try again.")
        }
        return qsTr("Check that the disk is connected and has room, then try again.")
    }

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
        Item { Layout.fillWidth: true; implicitHeight: 40 }
    }

    // A downloaded Tavern file offers to install itself first.
    InstallStep {
        id: installStep
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        visible: backend.thisTavern.stepVisible && !page.waiting
        onVisibleChanged: {
            if (visible)
                page.installStepSeen = true
            else
                Qt.callLater(page.focusPrimary)
        }
    }

    // While the answer is awaited: a line only if the wait is noticeable.
    Label {
        objectName: "firstRunWaiting"
        x: 56
        anchors.top: header.bottom
        anchors.topMargin: 56
        visible: page.waiting && noticeable.done
        text: qsTr("Please wait…")
        color: Ink.muted
        font.pixelSize: 15
        Timer {
            id: noticeable
            property bool done: false
            interval: 600
            running: page.waiting && !done
            onTriggered: done = true
        }
    }

    Flickable {
        id: flick
        visible: !installStep.visible && !page.waiting
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        contentWidth: width
        contentHeight: content.implicitHeight + content.y + 24
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: content
            x: 56
            y: Math.max(20, Math.min(56, (flick.height - implicitHeight) / 2))
            width: Math.min(460, page.width * 0.5)
            spacing: 0

            Label {
                objectName: "firstRunHeadline"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: page.headline()
                color: Ink.text
                font.pixelSize: 34
                font.weight: Font.DemiBold
                font.letterSpacing: -0.4
                lineHeight: 1.05
                wrapMode: Text.Wrap
            }
            Label {
                objectName: "firstRunDetail"
                Layout.fillWidth: true
                Layout.topMargin: 10
                horizontalAlignment: Text.AlignLeft
                text: page.detail()
                color: Ink.muted
                font.pixelSize: 15
                lineHeight: 1.15
                wrapMode: Text.Wrap
            }

            // The earlier install, kept where it is.
            FolderCard {
                objectName: "foundCard"
                Layout.fillWidth: true
                Layout.topMargin: 20
                visible: page.keeping
                heading: qsTr("Found")
                path: page.folder.foundFolder
                note: page.folder.foundVersion !== ""
                      ? (page.folder.foundLogin ? qsTr("Hearthstone %1 · logged in").arg(page.folder.foundVersion)
                                                : qsTr("Hearthstone %1").arg(page.folder.foundVersion))
                      : (page.folder.foundLogin ? qsTr("A saved login") : "")
                buttonVisible: false
            }

            // The folder being chosen.
            FolderCard {
                id: candidateCard
                objectName: "folderCard"
                Layout.fillWidth: true
                Layout.topMargin: 20
                visible: !page.keeping && !page.folder.moving
                heading: qsTr("Tavern folder")
                path: page.folder.candidate !== "" ? page.folder.candidate : page.folder.proposed
                busy: page.folder.checkState === FolderState.Checking
                spaceLine: page.spaceLine()
                buttonText: qsTr("Choose another folder")
                onChoose: page.pickFolder()
            }

            FolderCheckPanel {
                objectName: "folderCheck"
                Layout.fillWidth: true
                Layout.topMargin: 12
                visible: (refused || warning !== FolderState.None) && !page.keeping && !page.folder.moving
                finding: page.folder.finding
                warning: page.folder.warning
                realPath: page.folder.realPath
                freeBytes: page.folder.freeBytes
                neededBytes: page.folder.neededBytes
                downloadBytes: page.folder.downloadBytes
                suggestion: page.folder.suggestion
                onUseReal: page.folder.consider(page.folder.realPath, FolderState.Choose)
                onUseSuggestion: page.folder.useSuggestion()
            }

            MoveProgressBlock {
                objectName: "firstRunProgress"
                Layout.fillWidth: true
                Layout.topMargin: 22
                visible: page.folder.moving
            }

            ErrorPanel {
                objectName: "firstRunError"
                Layout.fillWidth: true
                Layout.topMargin: 14
                visible: page.folder.failure !== "" && !page.folder.moving
                title: qsTr("Tavern could not set up the folder.")
                message: page.folder.failureDetail
                advice: page.failureAdvice()
                onDismissed: page.folder.dismissFailure()
            }

            Flow {
                objectName: "firstRunActions"
                Layout.fillWidth: true
                Layout.topMargin: 22
                spacing: 10

                PrimaryButton {
                    id: primaryButton
                    objectName: "firstRunButton"
                    visible: !page.folder.moving
                    text: page.keeping ? qsTr("Keep using it")
                        : page.folder.warning !== FolderState.None ? qsTr("Continue anyway") : qsTr("Continue")
                    iconName: "check"
                    enabled: page.keeping || page.canGoOn
                    toolTipText: qsTr("Shortcut: %1").arg("Enter")
                    onClicked: page.goOn()
                }
                PrimaryButton {
                    objectName: "firstRunCancel"
                    visible: page.folder.moving && page.folder.moveCopies
                             && (page.folder.moveStage === FolderState.Copying || page.folder.moveStage === FolderState.Comparing)
                    tonal: true
                    text: qsTr("Cancel")
                    iconName: "cancel"
                    onClicked: page.folder.cancelMove()
                }
                Item {
                    visible: page.folder.found && page.choosingOther && !page.folder.moving
                    implicitWidth: backButton.implicitWidth
                    implicitHeight: primaryButton.implicitHeight
                    width: implicitWidth
                    height: implicitHeight
                    ActionButton {
                        id: backButton
                        objectName: "keepFoundButton"
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Keep it where it is")
                        iconName: "back"
                        onClicked: page.choosingOther = false
                    }
                }
                // Centred on the main button's height.
                Item {
                    visible: page.keeping
                    implicitWidth: chooseButton.implicitWidth
                    implicitHeight: primaryButton.implicitHeight
                    width: implicitWidth
                    height: implicitHeight
                    ActionButton {
                        id: chooseButton
                        objectName: "chooseOtherButton"
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Choose another folder")
                        iconName: "folder"
                        onClicked: {
                            page.choosingOther = true
                            page.pickFolder()
                        }
                    }
                }
            }
        }
    }
}
