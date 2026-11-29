import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One line of where things stand: a small label, a dot that is lit when this
// part is ready, and the state in words.
RowLayout {
    id: row
    property string label
    property string value
    property bool ready: false
    property bool busy: false
    spacing: 12

    Label {
        Layout.preferredWidth: 104
        text: row.label
        color: Ink.faint
        font.pixelSize: 11
        font.weight: Font.DemiBold
        font.capitalization: Font.AllUppercase
        font.letterSpacing: 1.2
        elide: Text.ElideRight
    }
    Rectangle {
        Layout.alignment: Qt.AlignVCenter
        implicitWidth: 7
        implicitHeight: 7
        radius: 3.5
        color: row.ready ? theme.accent : "transparent"
        border.width: row.ready ? 0 : 1.5
        border.color: row.busy ? theme.accent : Ink.faint
    }
    Label {
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        text: row.value
        color: Ink.text
        font.pixelSize: 14
        elide: Text.ElideRight
    }
}
