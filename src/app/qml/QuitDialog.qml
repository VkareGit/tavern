// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Asked before quitting while an install, a verify or the game is running.
// The focus starts on Quit (Enter quits); Esc or Stay keeps Tavern open.
Popup {
    id: dialog
    objectName: "quitDialog"
    property string body
    signal confirmed()

    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(460, parent ? parent.width - 48 : 460)
    padding: 28
    closePolicy: Popup.CloseOnEscape
    onOpened: quitButton.forceActiveFocus()

    background: Rectangle {
        color: Ink.raised
        radius: 22
        border.width: 1
        border.color: Ink.line
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.6) }

    contentItem: ColumnLayout {
        // Popups live in the window's overlay, outside the mirrored root.
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 10
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Quit Tavern?")
            color: Ink.text
            font.pixelSize: 18
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "quitBody"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: dialog.body
            color: Ink.muted
            font.pixelSize: 14
            lineHeight: 1.1
            wrapMode: Text.Wrap
        }
        Flow {
            Layout.topMargin: 16
            Layout.fillWidth: true
            spacing: 10
            PrimaryButton {
                id: quitButton
                objectName: "confirmQuitButton"
                implicitHeight: 46
                text: qsTr("Quit")
                onClicked: dialog.confirmed()
            }
            ActionButton {
                objectName: "stayButton"
                implicitHeight: 46
                text: qsTr("Stay")
                toolTipText: qsTr("Shortcut: %1").arg("Esc")
                onClicked: dialog.close()
            }
        }
    }
}
