// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// Where the settings stand, in the page header: a short "Saved" with a check
// after every write, fading back to a quiet note; "Not saved" when a write
// failed; "Not saving" while the file could not be read.
Rectangle {
    id: status
    property var store
    // True for a moment after each successful write.
    property bool justSaved: false
    readonly property int state_: store.saveState

    implicitWidth: row.implicitWidth + 24
    implicitHeight: 32
    radius: height / 2
    color: state_ === Settings.Saved && !justSaved ? "transparent" : Ink.glass
    border.width: state_ === Settings.Saved && !justSaved ? 0 : 1
    border.color: state_ === Settings.Saved ? Ink.line : Qt.rgba(Ink.danger.r, Ink.danger.g, Ink.danger.b, 0.5)

    Connections {
        target: status.store
        function onSaveCountChanged() {
            status.justSaved = true
            fade.restart()
        }
    }
    Timer { id: fade; interval: 2600; onTriggered: status.justSaved = false }

    RowLayout {
        id: row
        anchors.centerIn: parent
        spacing: 6
        Icon {
            visible: status.state_ !== Settings.Saved || status.justSaved
            name: status.state_ === Settings.Saved ? "check" : "warning"
            width: 16
            height: 16
            color: status.state_ === Settings.Saved ? theme.accentInk
                 : status.state_ === Settings.Failed ? Ink.dangerInk : Ink.warning
        }
        Label {
            objectName: "saveStatusText"
            text: status.state_ === Settings.Failed ? qsTr("Not saved")
                : status.state_ === Settings.Unreadable ? qsTr("Not saving")
                : status.justSaved ? qsTr("Saved")
                : qsTr("Changes are saved as you make them")
            color: status.state_ === Settings.Failed ? Ink.dangerInk
                 : status.state_ === Settings.Unreadable ? Ink.warning
                 : status.justSaved ? Ink.text : Ink.faint
            font.pixelSize: 13
        }
    }
}
