// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A secondary action: a smaller outlined pill with an icon and a word, always
// visible where it applies. The shortcut is only in the tooltip.
Button {
    id: control
    property string iconName
    property string toolTipText
    property bool isActionButton: true
    property color tone: Ink.text
    readonly property bool toned: !Qt.colorEqual(tone, Ink.text)

    implicitHeight: 40
    leftPadding: iconName === "" ? 18 : 14
    rightPadding: 18
    font.pixelSize: 14
    font.weight: Font.Medium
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
            spacing: 8
            Icon {
                anchors.verticalCenter: parent.verticalCenter
                visible: control.iconName !== ""
                name: control.iconName
                width: 17
                height: 17
                color: control.tone
            }
            Label {
                anchors.verticalCenter: parent.verticalCenter
                text: control.text
                font: control.font
                color: control.tone
            }
        }
    }

    background: Item {
        implicitHeight: 40
        opacity: control.enabled ? 1 : 0.5
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            radius: height / 2
            color: "transparent"
            border.width: 2
            border.color: theme.accentInk
            visible: control.visualFocus
        }
        Rectangle {
            anchors.fill: parent
            radius: height / 2
            // A coloured word (an accent tone) keeps its plain ground under
            // the pointer: on the lighter hover ground it fell below 4.5:1
            // (measured 4.22 for the accent ink on the error panel).
            color: control.down ? Ink.raised : control.hovered && !control.toned ? Ink.glassHover : Ink.glass
            border.width: 1
            border.color: control.hovered ? Ink.lineStrong : Ink.line
        }
    }
}
