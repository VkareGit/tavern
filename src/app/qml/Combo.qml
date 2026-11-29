// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as Basic

// A rounded drop-down list in the window's look (game language, frame rate
// limit). The Basic style's list is used, like TextBox, so the shape is the
// window's own. Keyboard: Up and Down change the value without opening the
// list; Space opens it, Enter picks, Esc closes. Every change is reported
// through `activated`, as with any ComboBox.
Basic.ComboBox {
    id: combo
    implicitHeight: 42
    leftPadding: 14
    rightPadding: 40
    font.pixelSize: 14
    hoverEnabled: true

    contentItem: Text {
        text: combo.displayText
        font: combo.font
        color: Ink.text
        verticalAlignment: Text.AlignVCenter
        horizontalAlignment: Text.AlignLeft
        elide: Text.ElideRight
    }

    indicator: Icon {
        x: combo.mirrored ? 14 : combo.width - width - 14
        y: (combo.height - height) / 2
        name: "chevronDown"
        width: 16
        height: 16
        color: Ink.muted
    }

    background: Rectangle {
        implicitWidth: 220
        radius: Ink.fieldRadius
        color: combo.hovered ? Ink.raisedHover : Ink.window
        border.width: combo.activeFocus ? 2 : 1
        border.color: combo.activeFocus ? theme.accentInk : Ink.lineStrong
    }

    delegate: Basic.ItemDelegate {
        id: entry
        required property var modelData
        required property int index
        width: ListView.view ? ListView.view.width : implicitWidth
        implicitHeight: 38
        leftPadding: 12
        highlighted: combo.highlightedIndex === index
        contentItem: Text {
            text: entry.modelData[combo.textRole]
            font.pixelSize: 14
            font.weight: combo.currentIndex === entry.index ? Font.DemiBold : Font.Normal
            color: combo.currentIndex === entry.index ? theme.accentInk : Ink.text
            verticalAlignment: Text.AlignVCenter
            horizontalAlignment: Text.AlignLeft
            elide: Text.ElideRight
        }
        background: Rectangle {
            radius: 8
            color: entry.highlighted || entry.hovered ? Ink.raisedHover : "transparent"
        }
    }

    popup: Basic.Popup {
        y: combo.height + 6
        width: combo.width
        // At most about eight entries, and never past the window's edge.
        height: Math.min(contentItem.implicitHeight + topPadding + bottomPadding, 320,
                         combo.Window.height - topMargin - bottomMargin)
        topMargin: 12
        bottomMargin: 12
        padding: 6
        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: combo.popup.visible ? combo.delegateModel : null
            currentIndex: combo.highlightedIndex
            boundsBehavior: Flickable.StopAtBounds
            Basic.ScrollIndicator.vertical: Basic.ScrollIndicator {}
        }
        background: Rectangle {
            radius: 14
            color: Ink.raised
            border.width: 1
            border.color: Ink.lineStrong
        }
    }
}
