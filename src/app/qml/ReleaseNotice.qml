// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A newer Tavern is out: one quiet rounded line at the foot of the main
// page, never over the actions, with the way to the release page and "Not
// now". Shown only by a Tavern that looks for new versions (backend.h,
// newerTavernVersion).
Rectangle {
    id: notice
    property string version
    signal openRelease()
    signal notNow()

    implicitWidth: row.implicitWidth + 24
    implicitHeight: row.implicitHeight + 10
    radius: height / 2
    color: Ink.glass
    border.width: 1
    border.color: Ink.line

    RowLayout {
        id: row
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 16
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
            text: qsTr("A new version of Tavern is out.")
            color: Ink.text
            font.pixelSize: 13
        }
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
