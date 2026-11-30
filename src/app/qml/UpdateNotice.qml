// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// A downloaded Tavern newer than the copy installed on this computer, run
// after the first run: one quiet rounded line at the foot of the main page,
// where the notice of a newer Tavern stands, with "Update the installed
// Tavern to X.Y.Z" and "Not now"; while it updates and afterwards the same
// line says so (thistavern.h). Where the line does not fit (a long
// language in a wide font, such as Polish in DejaVu Sans at the narrowest
// window), the sentence stands above its buttons in one rounded card.
Rectangle {
    id: notice
    readonly property var self: backend.thisTavern
    // The widest the notice may be; Main.qml gives it the window less its
    // margins.
    property real maximumWidth: Infinity
    readonly property real lineWidth: sentence.implicitWidth + (buttons.visible ? 10 + buttons.implicitWidth : 0) + 24
    readonly property bool stacked: lineWidth > maximumWidth
    signal finished()

    implicitWidth: stacked ? Math.max(sentence.implicitWidth, buttons.implicitWidth + 18) + 24 : lineWidth
    implicitHeight: grid.implicitHeight + (stacked ? 20 : 10)
    radius: stacked ? 18 : height / 2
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
                color: notice.self.stage === ThisTavern.Failed ? Ink.dangerInk : theme.accentInk
            }
            Label {
                objectName: "updateNoticeText"
                Layout.alignment: Qt.AlignVCenter
                Layout.rightMargin: 4
                // Wraps only where even its own line is too narrow.
                Layout.maximumWidth: Math.max(0, notice.maximumWidth - 46)
                text: notice.line()
                color: Ink.text
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }
        }
        RowLayout {
            id: buttons
            // Under the sentence, in line with its words.
            Layout.leftMargin: notice.stacked ? 18 : 0
            spacing: 10
            visible: notice.self.stage !== ThisTavern.Working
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
}
