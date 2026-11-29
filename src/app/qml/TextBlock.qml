// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as Basic

// The multi-line form of TextBox, for environment variables.
Basic.TextArea {
    id: area
    property bool problem: false
    implicitHeight: Math.max(96, contentHeight + topPadding + bottomPadding)
    padding: 12
    leftPadding: 14
    rightPadding: 14
    font.pixelSize: 14
    font.family: "monospace"
    color: Ink.text
    placeholderTextColor: Ink.faint
    selectionColor: theme.accent
    selectedTextColor: theme.accentForeground
    selectByMouse: true
    wrapMode: TextEdit.WrapAnywhere
    horizontalAlignment: Text.AlignLeft
    // Tab moves to the next control, as everywhere else in the window; a
    // variable line never needs a tab character.
    KeyNavigation.priority: KeyNavigation.BeforeItem
    Keys.onTabPressed: event => { nextItemInFocusChain(true).forceActiveFocus(Qt.TabFocusReason); event.accepted = true }
    Keys.onBacktabPressed: event => { nextItemInFocusChain(false).forceActiveFocus(Qt.BacktabFocusReason); event.accepted = true }
    background: Rectangle {
        radius: Ink.fieldRadius
        color: Ink.window
        border.width: area.activeFocus || area.problem ? 2 : 1
        border.color: area.problem ? Ink.danger : area.activeFocus ? theme.accentInk : Ink.lineStrong
    }
}
