// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// Why a folder cannot be the Tavern folder, or why it is a tight fit, in
// one plain sentence (the kinds of src/locations/foldercheck.h). A refusal
// is a soft red card; a warning, which the person may accept, an amber one.
// A folder reached through a link offers its real place as a button, and
// a folder that cannot be used as it is offers a new folder inside it (the
// check's suggestion) the same way.
Rectangle {
    id: panel
    property int finding: FolderState.None
    property int warning: FolderState.None
    property string realPath
    property string suggestion
    property real freeBytes: -1
    property real neededBytes: 0
    property real downloadBytes: 0
    readonly property bool refused: finding !== FolderState.None
    signal useReal()
    signal useSuggestion()

    visible: refused || warning !== FolderState.None
    implicitHeight: content.implicitHeight + 32
    radius: Ink.cardRadius
    color: refused ? Qt.rgba(0.11, 0.06, 0.065, 0.92) : Qt.rgba(0.12, 0.09, 0.05, 0.95)
    border.width: 1
    border.color: refused ? Qt.rgba(Ink.danger.r, Ink.danger.g, Ink.danger.b, 0.45)
                          : Qt.rgba(Ink.warning.r, Ink.warning.g, Ink.warning.b, 0.45)

    function size(bytes) {
        return translator.language, Qt.locale().formattedDataSize(bytes, 1, Locale.DataSizeSIFormat)
    }

    function title() {
        if (refused)
            return qsTr("Tavern cannot use this folder.")
        return qsTr("Space is tight there.")
    }

    function sentence() {
        switch (refused ? finding : warning) {
        case FolderState.NotAbsolute: return qsTr("Choose a folder with the button, or give its full path.")
        case FolderState.Root: return qsTr("That is the top folder of the whole system. Choose a folder of your own, inside your home folder.")
        case FolderState.Home: return qsTr("That is your home folder itself. Choose a folder inside it.")
        case FolderState.ContainsHome: return qsTr("That folder holds your home folder. Choose a folder inside your home folder instead.")
        case FolderState.ThroughLink: return qsTr("This folder is really at %1 and is reached through a shortcut. Use that place instead, so you always know where the game is.").arg(realPath)
        case FolderState.InsideGame: return qsTr("That folder is inside the game's own files. Choose a folder outside them.")
        case FolderState.InsideStore: return qsTr("That folder is inside Tavern's download store. Choose a folder outside it.")
        case FolderState.SameAsCurrent: return qsTr("Tavern already keeps everything there.")
        case FolderState.InsideCurrent: return qsTr("That folder is inside the Tavern folder itself. Choose a folder outside it.")
        case FolderState.ContainsCurrent: return qsTr("That folder holds the Tavern folder. Choose an empty folder or a new one.")
        case FolderState.NotADirectory: return qsTr("That is a file, not a folder.")
        case FolderState.Foreign: return qsTr("That folder already holds other files. Choose an empty folder or a new one, so nothing of yours gets mixed in with the game.")
        case FolderState.NotEmpty: return qsTr("That folder is not empty. Choose an empty folder or a new one.")
        case FolderState.TargetIsMount: return qsTr("That place is a disk's own top folder. Choose a new folder inside it.")
        case FolderState.NotWritable: return qsTr("Tavern may not save files there. Choose a folder you own, for example in your home folder.")
        case FolderState.NoHardLinks: return qsTr("This kind of disk (often a USB stick or a memory card) cannot hold the game the way Tavern updates it. Choose a folder on another disk.")
        case FolderState.NoSymlinks: return qsTr("This kind of disk cannot keep the game's login. Choose a folder on another disk.")
        case FolderState.NoRoom: return qsTr("There is not enough free space there: the game needs about %1, and %2 is free.").arg(size(neededBytes)).arg(size(Math.max(0, freeBytes)))
        case FolderState.LittleRoom: return qsTr("The game fits, but while it downloads Tavern needs about %1 more for a while, and only %2 is free. You can go on, or choose a folder on a roomier disk.").arg(size(downloadBytes)).arg(size(Math.max(0, freeBytes)))
        }
        return ""
    }

    ColumnLayout {
        id: content
        anchors.fill: parent
        anchors.margins: 16
        anchors.leftMargin: 18
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Icon {
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: 1
                name: "warning"
                width: 20
                height: 20
                color: panel.refused ? Ink.dangerInk : Ink.warning
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Label {
                    objectName: "folderCheckTitle"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: panel.title()
                    color: Ink.text
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                }
                Label {
                    objectName: "folderCheckSentence"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: panel.sentence()
                    color: Ink.muted
                    font.pixelSize: 13
                    lineHeight: 1.1
                    wrapMode: Text.Wrap
                }
            }
        }
        ActionButton {
            // One per panel (the first run's and the move's are both loaded).
            objectName: panel.objectName === "" ? "useSuggestionButton" : panel.objectName + "UseSuggestion"
            Layout.leftMargin: 32
            visible: panel.refused && panel.suggestion !== ""
            text: qsTr("Use %1").arg(panel.suggestion)
            iconName: "folder"
            tone: theme.accentInk
            onClicked: panel.useSuggestion()
        }
        ActionButton {
            // One per panel, as above.
            objectName: panel.objectName === "" ? "useRealPathButton" : panel.objectName + "UseRealPath"
            Layout.leftMargin: 32
            visible: panel.finding === FolderState.ThroughLink && panel.realPath !== ""
            text: qsTr("Use the real place")
            iconName: "folder"
            onClicked: panel.useReal()
        }
    }
}
