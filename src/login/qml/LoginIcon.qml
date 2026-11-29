// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Shapes

// A small line icon on a 24-unit grid, drawn for the login view in the same
// way as the window's own icons (src/app/qml/Icon.qml), so the area needs
// nothing from src/app.
Item {
    id: icon
    property string name
    property color color: "#efeff2"
    property real strokeWidth: 2
    implicitWidth: 18
    implicitHeight: 18

    readonly property var strokes: ({
        lock: "M6.5 11h11v8.5h-11zM8.8 11V8a3.2 3.2 0 0 1 6.4 0v3",
        logIn: "M14 4h4a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2h-4M9.5 16.5L14 12 9.5 7.5M14 12H3.5",
        logOut: "M10 4H6a2 2 0 0 0-2 2v12a2 2 0 0 0 2 2h4M15.5 16.5L20 12l-4.5-4.5M20 12H9.5",
        external: "M13.5 4.5H19.5V10.5M19.5 4.5L11 13M17 14v4.5a1.5 1.5 0 0 1-1.5 1.5h-10A1.5 1.5 0 0 1 4 18.5v-10A1.5 1.5 0 0 1 5.5 7H10",
        swap: "M5 8.5h13M14.5 5L18 8.5 14.5 12M19 15.5H6M9.5 12L6 15.5 9.5 19",
        retry: "M19.5 11a7.5 7.5 0 1 0-2.2 5.3M19.5 5v6h-6",
        cancel: "M6.5 6.5l11 11M17.5 6.5l-11 11",
        check: "M5 12.5l4.5 4.5L19 7.5",
        warning: "M12 4.5L2.8 19.5h18.4zM12 10v4.2M12 16.9v.1",
        back: "M14.5 5.5L8 12l6.5 6.5",
        help: "M9.2 9.2a2.9 2.9 0 1 1 4.1 2.6c-.8.4-1.3 1.1-1.3 2v.7M12 17.8v.1"
    })
    // Icons that point turn round in right-to-left languages, as the
    // window's own (src/app/qml/Icon.qml).
    readonly property bool mirrored: Qt.application.layoutDirection === Qt.RightToLeft
                                     && ["logIn", "logOut", "back"].indexOf(name) >= 0

    Shape {
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        transform: [
            Scale { xScale: icon.width / 24 * (icon.mirrored ? -1 : 1); yScale: icon.height / 24 },
            Translate { x: icon.mirrored ? icon.width : 0 }
        ]
        ShapePath {
            strokeColor: icon.color
            strokeWidth: icon.strokeWidth
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: icon.strokes[icon.name] || "" }
        }
    }
}
