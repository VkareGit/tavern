import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A group of settings under a small heading, on a soft card. Rows are
// separated by thin lines the section draws itself.
ColumnLayout {
    id: section
    property string title
    default property alias rows: body.data
    spacing: 10

    Label {
        Layout.leftMargin: 4
        text: section.title
        color: Ink.muted
        font.pixelSize: 13
        font.weight: Font.DemiBold
        font.letterSpacing: 0.3
    }
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: body.implicitHeight + 8
        radius: Ink.cardRadius
        color: Ink.raised
        border.width: 1
        border.color: Ink.line
        ColumnLayout {
            id: body
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.topMargin: 4
            spacing: 0
        }
    }
}
