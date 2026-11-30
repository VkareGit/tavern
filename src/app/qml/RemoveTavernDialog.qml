// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Tavern

// "Remove Tavern from this computer…": one question with two clear
// answers, keeping the game or removing it too, and Cancel; then the same
// card says it is working, and when Tavern is gone says so and closes the
// window. Shaped like ConfirmDialog; the focus starts on Cancel and Esc
// closes it while nothing has started.
Popup {
    id: dialog
    readonly property var self: backend.thisTavern
    readonly property bool removing: self.work === ThisTavern.Removing || self.work === ThisTavern.RemovingWithGame
    readonly property bool working: removing && self.stage === ThisTavern.Working
    readonly property bool done: removing && self.stage === ThisTavern.Done
    readonly property bool failed: removing && self.stage === ThisTavern.Failed

    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(520, parent ? parent.width - 48 : 520)
    padding: 28
    closePolicy: working || done ? Popup.NoAutoClose : Popup.CloseOnEscape
    onOpened: cancelButton.forceActiveFocus()
    onClosed: if (failed) self.dismiss()

    // Gone from the computer: the window closes a moment after saying so.
    Timer {
        id: closeTimer
        interval: 4000
        onTriggered: Qt.quit()
    }
    Connections {
        target: dialog.self
        function onRemovedFromComputer() {
            if (!dialog.opened)
                dialog.open()
            closeTimer.start()
        }
    }

    background: Rectangle {
        color: Ink.raised
        radius: 22
        border.width: 1
        border.color: Ink.line
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.6) }

    contentItem: ColumnLayout {
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 10
        Label {
            objectName: "removeTavernTitle"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: dialog.done ? qsTr("Tavern is removed from this computer")
                : dialog.working ? qsTr("Removing Tavern…")
                : dialog.failed ? qsTr("Tavern could not be removed completely")
                : qsTr("Remove Tavern from this computer?")
            color: Ink.text
            font.pixelSize: 18
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "removeTavernBody"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: dialog.done ? (dialog.self.work === ThisTavern.RemovingWithGame
                                 ? qsTr("Tavern, the game and Tavern's settings are gone. Your own files in the Tavern folder stay. This window closes now.")
                                 : qsTr("The game, your login and your settings stay, so a Tavern you install later finds them. This window closes now."))
                : dialog.working ? qsTr("This takes a moment.")
                : dialog.failed ? qsTr("What could be removed is gone; the rest stays as it is.")
                : qsTr("Tavern leaves your applications, with its icon and the copy kept in %1. You can keep the game, so a Tavern you install later finds it, or remove the game too.")
                      .arg(dialog.self.installedPath)
            color: Ink.muted
            font.pixelSize: 14
            lineHeight: 1.1
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "removeTavernLeftAlone"
            Layout.fillWidth: true
            visible: dialog.done && dialog.self.leftAlone.length > 0
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Left as they were, because Tavern did not write them: %1").arg(dialog.self.leftAlone.join(", "))
            color: Ink.faint
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        BusyIndicator {
            Layout.topMargin: 8
            visible: dialog.working
            running: visible
            implicitWidth: 36
            implicitHeight: 36
        }
        ErrorPanel {
            objectName: "removeTavernError"
            Layout.fillWidth: true
            Layout.topMargin: 6
            visible: dialog.failed
            title: qsTr("Tavern is still installed.")
            message: dialog.self.failureDetail
            advice: qsTr("Close the game and wait for downloads to finish, then try again.")
            onDismissed: dialog.close()
        }
        Flow {
            Layout.topMargin: 16
            Layout.fillWidth: true
            spacing: 10
            visible: !dialog.working
            PrimaryButton {
                objectName: "removeTavernKeepGame"
                visible: !dialog.done
                implicitHeight: 46
                tonal: true
                text: qsTr("Remove Tavern, keep the game")
                onClicked: dialog.self.remove(false)
            }
            ActionButton {
                objectName: "removeTavernWithGame"
                visible: !dialog.done
                implicitHeight: 46
                tone: Ink.dangerInk
                text: qsTr("Remove Tavern and the game")
                onClicked: dialog.self.remove(true)
            }
            ActionButton {
                id: cancelButton
                objectName: "removeTavernCancel"
                implicitHeight: 46
                text: dialog.done ? qsTr("Close Tavern") : qsTr("Cancel")
                toolTipText: dialog.done ? "" : qsTr("Shortcut: %1").arg("Esc")
                onClicked: dialog.done ? Qt.quit() : dialog.close()
            }
        }
    }
}
