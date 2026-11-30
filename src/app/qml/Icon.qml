// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Shapes

// A small line icon drawn on a 24-unit grid, so it takes any colour and
// stays sharp at any scale. The shapes are drawn for Tavern (no icon font
// or third-party set). Icons that point (log in, log out, back) turn round
// in right-to-left languages.
Item {
    id: icon
    property string name
    property color color: Ink.text
    property real strokeWidth: 2
    implicitWidth: 18
    implicitHeight: 18

    readonly property var strokes: ({
        install: "M12 3.5v12M7 10.5l5 5 5-5M4.5 20h15",
        update: "M19.5 11a7.5 7.5 0 0 0-13.6-4.3L4 9M4 4.5V9h4.5M4.5 13a7.5 7.5 0 0 0 13.6 4.3L20 15M20 19.5V15h-4.5",
        cancel: "M6.5 6.5l11 11M17.5 6.5l-11 11",
        logIn: "M14 4h4a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2h-4M9.5 16.5L14 12 9.5 7.5M14 12H3.5",
        logOut: "M10 4H6a2 2 0 0 0-2 2v12a2 2 0 0 0 2 2h4M15.5 16.5L20 12l-4.5-4.5M20 12H9.5",
        verify: "M12 3l7.5 3v5.5c0 4.6-3.1 8-7.5 9.5-4.4-1.5-7.5-4.9-7.5-9.5V6zM8.8 12.2l2.2 2.2 4.4-4.4",
        settings: "M4 7h7.8M16.2 7H20M4 17h3.8M12.2 17H20M14 4.8a2.2 2.2 0 1 1 0 4.4a2.2 2.2 0 1 1 0-4.4zM10 14.8a2.2 2.2 0 1 1 0 4.4a2.2 2.2 0 1 1 0-4.4z",
        help: "M9.2 9.2a2.9 2.9 0 1 1 4.1 2.6c-.8.4-1.3 1.1-1.3 2v.7M12 17.8v.1",
        back: "M14.5 5.5L8 12l6.5 6.5",
        chevronDown: "M6.5 9.5l5.5 5.5 5.5-5.5",
        chevronUp: "M6.5 14.5L12 9l5.5 5.5",
        check: "M5 12.5l4.5 4.5L19 7.5",
        warning: "M12 4.5L2.8 19.5h18.4zM12 10v4.2M12 16.9v.1",
        folder: "M3.5 7.5a2 2 0 0 1 2-2h3.8l2 2.3h7.2a2 2 0 0 1 2 2v7.7a2 2 0 0 1-2 2h-13a2 2 0 0 1-2-2z",
        external: "M13.5 4.5h6v6M19.5 4.5l-8 8M17.5 13.5v4a2 2 0 0 1-2 2h-9a2 2 0 0 1-2-2v-9a2 2 0 0 1 2-2h4"
    })
    readonly property var fills: ({
        play: "M8 5.2v13.6a1 1 0 0 0 1.5.86l11-6.8a1 1 0 0 0 0-1.72l-11-6.8A1 1 0 0 0 8 5.2z",
        stop: "M7.5 6h9A1.5 1.5 0 0 1 18 7.5v9a1.5 1.5 0 0 1-1.5 1.5h-9A1.5 1.5 0 0 1 6 16.5v-9A1.5 1.5 0 0 1 7.5 6z"
    })
    readonly property bool mirrored: Qt.application.layoutDirection === Qt.RightToLeft
                                     && ["logIn", "logOut", "back"].indexOf(name) >= 0

    Shape {
        width: 24
        height: 24
        preferredRendererType: Shape.CurveRenderer
        // Scaled from the grid's corner; a mirrored icon is flipped and
        // moved back into its box.
        transform: [
            Scale {
                xScale: icon.width / 24 * (icon.mirrored ? -1 : 1)
                yScale: icon.height / 24
            },
            Translate { x: icon.mirrored ? icon.width : 0 }
        ]
        ShapePath {
            strokeColor: icon.strokes[icon.name] !== undefined ? icon.color : "transparent"
            strokeWidth: icon.strokeWidth
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            fillColor: "transparent"
            PathSvg { path: icon.strokes[icon.name] ?? "" }
        }
        ShapePath {
            strokeColor: "transparent"
            strokeWidth: -1
            fillColor: icon.fills[icon.name] !== undefined ? icon.color : "transparent"
            PathSvg { path: icon.fills[icon.name] ?? "" }
        }
    }
}
