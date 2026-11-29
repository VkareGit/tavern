// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A switch for an on/off setting. Material keeps a margin around its track;
// without it the track lines up with the right edge of the lists and pills
// in the other rows.
Switch {
    leftPadding: 0
    rightPadding: 0
    topPadding: 0
    bottomPadding: 0
    leftInset: 0
    rightInset: 0
}
