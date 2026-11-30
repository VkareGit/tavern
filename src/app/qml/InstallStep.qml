// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Tavern

// The first run of a downloaded Tavern file: before the folder is chosen,
// one plain step offers to install Tavern on the computer (or to update the
// copy installed before), with "Just run it this time" beside it. While it
// installs it says so; afterwards it says where Tavern is and that the
// downloaded file can go, and the folder choice follows in the same window.
// Every decision is the backend's (thistavern.h).
Item {
    id: step
    objectName: "installStep"
    readonly property var self: backend.thisTavern
    readonly property bool updating: self.stage === ThisTavern.Idle ? self.offer === ThisTavern.Update
                                                                     : self.work === ThisTavern.Updating

    // What Enter does (the first-run page hands it on).
    function goOn() {
        if (installButton.visible)
            self.install()
        else if (continueButton.visible)
            self.dismiss()
    }
    function focusPrimary() {
        if (installButton.visible)
            installButton.forceActiveFocus(Qt.OtherFocusReason)
        else if (continueButton.visible)
            continueButton.forceActiveFocus(Qt.OtherFocusReason)
    }
    onVisibleChanged: if (visible) Qt.callLater(focusPrimary)
    Component.onCompleted: if (visible) Qt.callLater(focusPrimary)
    Connections {
        target: step.self
        function onChanged() { Qt.callLater(step.focusPrimary) }
    }

    function headline() {
        switch (self.stage) {
        case ThisTavern.Working:
            return updating ? qsTr("Updating Tavern") : qsTr("Installing Tavern")
        case ThisTavern.Done:
            return updating ? qsTr("Tavern is up to date") : qsTr("Tavern is installed")
        case ThisTavern.Failed:
            return updating ? qsTr("Tavern could not be updated") : qsTr("Tavern could not be installed")
        }
        return updating ? qsTr("A newer Tavern") : qsTr("Welcome to Tavern")
    }
    function detail() {
        switch (self.stage) {
        case ThisTavern.Working:
            return qsTr("This takes a few seconds.")
        case ThisTavern.Done:
            return qsTr("From now on you will find Tavern among your applications. It is kept in %1, so you can delete the file you downloaded.")
                    .arg(self.installedPath)
        case ThisTavern.Failed:
            return qsTr("Nothing else was changed. You can try again, or just run Tavern from this file.")
        }
        if (updating)
            return qsTr("Tavern %1 is installed on this computer, and this file is Tavern %2. Updating keeps your game, your login and your settings.")
                    .arg(self.installedVersion).arg(self.version)
        return qsTr("Install Tavern on this computer to add it to your applications, so you can start it like any other program.")
    }

    ColumnLayout {
        id: content
        x: 56
        y: Math.max(20, Math.min(56, (step.height - implicitHeight) / 2))
        width: Math.min(460, step.width * 0.5)
        spacing: 0

        Label {
            objectName: "installStepHeadline"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            text: step.headline()
            color: Ink.text
            font.pixelSize: 34
            font.weight: Font.DemiBold
            font.letterSpacing: -0.4
            lineHeight: 1.05
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "installStepDetail"
            Layout.fillWidth: true
            Layout.topMargin: 10
            horizontalAlignment: Text.AlignLeft
            text: step.detail()
            color: Ink.muted
            font.pixelSize: 15
            lineHeight: 1.15
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "installStepCommand"
            Layout.fillWidth: true
            Layout.topMargin: 8
            visible: step.self.stage === ThisTavern.Done && step.self.commandAvailable
            horizontalAlignment: Text.AlignLeft
            text: qsTr("You can also type %1 in a terminal.").arg("tavern")
            color: Ink.muted
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "installStepPackage"
            Layout.fillWidth: true
            Layout.topMargin: 8
            visible: step.self.stage === ThisTavern.Idle && step.self.packageToo && !step.updating
            horizontalAlignment: Text.AlignLeft
            text: qsTr("Tavern is also installed from your system's packages. Once this one is installed, your applications start it instead, until you remove it.")
            color: Ink.muted
            font.pixelSize: 13
            lineHeight: 1.1
            wrapMode: Text.Wrap
        }

        BusyIndicator {
            objectName: "installStepBusy"
            Layout.topMargin: 22
            visible: step.self.stage === ThisTavern.Working
            running: visible
            implicitWidth: 40
            implicitHeight: 40
        }

        ErrorPanel {
            objectName: "installStepError"
            Layout.fillWidth: true
            Layout.topMargin: 18
            visible: step.self.stage === ThisTavern.Failed
            title: step.updating ? qsTr("The installed Tavern was not updated.") : qsTr("Tavern was not installed.")
            message: step.self.failureDetail
            advice: qsTr("Check that your home folder has room and can be written to.")
            onDismissed: step.self.dismiss()
        }

        Notice {
            objectName: "installStepLeftAlone"
            Layout.fillWidth: true
            Layout.topMargin: 18
            visible: step.self.stage === ThisTavern.Done && step.self.leftAlone.length > 0
            title: qsTr("Some files were left as they were")
            body: qsTr("They have the names Tavern uses, but Tavern did not write them, so it did not replace them.")
            details: step.self.leftAlone.join("\n")
            actionText: qsTr("Continue")
            actionIcon: "check"
            onAction: step.self.dismiss()
        }

        Flow {
            objectName: "installStepActions"
            Layout.fillWidth: true
            Layout.topMargin: 22
            spacing: 10
            visible: step.self.stage !== ThisTavern.Working

            PrimaryButton {
                id: installButton
                objectName: "installStepInstall"
                visible: step.self.stage === ThisTavern.Idle || step.self.stage === ThisTavern.Failed
                text: step.self.stage === ThisTavern.Failed ? qsTr("Try again")
                    : step.updating ? qsTr("Update the installed Tavern to %1").arg(step.self.version)
                                    : qsTr("Install Tavern on this computer")
                iconName: step.updating ? "update" : "install"
                toolTipText: qsTr("Shortcut: %1").arg("Enter")
                onClicked: step.self.install()
            }
            PrimaryButton {
                id: continueButton
                objectName: "installStepContinue"
                visible: step.self.stage === ThisTavern.Done
                text: qsTr("Continue")
                iconName: "check"
                toolTipText: qsTr("Shortcut: %1").arg("Enter")
                onClicked: step.self.dismiss()
            }
            Item {
                visible: step.self.stage === ThisTavern.Idle || step.self.stage === ThisTavern.Failed
                implicitWidth: justRunButton.implicitWidth
                implicitHeight: installButton.implicitHeight
                width: implicitWidth
                height: implicitHeight
                ActionButton {
                    id: justRunButton
                    objectName: "installStepJustRun"
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Just run it this time")
                    onClicked: step.self.notNow()
                }
            }
        }
    }

}
