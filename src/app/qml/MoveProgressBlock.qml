// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// A move of the Tavern folder as it goes, in the same card as an install's
// progress: what it does now, and how far the copy and its check are.
ProgressBlock {
    id: block
    readonly property var folder: backend.folder

    function size(bytes) {
        return translator.language, Qt.locale().formattedDataSize(bytes, 1, Locale.DataSizeSIFormat)
    }

    fraction: folder.moveTotal > 0 && (folder.moveStage === FolderState.Copying || folder.moveStage === FolderState.Comparing)
              ? folder.moveDone / folder.moveTotal : -1
    percentText: fraction >= 0 ? qsTr("%1%").arg(Number(Math.floor(fraction * 100)).toLocaleString(Qt.locale(), 'f', 0)) : ""
    firstLine: {
        switch (folder.moveStage) {
        case FolderState.Copying: return qsTr("Copying: %1 of %2").arg(size(folder.moveDone)).arg(size(folder.moveTotal))
        case FolderState.Comparing: return qsTr("Checking the copy: %1 of %2").arg(size(folder.moveDone)).arg(size(folder.moveTotal))
        case FolderState.Removing: return qsTr("Clearing the old folder…")
        case FolderState.Done: return qsTr("Done")
        }
        return qsTr("Getting ready…")
    }
    secondLine: ""
}
