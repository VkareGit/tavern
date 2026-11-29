import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Tavern

// Everything outside the game, on one page inside the main window (task 39).
// Every change goes straight to the backend's settings, which check it,
// apply it and write it; this page shows what came back: "Saved", a field
// that was refused and why, or a write that failed. Every control is a
// focusable Qt Quick control, so the mouse alone and the keyboard alone
// (Tab, Space, arrows in lists) reach all of them.
Item {
    id: page
    objectName: "settingsPage"
    signal back()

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
            }

            // ---- Graphics

            SettingsSection {
                Layout.fillWidth: true
                title: qsTr("Graphics")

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
                        text: qsTr("Released under the MIT License.")
                        color: Ink.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
    }
}
