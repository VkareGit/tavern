// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls

// A pill button with an icon and a word, like the window's own buttons
// (decision 11: buttons first, soft shapes). `filled` is the one step
// forward on a panel, drawn in the accent; the others are quiet outlined
// pills. Reachable with Tab; Space or Enter presses it.
Button {
    id: control
    property string iconName
    property bool filled: false
    property color accent: "#FFD60A"
    property color accentForeground: "#111111"
    property color accentInk: "#FFD60A"
    property string toolTipText
    readonly property bool isLoginButton: true

    implicitHeight: 40
    leftPadding: iconName === "" ? 18 : 14
    rightPadding: 18
    font.pixelSize: 14
    font.weight: filled ? Font.DemiBold : Font.Medium
    hoverEnabled: true
    focusPolicy: Qt.StrongFocus
    topInset: 0
    bottomInset: 0
    Accessible.name: text

    Keys.onReturnPressed: clicked()
    Keys.onEnterPressed: clicked()

    ToolTip.visible: hovered && toolTipText !== ""
    ToolTip.text: toolTipText
    ToolTip.delay: 600

    contentItem: Item {
        implicitWidth: row.implicitWidth
        implicitHeight: row.implicitHeight
        Row {
            id: row
            anchors.centerIn: parent
            spacing: 8
            LoginIcon {
                anchors.verticalCenter: parent.verticalCenter
                visible: control.iconName !== ""
                name: control.iconName
                width: 17
                height: 17
                color: label.color
            }
            Label {
                id: label
                anchors.verticalCenter: parent.verticalCenter
                text: control.text
                font: control.font
                color: control.filled ? control.accentForeground : "#efeff2"
            }
        }
    }

    background: Item {
        implicitWidth: 120
        implicitHeight: control.implicitHeight
        opacity: control.enabled ? 1 : 0.5
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            radius: height / 2
            color: "transparent"
            border.width: 2
            border.color: control.accentInk
            visible: control.visualFocus
        }
        Rectangle {
            anchors.fill: parent
            radius: height / 2
            color: control.filled ? (control.down ? Qt.darker(control.accent, 1.15)
                                     : control.hovered ? Qt.lighter(control.accent, 1.07) : control.accent)
                 : control.down ? "#18181c" : control.hovered ? Qt.rgba(0.13, 0.13, 0.15, 0.92)
                 : Qt.rgba(0.075, 0.075, 0.087, 0.86)
            border.width: control.filled ? 0 : 1
            border.color: control.hovered ? "#3d3d46" : "#2b2b32"
        }
    }
}
