import QtQuick
import QtQuick.Controls

// A keyboard key as a small outlined cap, so every action shows its shortcut
// where it is offered.
Rectangle {
    id: cap
    property string text
    property color tone: Ink.faint
    implicitWidth: Math.max(implicitHeight, label.implicitWidth + 10)
    implicitHeight: 20
    radius: Math.min(4, theme.radius)
    color: "transparent"
    border.width: 1
    border.color: Qt.rgba(tone.r, tone.g, tone.b, 0.55)

    Label {
        id: label
        // Filling the cap and centring both ways keeps short and tall glyphs
        // ("?", "Esc") on the same line as the text beside the cap.
        anchors.fill: parent
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        text: cap.text
        color: cap.tone
        font.pixelSize: 11
        font.weight: Font.Medium
    }
}
