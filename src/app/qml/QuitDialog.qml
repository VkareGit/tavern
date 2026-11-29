import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Asked before quitting while an install, a verify or the game is running.
// Enter or Q quits, Esc stays.
Popup {
    id: dialog
    objectName: "quitDialog"
    property string body
    signal confirmed()

    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(440, parent ? parent.width - 48 : 440)
    padding: 28
    closePolicy: Popup.CloseOnEscape
    Material.roundedScale: theme.radius
    onOpened: quitButton.forceActiveFocus()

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
        spacing: 12
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Quit Tavern?")
            color: Ink.text
            font.pixelSize: 17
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
            wrapMode: Text.Wrap
        }
        RowLayout {
            Layout.topMargin: 14
            Layout.fillWidth: true
            spacing: 12
            PrimaryButton {
                id: quitButton
                objectName: "confirmQuitButton"
                text: qsTr("Quit")
                keys: "Enter"
                onClicked: dialog.confirmed()
            }
            QuietButton {
                objectName: "stayButton"
                text: qsTr("Stay")
                keys: "Esc"
                onClicked: dialog.close()
            }
            Item { Layout.fillWidth: true }
        }
    }
}
