import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A secondary action: plain text with its key beside it, out of the way of
// the main action until the pointer or the keyboard focus reaches it.
Button {
    id: control
    property string keys
    property bool isActionButton: true

    implicitHeight: 34
    leftPadding: 10
    rightPadding: 10
    font.pixelSize: 13

    contentItem: Item {
        implicitWidth: row.implicitWidth
        implicitHeight: row.implicitHeight
        Row {
            id: row
            anchors.centerIn: parent
            spacing: 8
            Label {
                anchors.verticalCenter: parent.verticalCenter
                text: control.text
                font: control.font
                color: control.hovered || control.activeFocus ? Ink.text : Ink.muted
            }
            KeyCap {
                anchors.verticalCenter: parent.verticalCenter
                visible: control.keys !== ""
                text: control.keys
            }
        }
    }

    background: Rectangle {
        implicitHeight: 34
        radius: Math.min(4, theme.radius)
        color: control.down ? Ink.line : control.hovered ? Ink.raised : "transparent"
        border.width: control.activeFocus ? 2 : 0
        border.color: theme.accent
    }
}
