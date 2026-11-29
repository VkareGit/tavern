// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A folder in a soft card: a small heading, the path as a person reads it,
// a line about room, and the button that opens the system's folder picker.
Rectangle {
    id: card
    property string heading
    property string path
    property string note
    property string spaceLine
    property bool busy: false
    property string buttonText
    property bool buttonVisible: true
    signal choose()

    implicitHeight: column.implicitHeight + 32
    radius: Ink.cardRadius
    color: Ink.glass
    border.width: 1
    border.color: Ink.line

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 16
        anchors.leftMargin: 18
        anchors.rightMargin: 18
        spacing: 6

        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: card.heading
            color: Ink.muted
            font.pixelSize: 12
            font.weight: Font.DemiBold
            font.letterSpacing: 0.3
        }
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
                objectName: card.objectName === "" ? "" : card.objectName + "Path"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: card.path
                color: Ink.text
                font.pixelSize: 16
                font.weight: Font.Medium
                wrapMode: Text.WrapAnywhere
                maximumLineCount: 3
            }
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            visible: text !== ""
            text: card.note
            color: Ink.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        Label {
            objectName: card.objectName === "" ? "" : card.objectName + "Space"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            visible: text !== ""
            text: card.busy ? qsTr("Looking at the folder…") : card.spaceLine
            color: Ink.muted
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        ActionButton {
            objectName: card.objectName === "" ? "" : card.objectName + "Choose"
            Layout.topMargin: 6
            visible: card.buttonVisible
            text: card.buttonText
            iconName: "folder"
            onClicked: card.choose()
        }
    }
}
