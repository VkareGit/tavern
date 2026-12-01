// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// A newer Tavern is out: one quiet rounded line at the foot of the main
// page, never over the actions. Where this Tavern can put the new one in
// place itself (the installed copy, or a file next to the running one) it
// offers "Update Tavern to X.Y.Z", then says how far the download is with
// a Cancel, and restarts into the new version when it is done; for a
// system package the button opens the release page instead and the line
// says to install the new package (tavernupdate.h). Shown only by a
// Tavern that looks for new versions (backend.h, newerTavernVersion), and
// while an update runs or has just ended. Where the line does not fit, the
// sentence stands above its buttons in one rounded card, as in
// UpdateNotice.qml; the engine's words for a failure stand below them
// behind "Show details".
Rectangle {
    id: notice
    // The widest the notice may be; Main.qml gives it the window less its
    // margins.
    property real maximumWidth: Infinity
    property bool detailsShown: false
    readonly property var update: backend.tavernUpdate
    readonly property bool failed: update.stage === TavernUpdate.Failed
    readonly property real lineWidth: sentence.implicitWidth + (buttons.visible ? 10 + buttons.implicitWidth : 0) + 24
    readonly property bool stacked: lineWidth > maximumWidth || detailsShown
    signal openRelease()
    signal notNow()

    TavernUpdateWords { id: words }

    onFailedChanged: detailsShown = false

    implicitWidth: stacked ? Math.min(maximumWidth, Math.max(sentence.implicitWidth, buttons.implicitWidth + 18,
                                                             details.visible ? details.implicitWidth + 18 : 0) + 24)
                           : lineWidth
    implicitHeight: grid.implicitHeight + (stacked ? 20 : 10)
    radius: stacked ? 18 : height / 2
    color: Ink.glass
    border.width: 1
    border.color: failed ? Qt.rgba(Ink.danger.r, Ink.danger.g, Ink.danger.b, 0.45) : Ink.line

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
                color: notice.failed ? Ink.dangerInk : theme.accentInk
            }
            Label {
                objectName: "tavernReleaseText"
                Layout.alignment: Qt.AlignVCenter
                Layout.rightMargin: 4
                Layout.maximumWidth: Math.max(0, notice.maximumWidth - 46)
                text: words.line()
                color: Ink.text
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }
        }
        RowLayout {
            id: buttons
            Layout.leftMargin: notice.stacked ? 18 : 0
            spacing: 10
            visible: notice.update.stage !== TavernUpdate.Done && notice.update.step !== TavernUpdate.Installing
            ActionButton {
                objectName: "tavernUpdateButton"
                visible: words.updatesInPlace && !words.working && notice.update.stage !== TavernUpdate.Failed
                         && backend.newerTavernVersion !== ""
                enabled: !words.blocked
                implicitHeight: 32
                font.pixelSize: 13
                text: qsTr("Update Tavern to %1").arg(backend.newerTavernVersion)
                iconName: "update"
                toolTipText: qsTr("Downloads the new version, checks it and restarts Tavern")
                onClicked: notice.update.start()
            }
            ActionButton {
                objectName: "tavernReleaseGetButton"
                visible: !words.updatesInPlace && !words.working
                implicitHeight: 32
                font.pixelSize: 13
                text: qsTr("Get Tavern %1").arg(words.version)
                iconName: "install"
                toolTipText: qsTr("Opens the release page in your browser")
                onClicked: notice.openRelease()
            }
            ActionButton {
                objectName: "tavernUpdateCancelButton"
                visible: notice.update.canCancel
                implicitHeight: 32
                font.pixelSize: 13
                text: qsTr("Cancel")
                onClicked: notice.update.cancel()
            }
            ActionButton {
                objectName: "tavernUpdateRetryButton"
                visible: notice.failed && words.updatesInPlace && backend.newerTavernVersion !== "" && notice.update.failureKind !== "up-to-date"
                enabled: !words.blocked
                implicitHeight: 32
                font.pixelSize: 13
                text: qsTr("Try again")
                iconName: "update"
                onClicked: {
                    notice.update.dismiss()
                    notice.update.start()
                }
            }
            ActionButton {
                objectName: "tavernUpdateDetailsButton"
                visible: notice.failed && notice.update.failureDetail !== ""
                implicitHeight: 32
                font.pixelSize: 13
                text: notice.detailsShown ? qsTr("Hide details") : qsTr("Show details")
                onClicked: notice.detailsShown = !notice.detailsShown
            }
            ActionButton {
                objectName: "tavernReleaseLaterButton"
                visible: !words.working
                implicitHeight: 32
                font.pixelSize: 13
                text: qsTr("Not now")
                onClicked: {
                    notice.update.dismiss()
                    notice.notNow()
                }
            }
        }
        // The engine's own words, selectable for a bug report.
        TextEdit {
            id: details
            objectName: "tavernUpdateDetails"
            Layout.leftMargin: 18
            Layout.preferredWidth: Math.min(implicitWidth, Math.max(0, notice.maximumWidth - 46))
            visible: notice.detailsShown && notice.failed
            readOnly: true
            selectByMouse: true
            text: notice.update.failureDetail
            color: Ink.muted
            selectionColor: theme.accent
            font.pixelSize: 12
            wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
        }
    }
}
