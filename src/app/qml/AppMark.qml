import QtQuick
import QtQuick.Shapes

// The app icon, drawn from the same paths as icons/tavern.svg (a test keeps
// them equal) but in the live accent, so it follows a theme switch like the
// rest of the window. A placeholder until the icon is settled
// (task 41).
Item {
    id: mark
    property color color: theme.accent
    property color ink: Ink.window
    implicitWidth: 28
    implicitHeight: 28

    Rectangle {
        anchors.fill: parent
        radius: width * 14 / 64
        color: mark.color
    }
    Shape {
        width: 64
        height: 64
        preferredRendererType: Shape.CurveRenderer
        transform: Scale { xScale: mark.width / 64; yScale: mark.height / 64 }
        ShapePath {
            strokeWidth: -1
            fillColor: mark.ink
            PathSvg { path: "M17 27h24v18a7 7 0 0 1-7 7H24a7 7 0 0 1-7-7z" }
        }
        ShapePath {
            strokeWidth: -1
            fillColor: mark.ink
            PathSvg { path: "M15 28a6 6 0 0 1 7-8a7 7 0 0 1 12-2a6 6 0 0 1 9 6a4 4 0 0 1 0 4z" }
        }
        ShapePath {
            strokeColor: mark.ink
            strokeWidth: 4
            fillColor: "transparent"
            PathSvg { path: "M41 32h4a5 5 0 0 1 5 5v4a5 5 0 0 1-5 5h-4" }
        }
        ShapePath {
            strokeColor: mark.color
            strokeWidth: 2.5
            capStyle: ShapePath.RoundCap
            fillColor: "transparent"
            PathSvg { path: "M25 33v12M33 33v12" }
        }
    }
}
