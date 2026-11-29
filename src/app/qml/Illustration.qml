// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Shapes

// The tavern picture. Its edges already fall off to the window's colour, so
// it is laid on the ground without a frame. It dims while the game runs or
// an install works (the window then is a status display, not an invitation),
// and its fire may flicker: a soft warm glow over the hearth whose strength
// wanders a little several times a second. The flicker stops whenever the
// window is hidden, the game is running or the setting is off, so an idle
// Tavern does not keep redrawing.
Item {
    id: art
    property string choice: "fireside"
    property bool dimmed: false
    property bool flicker: false
    property bool mirrored: false
    readonly property var entry: Illustrations.entry(choice)

    Image {
        id: picture
        objectName: "illustrationImage"
        anchors.fill: parent
        source: art.entry.source
        fillMode: Image.PreserveAspectCrop
        mirror: art.mirrored
        smooth: true
        mipmap: true
        // Compiled in, so a synchronous load costs nothing and the first
        // frame already has the picture.
        asynchronous: false
        opacity: art.dimmed ? 0.4 : 1
        Behavior on opacity { NumberAnimation { duration: 700; easing.type: Easing.InOutQuad } }
    }

    Shape {
        id: glow
        objectName: "firelight"
        readonly property real radius: art.width * art.entry.fireRadius
        x: art.width * (art.mirrored ? 1 - art.entry.fireX : art.entry.fireX) - radius
        y: art.height * art.entry.fireY - radius
        width: radius * 2
        height: radius * 2
        visible: art.flicker
        opacity: 0
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeWidth: -1
            fillGradient: RadialGradient {
                centerX: glow.radius; centerY: glow.radius; centerRadius: glow.radius
                focalX: glow.radius; focalY: glow.radius
                GradientStop { position: 0; color: Qt.rgba(1, 0.68, 0.32, 0.30) }
                GradientStop { position: 0.55; color: Qt.rgba(1, 0.55, 0.22, 0.10) }
                GradientStop { position: 1; color: Qt.rgba(1, 0.5, 0.2, 0) }
            }
            PathAngleArc {
                centerX: glow.radius; centerY: glow.radius
                radiusX: glow.radius; radiusY: glow.radius
                startAngle: 0; sweepAngle: 360
            }
        }
    }

    // Small direct steps rather than an animation: about nine redraws a
    // second, where a smooth fade would redraw at the full frame rate. Real
    // firelight jumps like this anyway.
    Timer {
        interval: 110
        repeat: true
        running: art.flicker && art.visible && Qt.application.state === Qt.ApplicationActive
        onRunningChanged: if (!running) glow.opacity = 0
        // A random walk between 0.45 and 1: steady enough to read as a fire,
        // not a blink.
        onTriggered: glow.opacity = Math.max(0.45, Math.min(1, glow.opacity + (Math.random() - 0.5) * 0.3))
    }
}
