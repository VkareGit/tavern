// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A failure, said plainly: what went wrong and what to do, a button for the
// fix when it is not the main button's job, and the engine's own message
// (which names the host, file or version) folded away under "Show details",
// selectable so it can be copied into a bug report.
Rectangle {
    id: panel
    property string title
    property string message
    property string advice
    property string fixText
    property string fixIcon
    property string fixToolTip
    property bool detailsShown: false
    signal fix()
    signal dismissed()
    // The parts' names for the tests: the main page's panel keeps the
    // plain ones; another panel (the folder's, task 70) prefixes its own.
    readonly property string part: objectName === "" || objectName === "errorPanel" ? "error" : objectName

    // A new failure starts folded.
    onMessageChanged: detailsShown = false

    implicitHeight: content.implicitHeight + 36
    radius: Ink.cardRadius
    color: Qt.rgba(0.11, 0.06, 0.065, 0.92)
    border.width: 1
    border.color: Qt.rgba(Ink.danger.r, Ink.danger.g, Ink.danger.b, 0.45)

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
                color: Ink.dangerInk
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                Label {
                    objectName: panel.part + "Title"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: panel.title
                    color: Ink.text
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                }
                Label {
                    objectName: panel.part + "Advice"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: panel.advice
                    color: Ink.muted
                    font.pixelSize: 13
                    lineHeight: 1.1
                    wrapMode: Text.Wrap
                }
            }
            IconButton {
                objectName: panel.part === "error" ? "dismissErrorButton" : panel.part + "DismissButton"
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: -6
                Layout.rightMargin: -6
                implicitWidth: 32
                implicitHeight: 32
                iconName: "cancel"
                toolTipText: qsTr("Dismiss (Esc)")
                onClicked: panel.dismissed()
            }
        }

        Flow {
            Layout.fillWidth: true
            Layout.leftMargin: 32
            spacing: 8
            // From the inputs, not the buttons' own visibility, which is false
            // while this row is hidden and would keep it hidden.
            visible: panel.fixText !== "" || panel.message !== ""
            ActionButton {
                id: fixButton
                objectName: panel.part + "FixButton"
                visible: panel.fixText !== ""
                text: panel.fixText
                iconName: panel.fixIcon
                toolTipText: panel.fixToolTip
                onClicked: panel.fix()
            }
            ActionButton {
                id: detailsButton
                objectName: panel.part + "DetailsButton"
                visible: panel.message !== ""
                text: panel.detailsShown ? qsTr("Hide details") : qsTr("Show details")
                iconName: panel.detailsShown ? "chevronUp" : "chevronDown"
                onClicked: panel.detailsShown = !panel.detailsShown
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.leftMargin: 32
            visible: panel.detailsShown && panel.message !== ""
            implicitHeight: details.implicitHeight + 20
            radius: Ink.fieldRadius
            color: Qt.rgba(0, 0, 0, 0.35)
            TextEdit {
                id: details
                objectName: panel.part + "Message"
                anchors.fill: parent
                anchors.margins: 10
                text: panel.message
                readOnly: true
                selectByMouse: true
                color: Ink.muted
                selectionColor: theme.accent
                selectedTextColor: theme.accentForeground
                font.family: "monospace"
                font.pixelSize: 12
                wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
            }
        }
    }
}
