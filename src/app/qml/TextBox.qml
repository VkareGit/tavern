// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as Basic

// A rounded text field in the window's look. The Basic style's field is used
// because its placeholder is plain text that a custom background does not
// disturb. `problem` turns the outline red; the message under it is the
// caller's.
Basic.TextField {
    id: field
    property bool problem: false
    implicitHeight: 42
    leftPadding: 14
    rightPadding: 14
    font.pixelSize: 14
    font.family: "monospace"
    color: Ink.text
    placeholderTextColor: Ink.faint
    selectionColor: theme.accent
    selectedTextColor: theme.accentForeground
    selectByMouse: true
    horizontalAlignment: Text.AlignLeft
    background: Rectangle {
        radius: Ink.fieldRadius
        color: Ink.window
        border.width: field.activeFocus || field.problem ? 2 : 1
        border.color: field.problem ? Ink.danger : field.activeFocus ? theme.accentInk : Ink.lineStrong
    }
}
