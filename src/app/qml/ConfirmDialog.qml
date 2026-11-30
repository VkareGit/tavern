// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// A question before a step that cannot be taken back (forgetting an
// unfinished move, starting over with a new folder): what happens, what
// stays where in the engine's own words, and two buttons. Shaped like the
// quit dialog. The focus starts on the safe button; Esc closes it.
Popup {
    id: dialog
    property string title
    property string body
    // The engine's words (paths), shown in a block of their own.
    property string details
    property string confirmText
    property string cancelText: qsTr("Cancel")
    signal confirmed()

    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(500, parent ? parent.width - 48 : 500)
    padding: 28
    closePolicy: Popup.CloseOnEscape
    onOpened: cancelButton.forceActiveFocus()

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
            text: dialog.title
            color: Ink.text
            font.pixelSize: 18
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Label {
            objectName: dialog.objectName + "Body"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: dialog.body
            color: Ink.muted
            font.pixelSize: 14
            lineHeight: 1.1
            wrapMode: Text.Wrap
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 4
            visible: dialog.details !== ""
            implicitHeight: detailsText.implicitHeight + 20
            radius: Ink.fieldRadius
            color: Qt.rgba(0, 0, 0, 0.35)
            TextEdit {
                id: detailsText
                objectName: dialog.objectName + "Details"
                anchors.fill: parent
                anchors.margins: 10
                text: dialog.details
                readOnly: true
                selectByMouse: true
                color: Ink.muted
                font.family: "monospace"
                font.pixelSize: 12
                wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
            }
        }
        Flow {
            Layout.topMargin: 16
            Layout.fillWidth: true
            spacing: 10
            ActionButton {
                id: cancelButton
                objectName: dialog.objectName + "Cancel"
                implicitHeight: 46
                text: dialog.cancelText
                toolTipText: qsTr("Shortcut: %1").arg("Esc")
                onClicked: dialog.close()
            }
            PrimaryButton {
                objectName: dialog.objectName + "Confirm"
                implicitHeight: 46
                tonal: true
                text: dialog.confirmText
                onClicked: {
                    dialog.close()
                    dialog.confirmed()
                }
            }
        }
    }
}
