// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// "New version" in Settings > About, while a newer Tavern is offered or an
// update runs: the same sentence as the notice on the main page
// (TavernUpdateWords.qml), the button that updates Tavern (or, for a
// system package, opens the release page), a bar and Cancel while it
// downloads, and a failure said plainly with the engine's words behind
// "Show details" (tavernupdate.h).
SettingRow {
    id: row
    objectName: "tavernUpdateRow"
    readonly property var update: backend.tavernUpdate
    readonly property bool failed: update.stage === TavernUpdate.Failed

    visible: update.mode !== TavernUpdate.None && (backend.newerTavernVersion !== "" || update.stage !== TavernUpdate.Idle)
    stacked: true
    label: qsTr("New version")
    description: failed ? words.offerLine() : words.line()

    TavernUpdateWords { id: words }

    ColumnLayout {
        width: parent.width
        spacing: 10
        ProgressBar {
            objectName: "tavernUpdateBar"
            Layout.fillWidth: true
            visible: row.update.stage === TavernUpdate.Working
            from: 0
            to: 1
            indeterminate: row.update.step !== TavernUpdate.Downloading || row.update.bytesTotal <= 0
            value: row.update.bytesTotal > 0 ? row.update.bytesDone / row.update.bytesTotal : 0
            Accessible.name: words.progressLine()
        }
        Flow {
            Layout.fillWidth: true
            spacing: 10
            visible: !row.failed && row.update.stage !== TavernUpdate.Done
            ActionButton {
                objectName: "tavernUpdateSettingsButton"
                visible: words.updatesInPlace && !words.working && backend.newerTavernVersion !== ""
                enabled: !words.blocked
                text: qsTr("Update Tavern to %1").arg(backend.newerTavernVersion)
                iconName: "update"
                toolTipText: qsTr("Downloads the new version, checks it and restarts Tavern")
                onClicked: row.update.start()
            }
            ActionButton {
                objectName: "tavernReleaseSettingsGetButton"
                visible: !words.updatesInPlace && backend.newerTavernVersion !== ""
                text: qsTr("Get Tavern %1").arg(backend.newerTavernVersion)
                iconName: "install"
                toolTipText: qsTr("Opens the release page in your browser")
                onClicked: backend.openTavernRelease()
            }
            ActionButton {
                objectName: "tavernUpdateSettingsCancel"
                visible: row.update.canCancel
                text: qsTr("Cancel")
                onClicked: row.update.cancel()
            }
        }
        ErrorPanel {
            objectName: "tavernUpdateError"
            Layout.fillWidth: true
            visible: row.failed
            title: words.failureLine()
            message: row.update.failureDetail
            fixText: words.updatesInPlace && backend.newerTavernVersion !== "" && row.update.failureKind !== "up-to-date" ? qsTr("Try again") : ""
            fixIcon: "update"
            onFix: {
                row.update.dismiss()
                row.update.start()
            }
            onDismissed: row.update.dismiss()
        }
    }
}
