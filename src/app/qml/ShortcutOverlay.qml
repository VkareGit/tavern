import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Every shortcut of the window, opened and closed with ? (Omarchy's
// convention). Main.qml hands in the list it binds, so the overlay cannot
// drift from the real keys.
Popup {
    id: overlay
    objectName: "shortcutOverlay"
    property var entries: []

    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(460, parent ? parent.width - 48 : 460)
    padding: 28
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    Material.roundedScale: theme.radius

    background: Rectangle {
        color: Ink.raised
        radius: theme.radius
        border.width: 1
        border.color: Ink.line
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }

    contentItem: ColumnLayout {
        // Popups live in the window's overlay, outside the mirrored root.
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 18
        Label {
            text: qsTr("Keyboard shortcuts")
            color: Ink.text
            font.pixelSize: 17
            font.weight: Font.DemiBold
        }
        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 20
            rowSpacing: 10
            Repeater {
                model: overlay.entries
                delegate: Item {
                    required property var modelData
                    Layout.row: modelData.row
                    Layout.column: 0
                    Layout.preferredWidth: 112
                    implicitHeight: 22
                    Row {
                        spacing: 4
                        anchors.verticalCenter: parent.verticalCenter
                        Repeater {
                            model: modelData.keys
                            delegate: KeyCap {
                                required property string modelData
                                text: modelData
                                tone: Ink.muted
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
