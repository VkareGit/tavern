// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Window

// The app icon in the window: the colour icon from design/icon, shown from
// its PNG exports (no SVG image plugin needed), the smallest one that still
// has a pixel for every device pixel at this size and the screen's scale.
// The one-colour variant (tavern-symbolic.svg) was tried here first: at 28
// px on a scale-1 screen its ace closes up into a blot, while the colour
// mug still reads as a mug with a card.
Item {
    id: mark
    implicitWidth: 28
    implicitHeight: 28

    Image {
        objectName: "appMarkImage"
        readonly property var sizes: [32, 64, 128, 256]
        readonly property int wanted: Math.ceil(Math.max(mark.width, mark.height) * Screen.devicePixelRatio)
        anchors.fill: parent
        source: "qrc:/tavern/app/icons/tavern-" + (sizes.find(size => size >= wanted) ?? 256) + ".png"
        fillMode: Image.PreserveAspectFit
        smooth: true
        mipmap: true
    }
}
