// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Tavern

// Everything outside the game, on one page inside the main window.
// Every change goes straight to the backend's settings, which check it,
// apply it and write it; this page shows what came back: "Saved", a field
// that was refused and why, or a write that failed. Every control is a
// focusable Qt Quick control, so the mouse alone and the keyboard alone
// (Tab, Space, arrows in lists) reach all of them.
Item {
    id: page
    objectName: "settingsPage"
    // The question before removing Tavern is open.
    readonly property bool dialogOpen: removeTavernDialog.opened
    signal back()
    // The system's folder picker, for a move of the Tavern folder.
    signal pickFolder()
    // The question before forgetting a move that waits for a disk.
    signal forgetMove()
    readonly property var folder: backend.folder

    function size(bytes) {
        return translator.language, Qt.locale().formattedDataSize(bytes, 1, Locale.DataSizeSIFormat)
    }
    function moveSpaceLine() {
        if (folder.checkState === FolderState.Checking)
            return qsTr("Looking at the folder…")
        if (folder.neededBytes <= 0)
            return qsTr("On the same disk: the move takes a moment.")
        if (folder.freeBytes < 0)
            return qsTr("Copies about %1").arg(size(folder.neededBytes))
        return qsTr("Copies about %1 · %2 free there").arg(size(folder.neededBytes)).arg(size(folder.freeBytes))
    }
    // What stays where it is because it is not Tavern's, in one sentence
    // (src/locations/foldercheck.h keptSentence says the same on the
    // command line): up to three names, then how many more.
    function keptSentence(names, where, stayed) {
        const n = names.length
        if (n === 0)
            return ""
        if (n === 1)
            return stayed ? qsTr("%1 is not Tavern's and stayed in %2.").arg(names[0]).arg(where)
                          : qsTr("%1 is not Tavern's and stays in %2.").arg(names[0]).arg(where)
        if (n === 2)
            return stayed ? qsTr("%1 and %2 are not Tavern's and stayed in %3.").arg(names[0]).arg(names[1]).arg(where)
                          : qsTr("%1 and %2 are not Tavern's and stay in %3.").arg(names[0]).arg(names[1]).arg(where)
        if (n === 3)
            return stayed ? qsTr("%1, %2 and %3 are not Tavern's and stayed in %4.").arg(names[0]).arg(names[1]).arg(names[2]).arg(where)
                          : qsTr("%1, %2 and %3 are not Tavern's and stay in %4.").arg(names[0]).arg(names[1]).arg(names[2]).arg(where)
        return stayed ? qsTr("%1, %2, %3 and %Ln more are not Tavern's and stayed in %4.", "", n - 3).arg(names[0]).arg(names[1]).arg(names[2]).arg(where)
                      : qsTr("%1, %2, %3 and %Ln more are not Tavern's and stay in %4.", "", n - 3).arg(names[0]).arg(names[1]).arg(names[2]).arg(where)
    }
    // What the person can do about a move that did not happen, by its kind
    // (src/locations/foldermove.h); the engine's own words are the details.
    function moveAdvice() {
        switch (folder.failure) {
        case "game-running":
        case "install-running": return qsTr("Another Tavern window is using the game. Wait until it has finished, then try again.")
        case "settings-inside": return qsTr("Tavern's settings file is inside the folder being moved. Keep it outside the folder, then try again.")
        case "not-tavern-folder": return qsTr("The folder at that place is not the one Tavern chose. Check where the Tavern folder is, then try again.")
        case "unsafe-side":
        case "mount-inside":
        case "special-file":
        case "foreign-owner": return qsTr("Something in the folder is not an ordinary file or folder of yours (a link, a mounted disk or another user's file). The details say which; take it out, then try again.")
        case "target-is-mount": return qsTr("That place is a disk's own top folder. Choose a new folder inside it, then try again.")
        case "temporary-folder": return qsTr("This window uses a folder given for this run only. Start Tavern without it to move the Tavern folder.")
        case "unfinished-move": return qsTr("An earlier move has not finished. Connect the disks it used and start Tavern again.")
        }
        return qsTr("Everything stays where it was. Check that the disk is connected and has room, then try again.")
    }

    readonly property var store: backend.settings
    // What the text fields show while they are being typed in, before they
    // are committed; the store keeps the last good value.
    property var prefixIssue: store.commandPrefixIssue
    property var environmentIssue: store.environmentIssue

    function regionName(code) {
        switch (code) {
        case "eu": return qsTr("Europe")
        case "us": return qsTr("Americas")
        case "kr": return qsTr("Asia")
        }
        return code
    }

    function qualityName(quality) {
        switch (quality) {
        case SettingsValues.Low: return qsTr("Low")
        case SettingsValues.Medium: return qsTr("Medium")
        case SettingsValues.High: return qsTr("High")
        }
        return ""
    }

    function frameRateName(limit) {
        // Reading translator.language re-runs the binding on a language change.
        return translator.language, limit === 0 ? qsTr("Game decides")
                                                : qsTr("%1 fps").arg(Number(limit).toLocaleString(Qt.locale(), 'f', 0))
    }

    function issueText(issue) {
        switch (issue.problem) {
        case SettingsIssue.UnbalancedQuote:
            return qsTr("A quote (%1) is opened but never closed.").arg(issue.detail)
        case SettingsIssue.LineBreak:
            return qsTr("The prefix must stay on one line.")
        case SettingsIssue.BadVariableLine:
            return qsTr("Line %1 is not in the form NAME=value.").arg(issue.line)
        case SettingsIssue.BadVariableName:
            return qsTr("Line %1: \"%2\" cannot be a variable name.").arg(issue.line).arg(issue.detail)
        case SettingsIssue.ReservedVariable:
            return qsTr("Line %1: Tavern sets %2 for the game itself.").arg(issue.line).arg(issue.detail)
        case SettingsIssue.DuplicateVariable:
            return qsTr("Line %1: %2 is set twice.").arg(issue.line).arg(issue.detail)
        case SettingsIssue.UnknownChoice:
            return qsTr("That is not one of the choices.")
        }
        return ""
    }

    function illustrationName(id) {
        switch (id) {
        case "fireside": return qsTr("Fireside")
        case "hearth": return qsTr("Hearth")
        case "table": return qsTr("Card table")
        }
        return id
    }

    // The game's own options: a missing name is "the game decides".
    function gameValue(name) {
        const value = page.store.game[name]
        return value === undefined ? -1 : value
    }
    function setGame(name, value) {
        page.store.change(Settings.GameOption, { name: name, value: value < 0 ? null : value })
    }
    function switchChoices() {
        return [{ value: -1, text: qsTr("Game decides") }, { value: 1, text: qsTr("On") }, { value: 0, text: qsTr("Off") }]
    }
    function sizeName(size) {
        if (size === "")
            return qsTr("Game decides")
        const parts = size.split("x")
        return translator.language, qsTr("%1 × %2").arg(Number(parts[0]).toLocaleString(Qt.locale(), 'f', 0))
                                                   .arg(Number(parts[1]).toLocaleString(Qt.locale(), 'f', 0))
    }
    function signatureName(value) {
        switch (value) {
        case -1: return qsTr("Game decides")
        case 0: return qsTr("Never")
        case 1: return qsTr("Rarely")
        case 2: return qsTr("When it fits")
        case 3: return qsTr("Always")
        }
        return ""
    }
    readonly property string appliedAtStart: qsTr("Tavern writes these into the game's own settings each time it starts the game. A change you make in the game's menu stays until you change the same setting here.")

    function focusFirst() {
        flick.contentY = 0
        backButton.forceActiveFocus(Qt.OtherFocusReason)
    }

    // Keeps the control that has the keyboard focus in view, so Tab alone
    // can walk the whole page.
    function reveal(item) {
        if (!item || !page.visible)
            return
        let parent = item
        while (parent && parent !== flick.contentItem)
            parent = parent.parent
        if (!parent)
            return
        const box = item.mapToItem(flick.contentItem, 0, 0, item.width, item.height)
        const margin = 24
        if (box.y - margin < flick.contentY)
            flick.contentY = Math.max(0, box.y - margin)
        else if (box.y + box.height + margin > flick.contentY + flick.height)
            flick.contentY = Math.min(flick.contentHeight - flick.height, box.y + box.height + margin - flick.height)
    }

    // ---- The header stays put while the page scrolls.

    Item {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 88

        // Lined up with the column below, so the page reads as one block.
        RowLayout {
            x: column.x
            width: column.width
            anchors.verticalCenter: parent.verticalCenter
            spacing: 16
            ActionButton {
                id: backButton
                objectName: "backButton"
                text: qsTr("Back")
                iconName: "back"
                toolTipText: qsTr("Shortcut: %1").arg("Esc")
                onClicked: page.back()
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: qsTr("Settings")
                color: Ink.text
                font.pixelSize: 24
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            SaveStatus {
                objectName: "saveStatus"
                store: page.store
            }
        }
        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: Ink.line
            opacity: flick.contentY > 2 ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: 150 } }
        }
    }

    Flickable {
        id: flick
        objectName: "settingsFlick"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        contentWidth: width
        contentHeight: column.implicitHeight + 64
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: column
            x: Math.max(32, (flick.width - width) / 2)
            y: 16
            width: Math.min(680, flick.width - 64)
            spacing: 28

            // ---- When the settings cannot be written

            Notice {
                objectName: "saveFailedNotice"
                Layout.fillWidth: true
                visible: page.store.saveState === Settings.Failed
                title: qsTr("Your last change was not saved.")
                body: qsTr("It applies until Tavern closes. Check that the disk has free space and that the settings folder can be written to, then try again.")
                details: page.store.saveError
                actionText: qsTr("Try again")
                actionIcon: "update"
                onAction: page.store.retrySave()
            }
            Notice {
                objectName: "unreadableNotice"
                Layout.fillWidth: true
                visible: page.store.saveState === Settings.Unreadable
                title: qsTr("Tavern could not read its settings file.")
                body: qsTr("It is using the defaults and leaves the file as it is, in case you want to repair it. Changes you make here apply until Tavern closes.")
                details: page.store.saveError
                actionText: qsTr("Save these settings over it")
                actionIcon: "check"
                onAction: page.store.replaceUnreadable()
            }

            // ---- Game

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("Game")

                SettingRow {
                    divider: false
                    label: qsTr("Region")
                    description: qsTr("The Battle.net region your account plays in.")
                    Segmented {
                        objectName: "regionChoice"
                        current: page.store.region
                        options: page.store.regions.map(code => ({ value: code, text: page.regionName(code) }))
                        onActivated: value => page.store.change(Settings.Region, value)
                    }
                }
                SettingRow {
                    label: qsTr("Game language")
                    description: qsTr("The language of the cards and menus in Hearthstone.")
                    Combo {
                        objectName: "localeChoice"
                        implicitWidth: 236
                        model: page.store.gameLocales.map(code => ({ value: code, text: page.store.localeName(code) }))
                        textRole: "text"
                        valueRole: "value"
                        currentIndex: page.store.gameLocales.indexOf(page.store.gameLocale)
                        onActivated: page.store.change(Settings.GameLocale, currentValue)
                        Accessible.name: qsTr("Game language")
                    }
                }
                SettingRow {
                    label: qsTr("Update before playing")
                    description: qsTr("Look for a new version each time you press Play, and install it first.")
                    Toggle {
                        objectName: "updateBeforePlayingSwitch"
                        checked: page.store.updateBeforePlaying
                        onToggled: page.store.change(Settings.UpdateBeforePlaying, checked)
                        Accessible.name: qsTr("Update before playing")
                    }
                }
                // Said once, here, where someone looking for it finds it.
                SettingRow {
                    objectName: "shopRow"
                    stacked: true
                    label: qsTr("Shop")
                    description: qsTr("The in-game shop is closed in Tavern, also for gold. What you buy in the Battle.net shop shows up in the game.")
                    ActionButton {
                        objectName: "openShopButton"
                        text: qsTr("Open the Battle.net shop")
                        toolTipText: qsTr("Opens the shop in your browser")
                        onClicked: backend.openShop()
                    }
                }
            }

            // ---- While the game runs, its settings wait

            Rectangle {
                objectName: "gameRunningNote"
                Layout.fillWidth: true
                visible: backend.gameState !== Backend.Stopped
                implicitHeight: runningRow.implicitHeight + 24
                radius: Ink.cardRadius
                color: Ink.raised
                border.width: 1
                border.color: Ink.lineStrong
                RowLayout {
                    id: runningRow
                    anchors.fill: parent
                    anchors.margins: 12
                    anchors.leftMargin: 18
                    spacing: 12
                    Icon {
                        Layout.alignment: Qt.AlignTop
                        name: "play"
                        width: 18
                        height: 18
                        color: theme.accentInk
                    }
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: qsTr("Hearthstone is running. Changes to the game's settings below are saved now and reach the game the next time Tavern starts it.")
                        color: Ink.text
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }
                }
            }

            // ---- Where the game is

            SettingsSection {
                objectName: "folderSection"
                Layout.fillWidth: true
                title: qsTr("Game folder")

                SettingRow {
                    divider: false
                    stacked: true
                    label: page.folder.custom ? qsTr("Separate places") : qsTr("Tavern folder")
                    description: page.folder.custom
                                 ? qsTr("Tavern uses the places its settings file names, so it has no one folder to move.")
                                 : qsTr("The game, its own settings, your saved login and the download store are kept here, together.")
                    ColumnLayout {
                        width: parent.width
                        spacing: 12
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 10
                            Icon {
                                name: "folder"
                                width: 20
                                height: 20
                                color: theme.accentInk
                            }
                            Label {
                                objectName: "currentFolder"
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                text: page.folder.current
                                color: Ink.text
                                font.pixelSize: 14
                                font.weight: Font.Medium
                                wrapMode: Text.WrapAnywhere
                            }
                            ActionButton {
                                objectName: "moveFolderButton"
                                visible: !page.folder.custom && !page.folder.moving && !page.folder.temporary
                                         && !page.folder.pendingMove && !page.folder.missing
                                enabled: page.folder.moveAllowed
                                text: qsTr("Move…")
                                iconName: "folder"
                                onClicked: page.pickFolder()
                            }
                        }
                        Label {
                            objectName: "moveNotNow"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: !page.folder.custom && !page.folder.moving && !page.folder.moveAllowed && !page.folder.temporary
                                     && !page.folder.pendingMove && !page.folder.missing
                            text: qsTr("The folder can be moved while the game is closed and nothing is being installed or checked.")
                            color: Ink.faint
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }

                        Notice {
                            objectName: "settingsPendingMove"
                            Layout.fillWidth: true
                            visible: page.folder.pendingMove
                            title: qsTr("The folder move is not finished")
                            body: qsTr("Tavern finishes it by itself once it can reach %1 again. No other move can start until then.").arg(page.folder.pendingWaitingFor)
                            details: page.folder.pendingDetail
                            actionText: qsTr("Stop waiting…")
                            actionIcon: "cancel"
                            onAction: page.forgetMove()
                        }
                        Label {
                            objectName: "settingsMissingFolder"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: page.folder.missing
                            text: qsTr("This folder is not there, or another folder has taken its place. The main page lets you find it or start over.")
                            color: Ink.warning
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }

                        Label {
                            objectName: "moveTemporary"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: !page.folder.custom && page.folder.temporary
                            text: qsTr("This window uses a folder given with --folder for this run only, not the saved Tavern folder. Start Tavern without --folder to move the Tavern folder.")
                            color: Ink.faint
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }

                        // A place looked at for the move.
                        ColumnLayout {
                            objectName: "moveTarget"
                            Layout.fillWidth: true
                            spacing: 10
                            visible: page.folder.purpose === FolderState.Move && page.folder.candidate !== "" && !page.folder.moving
                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                text: qsTr("Move to %1").arg(page.folder.candidate)
                                color: Ink.text
                                font.pixelSize: 14
                                wrapMode: Text.WrapAnywhere
                            }
                            Label {
                                objectName: "moveStays"
                                textFormat: Text.PlainText
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                visible: text !== "" && page.folder.checkState !== FolderState.Refused
                                text: page.keptSentence(page.folder.kept, page.folder.current, false)
                                color: Ink.muted
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                            Label {
                                objectName: "moveSpace"
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                visible: page.folder.checkState !== FolderState.Refused
                                text: page.moveSpaceLine()
                                color: Ink.muted
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                            FolderCheckPanel {
                                objectName: "moveCheck"
                                Layout.fillWidth: true
                                finding: page.folder.finding
                                warning: page.folder.warning
                                realPath: page.folder.realPath
                                freeBytes: page.folder.freeBytes
                                neededBytes: page.folder.neededBytes
                                downloadBytes: page.folder.downloadBytes
                                suggestion: page.folder.suggestion
                                onUseReal: page.folder.consider(page.folder.realPath, FolderState.Move)
                                onUseSuggestion: page.folder.useSuggestion()
                            }
                            Flow {
                                Layout.fillWidth: true
                                spacing: 8
                                ActionButton {
                                    objectName: "moveHereButton"
                                    visible: page.folder.checkState === FolderState.Ready
                                    enabled: page.folder.moveAllowed
                                    text: qsTr("Move here")
                                    iconName: "check"
                                    tone: theme.accentInk
                                    onClicked: page.folder.move()
                                }
                                ActionButton {
                                    objectName: "moveForgetButton"
                                    text: qsTr("Cancel")
                                    iconName: "cancel"
                                    onClicked: page.folder.forget()
                                }
                            }
                        }

                        MoveProgressBlock {
                            objectName: "moveProgress"
                            Layout.fillWidth: true
                            visible: page.folder.moving && !page.folder.firstRun
                        }
                        Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: page.folder.moving && !page.folder.firstRun && page.folder.moveCopies
                            text: qsTr("The old folder stays complete until the copy is checked.")
                            color: Ink.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                        ActionButton {
                            objectName: "moveCancelButton"
                            visible: page.folder.moving && !page.folder.firstRun && page.folder.moveCopies
                                     && (page.folder.moveStage === FolderState.Copying || page.folder.moveStage === FolderState.Comparing)
                            text: qsTr("Cancel the move")
                            iconName: "cancel"
                            onClicked: page.folder.cancelMove()
                        }
                        Label {
                            objectName: "moveDone"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: page.folder.moved && !page.folder.moving
                            text: page.folder.movedKept.length > 0 ? qsTr("Moved. Tavern's files are now in %1.").arg(page.folder.current)
                                                                   : qsTr("Moved. Everything is now in %1.").arg(page.folder.current)
                            color: Ink.text
                            font.pixelSize: 13
                            wrapMode: Text.Wrap
                        }
                        Label {
                            objectName: "moveDoneStays"
                            textFormat: Text.PlainText
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: page.folder.moved && !page.folder.moving && text !== ""
                            text: page.keptSentence(page.folder.movedKept, page.folder.movedFrom, true)
                            color: Ink.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                        Label {
                            objectName: "moveKept"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: page.folder.moved && !page.folder.moving && page.folder.movedNote !== ""
                            text: qsTr("Some files stayed in the old folder, because they changed or appeared after the copy was checked. The new folder has them as they were when copied:")
                            color: Ink.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                        Label {
                            objectName: "moveKeptDetail"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: page.folder.moved && !page.folder.moving && page.folder.movedNote !== ""
                            text: page.folder.movedNote
                            color: Ink.faint
                            font.pixelSize: 11
                            wrapMode: Text.WrapAnywhere
                        }
                        ErrorPanel {
                            objectName: "moveError"
                            Layout.fillWidth: true
                            visible: page.folder.failure !== "" && !page.folder.firstRun && !page.folder.moving
                            title: qsTr("The folder was not moved.")
                            message: page.folder.failureDetail
                            advice: page.moveAdvice()
                            onDismissed: page.folder.dismissFailure()
                        }
                    }
                }
            }

            // ---- Display

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("Display")
                description: qsTr("How the game's window opens. Tavern hands this to the game when it starts it.")

                SettingRow {
                    divider: false
                    label: qsTr("Screen")
                    description: qsTr("Game decides opens it the way it was last time.")
                    Segmented {
                        objectName: "screenModeChoice"
                        current: page.store.screenMode
                        options: [{ value: SettingsValues.Game, text: qsTr("Game decides") },
                                  { value: SettingsValues.Window, text: qsTr("Window") },
                                  { value: SettingsValues.Fullscreen, text: qsTr("Full screen") }]
                        onActivated: value => page.store.change(Settings.ScreenMode, value)
                    }
                }
                SettingRow {
                    label: qsTr("Size")
                    description: qsTr("In a window, its size; on the full screen, the resolution the game draws at.")
                    Combo {
                        objectName: "windowSizeChoice"
                        implicitWidth: 236
                        model: [""].concat(page.store.windowSizes).map(size => ({ value: size, text: page.sizeName(size) }))
                        textRole: "text"
                        valueRole: "value"
                        currentIndex: [""].concat(page.store.windowSizes).indexOf(page.store.windowSize)
                        onActivated: page.store.change(Settings.WindowSize, currentValue)
                        Accessible.name: qsTr("Size")
                    }
                }
            }

            // ---- Graphics

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("Graphics")
                description: page.appliedAtStart

                SettingRow {
                    divider: false
                    label: qsTr("Quality")
                    description: qsTr("Low is the setting known to look right on Linux.")
                    Segmented {
                        objectName: "qualityChoice"
                        current: page.store.graphicsQuality
                        options: [SettingsValues.Low, SettingsValues.Medium, SettingsValues.High].map(
                                     quality => ({ value: quality, text: page.qualityName(quality) }))
                        onActivated: value => page.store.change(Settings.GraphicsQuality, value)
                    }
                }
                RowLayout {
                    objectName: "qualityWarning"
                    Layout.fillWidth: true
                    Layout.leftMargin: 20
                    Layout.rightMargin: 20
                    Layout.bottomMargin: 16
                    visible: page.store.graphicsQuality !== SettingsValues.Low
                    spacing: 10
                    Icon {
                        Layout.alignment: Qt.AlignTop
                        name: "warning"
                        width: 18
                        height: 18
                        color: Ink.warning
                    }
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: qsTr("Above Low, some game boards may not be drawn correctly on Linux. If a board looks wrong, go back to Low.")
                        color: Ink.warning
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                }
                SettingRow {
                    label: qsTr("Frame rate limit")
                    description: backend.frameRateLimitSupported ? qsTr("A lower limit keeps the computer cooler and quieter.")
                                                                 : qsTr("Tavern cannot set this for the game yet.")
                    Combo {
                        objectName: "frameRateChoice"
                        enabled: backend.frameRateLimitSupported
                        implicitWidth: 236
                        model: page.store.frameRateLimits.map(limit => ({ value: limit, text: page.frameRateName(limit) }))
                        textRole: "text"
                        valueRole: "value"
                        currentIndex: page.store.frameRateLimits.indexOf(page.store.frameRateLimit)
                        onActivated: page.store.change(Settings.FrameRateLimit, currentValue)
                        Accessible.name: qsTr("Frame rate limit")
                    }
                }
                SettingRow {
                    label: qsTr("Vertical sync")
                    description: backend.vsyncSupported ? qsTr("Wait for the screen to finish a frame. Prevents tearing.")
                                                        : qsTr("Tavern cannot set this for the game yet.")
                    Toggle {
                        objectName: "vsyncSwitch"
                        enabled: backend.vsyncSupported
                        checked: page.store.vsync
                        onToggled: page.store.change(Settings.VSync, checked)
                        Accessible.name: qsTr("Vertical sync")
                    }
                }
            }

            // ---- Sound

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("Sound")
                description: page.appliedAtStart

                SettingRow {
                    divider: false
                    label: qsTr("Volume")
                    description: qsTr("Everything the game plays. To mute the game, set it to 0: the game turns its own sound switch back on every time it starts.")
                    VolumeSlider {
                        objectName: "soundVolume"
                        name: qsTr("Volume")
                        value: page.gameValue("soundVolume")
                        onChanged: value => page.setGame("soundVolume", value)
                        onCleared: page.setGame("soundVolume", -1)
                    }
                }
                SettingRow {
                    label: qsTr("Music")
                    description: qsTr("The music of menus and matches.")
                    VolumeSlider {
                        objectName: "musicVolume"
                        name: qsTr("Music")
                        value: page.gameValue("musicVolume")
                        onChanged: value => page.setGame("musicVolume", value)
                        onCleared: page.setGame("musicVolume", -1)
                    }
                }
                SettingRow {
                    label: qsTr("Effects")
                    description: qsTr("Cards, attacks and everything else that happens on the board.")
                    VolumeSlider {
                        objectName: "effectsVolume"
                        name: qsTr("Effects")
                        value: page.gameValue("effectsVolume")
                        onChanged: value => page.setGame("effectsVolume", value)
                        onCleared: page.setGame("effectsVolume", -1)
                    }
                }
                SettingRow {
                    label: qsTr("Voices")
                    description: qsTr("Heroes, minions and the innkeeper speaking.")
                    VolumeSlider {
                        objectName: "dialogueVolume"
                        name: qsTr("Voices")
                        value: page.gameValue("dialogueVolume")
                        onChanged: value => page.setGame("dialogueVolume", value)
                        onCleared: page.setGame("dialogueVolume", -1)
                    }
                }
                SettingRow {
                    label: qsTr("Ambience")
                    description: qsTr("The sounds around each board.")
                    VolumeSlider {
                        objectName: "ambienceVolume"
                        name: qsTr("Ambience")
                        value: page.gameValue("ambienceVolume")
                        onChanged: value => page.setGame("ambienceVolume", value)
                        onCleared: page.setGame("ambienceVolume", -1)
                    }
                }
                SettingRow {
                    label: qsTr("Mono sound")
                    description: qsTr("The same sound from every speaker.")
                    Segmented {
                        objectName: "monoSoundChoice"
                        current: page.gameValue("monoSound")
                        options: page.switchChoices()
                        onActivated: value => page.setGame("monoSound", value)
                    }
                }
                SettingRow {
                    label: qsTr("Sound in the background")
                    description: qsTr("Keep playing sound while another window is in front of the game.")
                    Segmented {
                        objectName: "backgroundSoundChoice"
                        current: page.gameValue("backgroundSound")
                        options: page.switchChoices()
                        onActivated: value => page.setGame("backgroundSound", value)
                    }
                }
            }

            // ---- Gameplay

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("Gameplay")
                description: page.appliedAtStart

                SettingRow {
                    divider: false
                    label: qsTr("Screen shake")
                    description: qsTr("Let big attacks shake the board.")
                    Segmented {
                        objectName: "screenShakeChoice"
                        current: page.gameValue("screenShake")
                        options: page.switchChoices()
                        onActivated: value => page.setGame("screenShake", value)
                    }
                }
                SettingRow {
                    label: qsTr("Streamer mode")
                    description: qsTr("Hide other players' names in the game, for streaming or recording.")
                    Segmented {
                        objectName: "streamerModeChoice"
                        current: page.gameValue("streamerMode")
                        options: page.switchChoices()
                        onActivated: value => page.setGame("streamerMode", value)
                    }
                }
                SettingRow {
                    label: qsTr("Signature card text")
                    description: qsTr("When Signature cards show their text over the art.")
                    Combo {
                        objectName: "signatureTextChoice"
                        implicitWidth: 236
                        model: [-1, 0, 1, 2, 3].map(value => ({ value: value, text: page.signatureName(value) }))
                        textRole: "text"
                        valueRole: "value"
                        currentIndex: [-1, 0, 1, 2, 3].indexOf(page.gameValue("signatureText"))
                        onActivated: page.setGame("signatureText", currentValue)
                        Accessible.name: qsTr("Signature card text")
                    }
                }
                SettingRow {
                    label: qsTr("Play story scenes by themselves")
                    description: qsTr("Story dialogue moves on without waiting for a click.")
                    Segmented {
                        objectName: "narrativeAutoplayChoice"
                        current: page.gameValue("narrativeAutoplay")
                        options: page.switchChoices()
                        onActivated: value => page.setGame("narrativeAutoplay", value)
                    }
                }
            }

            // ---- Starting the game

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("Starting the game")

                SettingRow {
                    divider: false
                    stacked: true
                    label: qsTr("Command before the game")
                    description: qsTr("Runs the game through another program, such as gamescope or mangohud. Leave it empty to start the game directly.")
                    ColumnLayout {
                        width: parent.width
                        spacing: 6
                        TextBox {
                            id: prefixField
                            objectName: "commandPrefixField"
                            Layout.fillWidth: true
                            text: page.store.commandPrefix
                            placeholderText: qsTr("For example: %1").arg("gamescope -f --")
                            problem: !page.prefixIssue.ok
                            Accessible.name: qsTr("Command before the game")
                            onTextEdited: page.prefixIssue = page.store.check(Settings.CommandPrefix, text)
                            onEditingFinished: page.prefixIssue = page.store.change(Settings.CommandPrefix, text)
                        }
                        Label {
                            objectName: "commandPrefixProblem"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: !page.prefixIssue.ok
                            text: page.issueText(page.prefixIssue) + " " + qsTr("Not saved until it is fixed.")
                            color: Ink.dangerInk
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                    }
                }
                SettingRow {
                    stacked: true
                    label: qsTr("Environment variables")
                    description: qsTr("Added to the game's environment, one NAME=value per line. Lines starting with # are skipped.")
                    ColumnLayout {
                        width: parent.width
                        spacing: 6
                        TextBlock {
                            id: environmentField
                            objectName: "environmentField"
                            Layout.fillWidth: true
                            text: page.store.environment
                            placeholderText: "DXVK_HUD=fps\nMESA_VK_WSI_PRESENT_MODE=mailbox"
                            problem: !page.environmentIssue.ok
                            Accessible.name: qsTr("Environment variables")
                            onTextChanged: if (activeFocus) page.environmentIssue = page.store.check(Settings.Environment, text)
                            onEditingFinished: page.environmentIssue = page.store.change(Settings.Environment, text)
                        }
                        Label {
                            objectName: "environmentProblem"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            visible: !page.environmentIssue.ok
                            text: page.issueText(page.environmentIssue) + " " + qsTr("Not saved until it is fixed.")
                            color: Ink.dangerInk
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                    }
                }
                SettingRow {
                    label: qsTr("Close Tavern when the game starts")
                    description: qsTr("Tavern is not needed while you play.")
                    Toggle {
                        objectName: "closeOnLaunchSwitch"
                        checked: page.store.closeOnLaunch
                        onToggled: page.store.change(Settings.CloseOnLaunch, checked)
                        Accessible.name: qsTr("Close Tavern when the game starts")
                    }
                }
            }

            // ---- The game's logs, for when something goes wrong in a match

            SettingsSection {
                objectName: "gameLogsSection"
                Layout.fillWidth: true
                title: qsTr("Game logs")

                SettingRow {
                    divider: false
                    label: qsTr("Detailed network log")
                    description: backend.netLog === Backend.Foreign
                                 ? qsTr("The game already has its own logging setup, so Tavern leaves it as it is.")
                                 : qsTr("Helps find out why a match did not resume after a lost connection. It takes effect the next time the game starts.")
                    Toggle {
                        objectName: "netLogSwitch"
                        checked: backend.netLog === Backend.On
                        enabled: backend.netLogChangeable
                        // The backend says how it ended; the switch follows it.
                        onToggled: {
                            backend.setNetLog(checked)
                            checked = Qt.binding(() => backend.netLog === Backend.On)
                        }
                        Accessible.name: qsTr("Detailed network log")
                    }
                }
                SettingRow {
                    stacked: true
                    label: qsTr("Where the logs are")
                    description: qsTr("Tavern keeps the game's log of each of your last five games here.")
                    RowLayout {
                        width: parent.width
                        spacing: 10
                        Icon {
                            name: "folder"
                            width: 20
                            height: 20
                            color: theme.accentInk
                        }
                        Label {
                            objectName: "logsFolder"
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            text: backend.logsFolder !== "" ? backend.logsFolderShown : qsTr("Not known yet")
                            color: Ink.text
                            font.pixelSize: 14
                            font.weight: Font.Medium
                            wrapMode: Text.WrapAnywhere
                        }
                        ActionButton {
                            objectName: "openLogsButton"
                            enabled: backend.logsFolder !== "" && !page.folder.moving
                            text: qsTr("Open folder")
                            iconName: "folder"
                            toolTipText: qsTr("Opens the folder in your file manager")
                            onClicked: backend.openLogsFolder()
                        }
                    }
                }
            }

            // ---- Battle.net login

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("Battle.net login")

                SettingRow {
                    divider: false
                    label: qsTr("Match the login page to Tavern")
                    description: qsTr("Gives Blizzard's login page Tavern's dark ground and font, and hides the game logo and the footer around the form. The form itself is never changed. Turn it off if the page ever looks wrong.")
                    Toggle {
                        objectName: "loginPageStyleSwitch"
                        checked: page.store.loginPageStyle
                        onToggled: page.store.change(Settings.LoginPageStyle, checked)
                        Accessible.name: qsTr("Match the login page to Tavern")
                    }
                }
            }

            // ---- Appearance

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("Appearance")

                SettingRow {
                    divider: false
                    stacked: true
                    label: qsTr("Picture")
                    description: qsTr("The painting beside the main window's text.")
                    Flow {
                        width: parent.width
                        spacing: 12
                        Repeater {
                            model: page.store.illustrations
                            delegate: IllustrationCard {
                                required property string modelData
                                objectName: "illustration-" + modelData
                                source: Illustrations.entry(modelData).source
                                text: page.illustrationName(modelData)
                                selected: page.store.illustration === modelData
                                onClicked: page.store.change(Settings.Illustration, modelData)
                            }
                        }
                    }
                }
                SettingRow {
                    label: qsTr("Firelight")
                    description: qsTr("Let the fire in the picture flicker gently. It rests while you play.")
                    Toggle {
                        objectName: "firelightSwitch"
                        checked: page.store.firelight
                        onToggled: page.store.change(Settings.Firelight, checked)
                        Accessible.name: qsTr("Firelight")
                    }
                }
            }

            // ---- About

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("About")

                ColumnLayout {
                    objectName: "aboutBlock"
                    Layout.fillWidth: true
                    Layout.margins: 20
                    spacing: 6
                    RowLayout {
                        spacing: 12
                        AppMark { implicitWidth: 32; implicitHeight: 32 }
                        Label {
                            text: qsTr("Tavern %1").arg(backend.tavernVersion)
                            color: Ink.text
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.topMargin: 6
                        horizontalAlignment: Text.AlignLeft
                        text: qsTr("Installs, updates and starts Hearthstone on Linux.")
                        color: Ink.text
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: qsTr("Unofficial. Not affiliated with or endorsed by Blizzard Entertainment. Hearthstone and Battle.net are trademarks of Blizzard Entertainment.")
                        color: Ink.muted
                        font.pixelSize: 12
                        lineHeight: 1.1
                        wrapMode: Text.Wrap
                    }
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: qsTr("Free software under the GNU General Public License, version 3 or later.")
                        color: Ink.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                }
                // New versions of Tavern: a Tavern started from an AppImage
                // or installed as a system package looks for them; one built
                // from the sources does not, so it only says how it is
                // updated.
                SettingRow {
                    objectName: "tavernReleaseRow"
                    visible: backend.tavernReleaseChecks
                    label: qsTr("Tell me when a new version of Tavern is out")
                    description: qsTr("Once a day Tavern asks the project's page on GitHub for its newest version.")
                    Toggle {
                        objectName: "tavernReleaseSwitch"
                        checked: page.store.tavernReleaseNotice
                        onToggled: page.store.change(Settings.TavernReleaseNotice, checked)
                        Accessible.name: qsTr("Tell me when a new version of Tavern is out")
                    }
                }
                // "Check for Tavern updates": asks right away, also with the
                // switch above off, and says the answer in one sentence. A
                // newer version then shows in the row below and in the
                // notice on the main page, as when the daily check finds
                // it; nothing is downloaded until its button is pressed. A
                // second press within a minute gives the same answer
                // without asking again (src/releasecheck).
                SettingRow {
                    id: tavernCheckRow
                    objectName: "tavernCheckRow"
                    readonly property bool checking: backend.tavernCheck === Backend.Asking
                    visible: backend.tavernReleaseChecks
                    label: {
                        switch (backend.tavernCheck) {
                        case Backend.Asking:
                            return qsTr("Looking for a new version…")
                        case Backend.Newer:
                            return qsTr("A new version is out: Tavern %1.").arg(backend.tavernCheckVersion)
                        case Backend.Newest:
                            return qsTr("You have the newest Tavern.")
                        case Backend.Failed:
                            return qsTr("Tavern could not check for a new version. Try again later.")
                        }
                        return qsTr("Is there a new version?")
                    }
                    description: backend.tavernCheck === Backend.Idle
                                 ? qsTr("Tavern asks GitHub right away, also when the daily check is off.") : ""
                    ActionButton {
                        objectName: "tavernCheckButton"
                        enabled: !tavernCheckRow.checking
                        text: tavernCheckRow.checking ? qsTr("Checking…") : qsTr("Check for Tavern updates")
                        iconName: "update"
                        Accessible.name: qsTr("Check for Tavern updates")
                        Accessible.description: tavernCheckRow.label
                        onClicked: backend.checkTavernNow()
                    }
                }
                SettingRow {
                    objectName: "tavernReleasePackageRow"
                    visible: !backend.tavernReleaseChecks
                    label: qsTr("New versions of Tavern")
                    description: qsTr("This Tavern was built from source code and does not look for new versions.")
                }
                // A newer Tavern, and updating to it.
                TavernUpdateRow {}
                // How this Tavern is installed; installing or removing it.
                ThisTavernRow {
                    onRemoveAsked: removeTavernDialog.open()
                }
            }
        }
    }

    RemoveTavernDialog {
        id: removeTavernDialog
        objectName: "removeTavernDialog"
    }
}
