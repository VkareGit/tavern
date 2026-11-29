// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A small round button with only an icon, for quiet controls (the shortcut
// list, closing a message). Its name is in the tooltip and for screen
// readers.
Button {
    id: control
    property string iconName
    property string toolTipText
    property bool isActionButton: true

    implicitWidth: 38
    implicitHeight: 38
    // Material sets each side's padding itself, so all four are reset.
    leftPadding: 0
    rightPadding: 0
    topPadding: 0
    bottomPadding: 0
    hoverEnabled: true
    // Material leaves a 6 px margin above and below its buttons' shapes;
    // these shapes are drawn to their full size.
    topInset: 0
    bottomInset: 0
    Accessible.name: toolTipText

    ToolTip.visible: hovered && toolTipText !== ""
    ToolTip.text: toolTipText
    ToolTip.delay: 400

    contentItem: Item {
        Icon {
            anchors.centerIn: parent
            name: control.iconName
            width: 20
            height: 20
            color: control.hovered || control.activeFocus ? Ink.text : Ink.muted
        }
    }

    background: Item {
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            radius: width / 2
            color: "transparent"
            border.width: 2
            border.color: theme.accentInk
            visible: control.visualFocus
        }
        Rectangle {
            anchors.fill: parent
            radius: width / 2
            color: control.down ? Ink.raised : control.hovered ? Ink.glassHover : Ink.glass
            border.width: 1
            border.color: Ink.line
        }
    }
}
