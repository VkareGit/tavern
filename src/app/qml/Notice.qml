// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A problem with the settings themselves (they could not be written or
// read): what happened, what it means, a button to act and the details
// folded away.
Rectangle {
    id: notice
    property string title
    property string body
    property string details
    property string actionText
    property string actionIcon
    property bool detailsShown: false
    signal action()

    implicitHeight: content.implicitHeight + 36
    radius: Ink.cardRadius
    color: Qt.rgba(0.12, 0.09, 0.05, 0.95)
    border.width: 1
    border.color: Qt.rgba(Ink.warning.r, Ink.warning.g, Ink.warning.b, 0.45)

    ColumnLayout {
        id: content
        anchors.fill: parent
        anchors.margins: 18
        anchors.leftMargin: 20
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Icon {
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: 1
                name: "warning"
                width: 20
                height: 20
                color: Ink.warning
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: notice.title
                    color: Ink.text
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: notice.body
                    color: Ink.muted
                    font.pixelSize: 13
                    lineHeight: 1.1
                    wrapMode: Text.Wrap
                }
            }
        }
        Flow {
            Layout.fillWidth: true
            Layout.leftMargin: 32
            spacing: 8
            ActionButton {
                objectName: notice.objectName + "Action"
                text: notice.actionText
                iconName: notice.actionIcon
                onClicked: notice.action()
            }
            ActionButton {
                objectName: notice.objectName + "Details"
                visible: notice.details !== ""
                text: notice.detailsShown ? qsTr("Hide details") : qsTr("Show details")
                iconName: notice.detailsShown ? "chevronUp" : "chevronDown"
                onClicked: notice.detailsShown = !notice.detailsShown
            }
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 32
            visible: notice.detailsShown && notice.details !== ""
            implicitHeight: detailsText.implicitHeight + 20
            radius: Ink.fieldRadius
            color: Qt.rgba(0, 0, 0, 0.35)
            TextEdit {
                id: detailsText
                anchors.fill: parent
                anchors.margins: 10
                text: notice.details
                readOnly: true
                selectByMouse: true
                color: Ink.muted
                font.family: "monospace"
                font.pixelSize: 12
                wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
            }
        }
    }
}
