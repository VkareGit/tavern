// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One part of where things stand, as a small rounded chip: a dot that is lit
// when this part is ready, softly pulsing while it is busy, and a word.
Rectangle {
    id: chip
    property string text
    property bool ready: false
    property bool busy: false

    implicitWidth: row.implicitWidth + 26
    implicitHeight: 30
    radius: height / 2
    color: Ink.glass
    border.width: 1
    border.color: Ink.line

    RowLayout {
        id: row
        anchors.centerIn: parent
        spacing: 8
        Rectangle {
            id: dot
            Layout.alignment: Qt.AlignVCenter
            implicitWidth: 8
            implicitHeight: 8
            radius: 4
            color: chip.ready ? theme.accentInk : "transparent"
            border.width: chip.ready ? 0 : 1.5
            border.color: chip.busy ? theme.accentInk : Ink.faint
            SequentialAnimation on opacity {
                running: chip.busy && chip.visible
                loops: Animation.Infinite
                onStopped: dot.opacity = 1
                NumberAnimation { to: 0.35; duration: 700; easing.type: Easing.InOutSine }
                NumberAnimation { to: 1; duration: 700; easing.type: Easing.InOutSine }
            }
        }
        Label {
            objectName: chip.objectName === "" ? "" : chip.objectName + "Text"
            text: chip.text
            color: Ink.text
            font.pixelSize: 13
        }
    }
}
