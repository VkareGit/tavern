pragma Singleton
import QtQuick

// The window's fixed colours: a dark, quiet ground on which the Omarchy
// accent (theme.accent) is the only colour. Kept apart from Theme, which only
// carries what the desktop decides.
QtObject {
    readonly property color window: "#0e0e10"
    readonly property color raised: "#16161a"
    readonly property color line: "#27272d"
    readonly property color text: "#ececf0"
    readonly property color muted: "#a0a0aa"
    readonly property color faint: "#6c6c76"
    readonly property color danger: "#f0595e"
}
