// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Tavern

// The plain words about updating Tavern itself (tavernupdate.h), shared by
// the notice on the main page and the row in Settings, so both say the
// same thing: what an update will do here, how far it is, and how it
// ended. The engine's own words stay behind "Show details".
QtObject {
    readonly property var update: backend.tavernUpdate
    // The version to name: the one being put in place, else the offered one.
    readonly property string version: update.stage === TavernUpdate.Idle ? backend.newerTavernVersion : update.version
    // The button updates in place (the installed copy, or a file next to
    // the running one); a package opens the release page instead, and a
    // build of the sources has no button at all.
    readonly property bool updatesInPlace: update.mode === TavernUpdate.Replace || update.mode === TavernUpdate.Beside
    readonly property bool blocked: update.blockedBy !== TavernUpdate.Nothing
    readonly property bool working: update.stage === TavernUpdate.Working || update.stage === TavernUpdate.Done

    function size(bytes) {
        return translator.language, Qt.locale().formattedDataSize(bytes, 1, Locale.DataSizeSIFormat)
    }

    function blockedLine() {
        return update.blockedBy === TavernUpdate.Game ? qsTr("Tavern can update itself once the game is closed.")
                                                      : qsTr("Tavern can update itself once the game's download or check has finished.")
    }

    // Before anything runs: what an update does here.
    function offerLine() {
        if (update.mode === TavernUpdate.Package)
            return qsTr("Tavern %1 is out. Install the new package with your package manager.").arg(version)
        if (update.mode === TavernUpdate.Beside)
            return qsTr("Tavern %1 is out. Updating saves it next to this file, in %2, and opens it from there; this file stays.")
                    .arg(version).arg(update.besideFolder)
        return qsTr("A new version of Tavern is out.")
    }

    function progressLine() {
        switch (update.step) {
        case TavernUpdate.Checking:
            return qsTr("Getting ready to update Tavern…")
        case TavernUpdate.Downloading:
            if (update.bytesTotal <= 0)
                return qsTr("Getting ready to update Tavern…")
            return update.bytesPerSecond > 0
                ? qsTr("Downloading Tavern %1: %2 of %3, %4/s").arg(version).arg(size(update.bytesDone)).arg(size(update.bytesTotal))
                      .arg(size(update.bytesPerSecond))
                : qsTr("Downloading Tavern %1: %2 of %3").arg(version).arg(size(update.bytesDone)).arg(size(update.bytesTotal))
        case TavernUpdate.Verifying:
            return qsTr("Checking the download…")
        case TavernUpdate.Installing:
            return qsTr("Installing Tavern %1…").arg(version)
        case TavernUpdate.Restarting:
            return update.mode === TavernUpdate.Beside ? qsTr("Tavern %1 is saved next to this file. Opening it…").arg(version)
                                                      : qsTr("Tavern %1 is installed. Restarting…").arg(version)
        }
        return ""
    }

    function failureLine() {
        switch (update.failureKind) {
        case "network":
            return qsTr("Tavern could not download the new version. This version keeps working.")
        case "checksum":
        case "not-appimage":
            return qsTr("The download did not match the release, so it was deleted. This version keeps working.")
        case "address":
        case "release":
        case "too-large":
            return qsTr("The new version could not be downloaded safely. This version keeps working.")
        case "no-space":
            return qsTr("There is not enough free space for the new version. This version keeps working.")
        case "busy":
            return qsTr("Tavern can update itself once the game is closed.")
        case "up-to-date":
            return qsTr("This Tavern is already the newest version.")
        }
        return qsTr("The new version could not be installed. This version keeps working.")
    }

    // The one sentence for the current state.
    function line() {
        if (working)
            return progressLine()
        if (update.stage === TavernUpdate.Failed)
            return failureLine()
        if (update.stage === TavernUpdate.Cancelled)
            return qsTr("The update was stopped. This version keeps working.")
        if (updatesInPlace && blocked)
            return blockedLine()
        return offerLine()
    }
}
