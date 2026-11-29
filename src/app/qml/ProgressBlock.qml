import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The running install, update or verify: a thin bar in the accent, the share
// done in large figures and the counts beside it. Main.qml formats the text
// through the locale; this only lays it out.
ColumnLayout {
    id: block
    property real fraction: -1
    property string percentText
    property string firstLine
    property string secondLine
    spacing: 14

    Rectangle {
        id: track
        Layout.fillWidth: true
        implicitHeight: 4
        radius: Math.min(2, theme.radius)
        color: Ink.line
        clip: true

        Rectangle {
            objectName: "progressFill"
            visible: block.fraction >= 0
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: track.width * Math.max(0, block.fraction)
            radius: parent.radius
            color: theme.accent
        }
        // While the totals are not known yet there is nothing to measure, so
        // a short segment moves to show that work is going on.
        Rectangle {
            id: sweep
            visible: block.fraction < 0
            width: track.width * 0.22
            height: track.height
            radius: parent.radius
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

    RowLayout {
        Layout.fillWidth: true
        spacing: 18
        Label {
            objectName: "progressPercent"
            Layout.alignment: Qt.AlignTop
            visible: block.percentText !== ""
            text: block.percentText
            color: Ink.text
            font.pixelSize: 26
            font.weight: Font.DemiBold
            font.features: { "tnum": 1 }
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignVCenter
            spacing: 3
            Label {
                objectName: "progressFirstLine"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: block.firstLine
                color: Ink.text
                font.pixelSize: 13
                font.features: { "tnum": 1 }
                elide: Text.ElideRight
            }
            Label {
                objectName: "progressSecondLine"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                visible: text !== ""
                text: block.secondLine
                color: Ink.muted
                font.pixelSize: 13
                font.features: { "tnum": 1 }
                elide: Text.ElideRight
            }
        }
    }
}
