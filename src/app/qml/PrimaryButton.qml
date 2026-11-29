// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// The one main action: a large pill with an icon. A step forward (Install,
// Play) is filled with the accent; an interruption (Stop, Cancel) is
// `tonal`, a quiet dark pill, so it is not the most inviting thing on screen.
// The shortcut is only in the tooltip.
Button {
    id: control
    property string iconName
    property bool tonal: false
    property string toolTipText
    property bool isActionButton: true

    implicitHeight: 54
    leftPadding: 26
    rightPadding: 30
    font.pixelSize: 16
    font.weight: Font.DemiBold
    hoverEnabled: true
    // Material leaves a 6 px margin above and below its buttons' shapes;
    // these shapes are drawn to their full size.
    topInset: 0
    bottomInset: 0
    Accessible.name: text

    ToolTip.visible: hovered && toolTipText !== ""
    ToolTip.text: toolTipText
    ToolTip.delay: 600

    contentItem: Item {
        implicitWidth: row.implicitWidth
        implicitHeight: row.implicitHeight
        Row {
            id: row
            anchors.centerIn: parent
            spacing: 10
            Icon {
                anchors.verticalCenter: parent.verticalCenter
                visible: control.iconName !== ""
                name: control.iconName
                width: 20
                height: 20
                color: label.color
            }
            Label {
                id: label
                anchors.verticalCenter: parent.verticalCenter
                text: control.text
                font: control.font
                color: control.tonal ? Ink.text : theme.accentForeground
            }
        }
    }

    background: Item {
        implicitWidth: 148
        implicitHeight: 54
        opacity: control.enabled ? 1 : 0.55
        Rectangle {
            anchors.fill: parent
            anchors.margins: -4
            radius: height / 2
            color: "transparent"
            border.width: 2
            border.color: theme.accentInk
            visible: control.visualFocus
        }
        Rectangle {
            objectName: control.objectName === "" ? "" : control.objectName.replace("Button", "Fill")
            anchors.fill: parent
            radius: height / 2
            color: control.tonal ? (control.down ? Ink.raised : control.hovered ? Ink.glassHover : Ink.glass)
                 : control.down ? Qt.darker(theme.accent, 1.15)
                 : control.hovered ? Qt.lighter(theme.accent, 1.07) : theme.accent
            border.width: control.tonal ? 1 : 0
            border.color: Ink.lineStrong
        }
    }
}
