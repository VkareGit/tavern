// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// The window's fixed colours and shapes: a dark, warm-neutral ground on
// which the Omarchy accent (theme.accent) is the only strong colour. Kept
// apart from Theme, which only carries what the desktop decides. Every text
// colour here reads at 4.5:1 or better on `window` and on `glass` (a test
// measures the rendered window).
QtObject {
    readonly property color window: "#0e0e10"
    readonly property color raised: "#18181c"
    readonly property color raisedHover: "#222228"
    // Panels that sit on the illustration: dark enough that their text
    // reads whatever part of the picture is underneath.
    readonly property color glass: Qt.rgba(0.075, 0.075, 0.087, 0.86)
    readonly property color glassHover: Qt.rgba(0.13, 0.13, 0.15, 0.92)
    readonly property color line: "#2b2b32"
    readonly property color lineStrong: "#3d3d46"
    readonly property color text: "#efeff2"
    readonly property color muted: "#b4b4be"
    readonly property color faint: "#9a9aa4"
    readonly property color danger: "#f0595e"
    readonly property color dangerInk: "#ff9295"
    readonly property color warning: "#f2b35b"

    // Rounded on purpose, whatever Hyprland's window rounding is
    // (decision 11): soft cards and pill buttons.
    readonly property int cardRadius: 18
    readonly property int fieldRadius: 12
}
