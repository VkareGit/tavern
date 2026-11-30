// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A newer Tavern is out: one quiet rounded line at the foot of the main
// page, never over the actions, with the way to the release page and "Not
// now". Shown only by a Tavern that looks for new versions (backend.h,
// newerTavernVersion). Where the line does not fit, the sentence stands
// above its buttons in one rounded card, as in UpdateNotice.qml.
Rectangle {
    id: notice
    property string version
    // The widest the notice may be; Main.qml gives it the window less its
    // margins.
    property real maximumWidth: Infinity
    readonly property real lineWidth: sentence.implicitWidth + 10 + buttons.implicitWidth + 24
    readonly property bool stacked: lineWidth > maximumWidth
    signal openRelease()
    signal notNow()

    implicitWidth: stacked ? Math.max(sentence.implicitWidth, buttons.implicitWidth + 18) + 24 : lineWidth
    implicitHeight: grid.implicitHeight + (stacked ? 20 : 10)
    radius: stacked ? 18 : height / 2
    color: Ink.glass
    border.width: 1
    border.color: Ink.line

    GridLayout {
        id: grid
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 16
        columns: notice.stacked ? 1 : 2
        columnSpacing: 10
        rowSpacing: 8
        RowLayout {
            id: sentence
            spacing: 10
            Rectangle {
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: 8
                implicitHeight: 8
                radius: 4
                color: theme.accentInk
            }
            Label {
                objectName: "tavernReleaseText"
                Layout.alignment: Qt.AlignVCenter
                Layout.rightMargin: 4
                Layout.maximumWidth: Math.max(0, notice.maximumWidth - 46)
                text: qsTr("A new version of Tavern is out.")
                color: Ink.text
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }
        }
        RowLayout {
            id: buttons
            Layout.leftMargin: notice.stacked ? 18 : 0
            spacing: 10
            ActionButton {
                objectName: "tavernReleaseGetButton"
                implicitHeight: 32
                font.pixelSize: 13
                text: qsTr("Get Tavern %1").arg(notice.version)
                iconName: "install"
                toolTipText: qsTr("Opens the release page in your browser")
                onClicked: notice.openRelease()
            }
            ActionButton {
                objectName: "tavernReleaseLaterButton"
                implicitHeight: 32
                font.pixelSize: 13
                text: qsTr("Not now")
                onClicked: notice.notNow()
            }
        }
    }
}
