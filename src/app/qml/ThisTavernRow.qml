// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// "This Tavern" in Settings: how this Tavern is installed, in one plain
// sentence, and the one or two buttons that fit: install a downloaded
// Tavern on the computer, update the installed copy from a newer file, or
// remove Tavern from the computer (which asks first,
// RemoveTavernDialog.qml). A package is installed and removed by the
// system's package manager, and a build of the sources is not installed at
// all, so for those it only says so (thistavern.h).
SettingRow {
    id: row
    objectName: "thisTavernRow"
    readonly property var self: backend.thisTavern
    signal removeAsked()

    stacked: true
    label: qsTr("This Tavern")
    description: describe()

    function describe() {
        if (self.stage === ThisTavern.Working)
            return self.work === ThisTavern.Updating ? qsTr("Updating the installed Tavern…") : qsTr("Installing Tavern on this computer…")
        if (self.stage === ThisTavern.Done && (self.work === ThisTavern.Installing || self.work === ThisTavern.Updating))
            return qsTr("Tavern is installed in %1. You will find it among your applications, and you can delete the file you downloaded.").arg(self.installedPath)
        switch (self.kind) {
        case ThisTavern.Package:
            return qsTr("Installed by your system's packages. Your package manager updates and removes it.")
        case ThisTavern.Source:
            return qsTr("Built from source code. It is updated by building a newer version.")
        case ThisTavern.InstalledCopy:
            return qsTr("Installed on this computer, in %1.").arg(self.runningPath)
        }
        if (self.installed)
            return qsTr("Tavern %1 is installed on this computer, in %2. This window runs from the file %3.")
                    .arg(self.installedVersion).arg(self.installedPath).arg(self.runningPath)
        return qsTr("Running from the file %1. Installing adds Tavern to your applications, so you can start it like any other program.")
                .arg(self.runningPath)
    }

    ColumnLayout {
        width: parent.width
        spacing: 10
        visible: row.self.kind !== ThisTavern.Package && row.self.kind !== ThisTavern.Source
        Flow {
            Layout.fillWidth: true
            spacing: 10
            visible: row.self.stage !== ThisTavern.Working
            ActionButton {
                objectName: "thisTavernInstall"
                visible: row.self.kind === ThisTavern.File && (!row.self.installed || row.self.offer === ThisTavern.Update)
                text: row.self.offer === ThisTavern.Update ? qsTr("Update the installed Tavern to %1").arg(row.self.version)
                                                           : qsTr("Install on this computer")
                iconName: row.self.offer === ThisTavern.Update ? "update" : "install"
                onClicked: {
                    row.self.dismiss()
                    row.self.install()
                }
            }
            ActionButton {
                objectName: "thisTavernRemove"
                visible: row.self.installed
                enabled: row.self.canRemove
                text: qsTr("Remove Tavern from this computer…")
                tone: Ink.dangerInk
                onClicked: row.removeAsked()
            }
        }
        Label {
            objectName: "thisTavernWait"
            Layout.fillWidth: true
            visible: row.self.installed && !row.self.canRemove
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Tavern can be removed once the game and every download have stopped.")
            color: Ink.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        ErrorPanel {
            objectName: "thisTavernError"
            Layout.fillWidth: true
            visible: row.self.stage === ThisTavern.Failed && row.self.work !== ThisTavern.Removing && row.self.work !== ThisTavern.RemovingWithGame
            title: row.self.work === ThisTavern.Updating ? qsTr("The installed Tavern was not updated.") : qsTr("Tavern was not installed.")
            message: row.self.failureDetail
            advice: qsTr("Check that your home folder has room and can be written to.")
            onDismissed: row.self.dismiss()
        }
    }
}
