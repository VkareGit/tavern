// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The running install, update or verify, in a soft card: the share done and
// the time left on top, a rounded bar, and the exact counts below in quieter
// type. Main.qml formats the text through the locale; this only lays it out.
Rectangle {
    id: block
    property real fraction: -1
    property string percentText
    property string timeLeft
    property string firstLine
    property string secondLine

    implicitHeight: column.implicitHeight + 36
    radius: Ink.cardRadius
    color: Ink.glass
    border.width: 1
    border.color: Ink.line

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 18
        anchors.leftMargin: 20
        anchors.rightMargin: 20
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Label {
                objectName: "progressPercent"
                visible: block.percentText !== ""
                text: block.percentText
                color: Ink.text
                font.pixelSize: 20
                font.weight: Font.DemiBold
                font.features: { "tnum": 1 }
            }
            Item { Layout.fillWidth: true }
            Label {
                objectName: "progressTimeLeft"
                visible: text !== ""
                text: block.timeLeft
                color: Ink.muted
                font.pixelSize: 13
            }
        }

        Rectangle {
            id: track
            Layout.fillWidth: true
            implicitHeight: 8
            radius: 4
            color: Qt.rgba(1, 1, 1, 0.09)
            clip: true

            Rectangle {
                objectName: "progressFill"
                visible: block.fraction >= 0
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                // A sliver at 0 % keeps the rounded end visible.
                width: Math.max(height, track.width * Math.max(0, block.fraction))
                radius: height / 2
                color: theme.accent
                Behavior on width { NumberAnimation { duration: 250; easing.type: Easing.OutCubic } }
            }
            // While the totals are not known yet there is nothing to measure,
            // so a short segment moves to show that work is going on.
            Rectangle {
                id: sweep
                visible: block.fraction < 0
                width: track.width * 0.22
                height: track.height
                radius: height / 2
                color: theme.accent
                opacity: 0.8
                NumberAnimation on x {
                    running: sweep.visible
                    from: -sweep.width
                    to: track.width
                    duration: 1400
                    loops: Animation.Infinite
                }
            }
        }

        // Side by side where both fit (as they do in most fonts and
        // languages); otherwise the second goes under the first, so neither
        // is cut short (Polish in DejaVu Sans at the narrowest window).
        GridLayout {
            id: lines
            Layout.fillWidth: true
            columnSpacing: 12
            rowSpacing: 4
            columns: !secondLine.visible || firstLine.implicitWidth + columnSpacing + secondLine.implicitWidth <= width ? 2 : 1
            Label {
                id: firstLine
                objectName: "progressFirstLine"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: block.firstLine
                color: Ink.muted
                font.pixelSize: 13
                font.features: { "tnum": 1 }
                wrapMode: Text.Wrap
            }
            Label {
                id: secondLine
                objectName: "progressSecondLine"
                visible: text !== ""
                text: block.secondLine
                color: Ink.muted
                font.pixelSize: 13
                font.features: { "tnum": 1 }
            }
        }
    }
}
