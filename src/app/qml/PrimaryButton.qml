import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// The one main action: filled with the accent, its key shown inside it, and
// a ring around it while it has the keyboard focus (Space and Enter press
// whichever button has the focus).
Button {
    id: control
    property string keys
    property bool isActionButton: true

    implicitHeight: 46
    leftPadding: 22
    rightPadding: keys === "" ? 22 : 12
    font.pixelSize: 15
    font.weight: Font.DemiBold

    contentItem: Item {
        implicitWidth: row.implicitWidth
        implicitHeight: row.implicitHeight
        Row {
            id: row
            anchors.centerIn: parent
            spacing: 16
            Label {
                anchors.verticalCenter: parent.verticalCenter
                text: control.text
                font: control.font
                color: theme.accentForeground
            }
            KeyCap {
                anchors.verticalCenter: parent.verticalCenter
                visible: control.keys !== ""
                text: control.keys
                tone: theme.accentForeground
            }
        }
    }

    background: Item {
        implicitWidth: 176
        implicitHeight: 46
        Rectangle {
            anchors.fill: parent
            anchors.margins: -4
            radius: theme.radius > 0 ? theme.radius + 4 : 0
            color: "transparent"
            border.width: 2
            border.color: theme.accent
            visible: control.activeFocus
        }
        Rectangle {
            objectName: control.objectName === "" ? "" : control.objectName.replace("Button", "Fill")
            anchors.fill: parent
            radius: Math.min(theme.radius, height / 2)
            color: control.down ? Qt.darker(theme.accent, 1.18)
                 : control.hovered ? Qt.lighter(theme.accent, 1.08) : theme.accent
        }
    }
}
