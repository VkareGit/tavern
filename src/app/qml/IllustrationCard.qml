// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One picture to choose in the settings: a small rounded preview with its
// name; the chosen one has an accent ring and a check.
Button {
    id: card
    property url source
    property bool selected: false

    implicitWidth: 188
    implicitHeight: 106 + 34
    leftPadding: 0
    rightPadding: 0
    topPadding: 0
    bottomPadding: 0
    hoverEnabled: true
    // Material leaves a 6 px margin above and below its buttons' shapes;
    // these shapes are drawn to their full size.
    topInset: 0
    bottomInset: 0
    Accessible.role: Accessible.RadioButton
    Accessible.checked: selected
    Accessible.name: text

    contentItem: ColumnLayout {
        spacing: 8
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 106
            Rectangle {
                id: frame
                anchors.fill: parent
                radius: 14
                color: Ink.window
                clip: true
                Image {
                    anchors.fill: parent
                    source: card.source
                    // A preview needs only a small copy of the picture.
                    sourceSize.width: 400
                    fillMode: Image.PreserveAspectCrop
                    smooth: true
                    mipmap: true
                }
            }
            Rectangle {
                anchors.fill: parent
                anchors.margins: -3
                radius: 17
                color: "transparent"
                border.width: card.selected || card.visualFocus ? 2 : 1
                border.color: card.selected || card.visualFocus ? theme.accentInk
                            : card.hovered ? Ink.lineStrong : Ink.line
            }
            Rectangle {
                visible: card.selected
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 8
                width: 24
                height: 24
                radius: 12
                color: theme.accent
                Icon {
                    anchors.centerIn: parent
                    name: "check"
                    width: 15
                    height: 15
                    strokeWidth: 2.6
                    color: theme.accentForeground
                }
            }
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: card.text
            color: card.selected ? Ink.text : Ink.muted
            font.pixelSize: 13
            font.weight: card.selected ? Font.DemiBold : Font.Normal
            elide: Text.ElideRight
        }
    }
    background: Item {}
}
