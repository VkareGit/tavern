// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Every keyboard shortcut of the window, for those who like the keyboard;
// opened from the small ? button or with ?. Main.qml hands in the list it
// binds, so the overlay cannot drift from the real keys.
Popup {
    id: overlay
    objectName: "shortcutOverlay"
    property var entries: []

    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(500, parent ? parent.width - 48 : 500)
    padding: 28
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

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
        spacing: 18
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: qsTr("Keyboard shortcuts")
                color: Ink.text
                font.pixelSize: 18
                font.weight: Font.DemiBold
            }
            IconButton {
                objectName: "closeShortcutsButton"
                implicitWidth: 32
                implicitHeight: 32
                iconName: "cancel"
                toolTipText: qsTr("Close (Esc)")
                onClicked: overlay.close()
            }
        }
        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 20
            rowSpacing: 9
            Repeater {
                model: overlay.entries
                delegate: Item {
                    required property var modelData
                    Layout.row: modelData.row
                    Layout.column: 0
                    Layout.preferredWidth: 128
                    implicitHeight: 24
                    Row {
                        spacing: 4
                        anchors.verticalCenter: parent.verticalCenter
                        Repeater {
                            model: modelData.keys
                            delegate: KeyCap {
                                required property string modelData
                                text: modelData
                            }
                        }
                    }
                }
            }
            Repeater {
                model: overlay.entries
                delegate: Label {
                    required property var modelData
                    Layout.row: modelData.row
                    Layout.column: 1
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: modelData.label
                    color: Ink.text
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
            }
        }
    }
}
