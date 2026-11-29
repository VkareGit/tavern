import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A failure, said plainly: what went wrong, the engine's own message (which
// names the host, file or version), and what to do next.
Rectangle {
    id: panel
    property string title
    property string message
    property string advice
    signal dismissed()

    implicitHeight: content.implicitHeight + 28
    radius: Math.min(6, theme.radius)
    color: Qt.rgba(Ink.danger.r, Ink.danger.g, Ink.danger.b, 0.07)
    border.width: 1
    border.color: Qt.rgba(Ink.danger.r, Ink.danger.g, Ink.danger.b, 0.35)

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 3
        color: Ink.danger
    }

    RowLayout {
        id: content
        anchors.fill: parent
        anchors.leftMargin: 20
        anchors.rightMargin: 10
        anchors.topMargin: 14
        anchors.bottomMargin: 14
        spacing: 12

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6
            Label {
                objectName: "errorTitle"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: panel.title
                color: Ink.text
                font.pixelSize: 15
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }
            Label {
                objectName: "errorMessage"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                visible: text !== ""
                text: panel.message
                color: Ink.muted
                font.family: "monospace"
                font.pixelSize: 12
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                maximumLineCount: 4
                elide: Text.ElideRight
            }
            Label {
                objectName: "errorAdvice"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: panel.advice
                color: Ink.text
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }
        }
        QuietButton {
            objectName: "dismissErrorButton"
            Layout.alignment: Qt.AlignTop
            text: qsTr("Dismiss")
            keys: "Esc"
            onClicked: panel.dismissed()
        }
    }
}
