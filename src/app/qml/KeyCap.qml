// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls

// A keyboard key as a small rounded cap; only the shortcut list shows these
// (decision 11: shortcuts are the second way, not the first).
Rectangle {
    id: cap
    property string text
    property color tone: Ink.muted
    implicitWidth: Math.max(implicitHeight, label.implicitWidth + 14)
    implicitHeight: 24
    radius: 7
    color: Qt.rgba(1, 1, 1, 0.05)
    border.width: 1
    border.color: Ink.lineStrong

    Label {
        id: label
        // Filling the cap and centring both ways keeps short and tall glyphs
        // ("?", "Esc") on the same line as the text beside the cap.
        anchors.fill: parent
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        text: cap.text
        color: cap.tone
        font.pixelSize: 12
        font.weight: Font.Medium
    }
}
