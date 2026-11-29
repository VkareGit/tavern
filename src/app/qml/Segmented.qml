// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A choice among a few values as a row of pills in a rounded track (region,
// graphics quality). Each pill takes the focus on its own, so Tab and Space
// reach every value, as does the mouse.
Rectangle {
    id: segmented
    // [{ value: ..., text: "..." }]
    property var options: []
    property var current
    signal activated(var value)

    implicitWidth: row.implicitWidth + 8
    implicitHeight: 40
    radius: height / 2
    color: Ink.window
    border.width: 1
    border.color: Ink.line

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 2
        Repeater {
            model: segmented.options
            delegate: Button {
                id: pill
                required property var modelData
                required property int index
                readonly property bool selected: modelData.value === segmented.current
                objectName: segmented.objectName === "" ? "" : segmented.objectName + "-" + modelData.value
                implicitHeight: 32
                leftPadding: 16
                rightPadding: 16
                hoverEnabled: true
                topInset: 0
                bottomInset: 0
                checkable: false
                Accessible.role: Accessible.RadioButton
                Accessible.checked: selected
                Accessible.name: modelData.text
                font.pixelSize: 13
                font.weight: selected ? Font.DemiBold : Font.Normal
                text: modelData.text
                onClicked: segmented.activated(modelData.value)
                contentItem: Label {
                    text: pill.text
                    font: pill.font
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    color: pill.selected ? theme.accentForeground : pill.hovered ? Ink.text : Ink.muted
                }
                background: Item {
                    implicitHeight: 32
                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: -3
                        radius: height / 2
                        color: "transparent"
                        border.width: 2
                        border.color: theme.accentInk
                        visible: pill.visualFocus
                    }
                    Rectangle {
                        anchors.fill: parent
                        radius: height / 2
                        color: pill.selected ? theme.accent : pill.hovered ? Ink.raisedHover : "transparent"
                    }
                }
            }
        }
    }
}
