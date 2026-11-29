// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One setting: its name and a sentence about it, and the control. Narrow
// controls (a switch, a list) sit beside the words; wide ones (`stacked`)
// go under them, the full width of the card.
Item {
    id: row
    property string label
    property string description
    property bool stacked: false
    property bool divider: true
    default property alias control: holder.data
    // The row's own name for screen readers and the tests.
    readonly property alias labelItem: labelText

    Layout.fillWidth: true
    implicitHeight: grid.implicitHeight + 32

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: 20
        anchors.rightMargin: 20
        height: 1
        color: Ink.line
        visible: row.divider
    }

    GridLayout {
        id: grid
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: 20
        anchors.rightMargin: 20
        columns: row.stacked ? 1 : 2
        columnSpacing: 20
        rowSpacing: 12

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 3
            Label {
                id: labelText
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: row.label
                color: Ink.text
                font.pixelSize: 14
                font.weight: Font.Medium
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                visible: text !== ""
                text: row.description
                color: Ink.muted
                font.pixelSize: 12
                lineHeight: 1.1
                wrapMode: Text.Wrap
            }
        }
        Item {
            id: holder
            Layout.fillWidth: row.stacked
            Layout.alignment: Qt.AlignVCenter | Qt.AlignRight
            // A stacked control takes the row's width, so its own width
            // must not feed back into the layout.
            implicitWidth: row.stacked ? 0 : childrenRect.width
            implicitHeight: childrenRect.height
        }
    }
}
