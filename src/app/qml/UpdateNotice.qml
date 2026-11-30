// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// A downloaded Tavern newer than the copy installed on this computer, run
// after the first run: one quiet rounded line at the foot of the main page,
// where the notice of a newer Tavern stands, with "Update the installed
// Tavern to X.Y.Z" and "Not now"; while it updates and afterwards the same
// line says so (thistavern.h).
Rectangle {
    id: notice
    readonly property var self: backend.thisTavern
    signal finished()

    implicitWidth: row.implicitWidth + 24
    implicitHeight: row.implicitHeight + 10
    radius: height / 2
    color: Ink.glass
    border.width: 1
    border.color: self.stage === ThisTavern.Failed ? Qt.rgba(Ink.danger.r, Ink.danger.g, Ink.danger.b, 0.45) : Ink.line

    function line() {
        switch (self.stage) {
        case ThisTavern.Working: return qsTr("Updating the installed Tavern…")
        case ThisTavern.Done: return qsTr("The installed Tavern is now %1.").arg(self.version)
        case ThisTavern.Failed: return qsTr("The installed Tavern could not be updated.")
        }
        return qsTr("Tavern %1 is installed.").arg(self.installedVersion)
    }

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
            color: notice.self.stage === ThisTavern.Failed ? Ink.dangerInk : theme.accentInk
        }
        Label {
            objectName: "updateNoticeText"
            Layout.alignment: Qt.AlignVCenter
            Layout.rightMargin: 4
            text: notice.line()
            color: Ink.text
            font.pixelSize: 13
        }
        ActionButton {
            objectName: "updateNoticeButton"
            visible: notice.self.stage === ThisTavern.Idle || notice.self.stage === ThisTavern.Failed
            implicitHeight: 32
            font.pixelSize: 13
            text: notice.self.stage === ThisTavern.Failed ? qsTr("Try again") : qsTr("Update the installed Tavern to %1").arg(notice.self.version)
            iconName: "update"
            toolTipText: notice.self.failureDetail
            onClicked: notice.self.install()
        }
        ActionButton {
            objectName: "updateNoticeLaterButton"
            visible: notice.self.stage !== ThisTavern.Working
            implicitHeight: 32
            font.pixelSize: 13
            text: notice.self.stage === ThisTavern.Done ? qsTr("OK") : qsTr("Not now")
            onClicked: {
                if (notice.self.stage === ThisTavern.Done || notice.self.stage === ThisTavern.Failed)
                    notice.self.dismiss()
                if (notice.self.stage === ThisTavern.Idle)
                    notice.self.notNow()
                notice.finished()
            }
        }
    }
}
