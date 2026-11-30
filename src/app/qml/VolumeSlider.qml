// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A game volume: a slider from 0 to 100 percent and what it says
// now. `value` is the setting, or -1 when the game decides (the slider then
// rests at the game's own default, full, dimmed, and the words say so). A
// change is reported once the slider is let go, or at once from the
// keyboard (arrows, Home, End), so dragging does not write the settings file
// on every step. The round button next to it gives the volume back to the
// game.
Row {
    id: volume
    property int value: -1
    property string name
    signal changed(int value)
    signal cleared()

    spacing: 10

    Slider {
        id: slider
        objectName: volume.objectName === "" ? "" : volume.objectName + "Slider"
        anchors.verticalCenter: parent.verticalCenter
        width: 190
        from: 0
        to: 100
        // Steps of 5 for the keyboard; the value is rounded to them when it
        // is committed, not snapped while dragging (Material draws a dot per
        // step on a snapping slider's track).
        stepSize: 5
        snapMode: Slider.NoSnap
        value: volume.value < 0 ? 100 : volume.value
        opacity: volume.value < 0 && !pressed ? 0.55 : 1
        Accessible.name: volume.name
        readonly property int rounded: Math.round(value / 5) * 5
        function commit() {
            if (rounded !== volume.value)
                volume.changed(rounded)
        }
        onMoved: if (!pressed) commit()
        onPressedChanged: if (!pressed) commit()
    }
    // The words take what "Game decides" needs in the font the system
    // gives (wider in DejaVu Sans, the default of Debian and Ubuntu, than
    // in Liberation Sans), never less than "100%" did.
    TextMetrics {
        id: widest
        font: valueLabel.font
        text: translator.language, qsTr("Game decides")
    }
    Label {
        id: valueLabel
        objectName: volume.objectName === "" ? "" : volume.objectName + "Value"
        anchors.verticalCenter: parent.verticalCenter
        width: Math.max(92, Math.ceil(widest.advanceWidth) + 2)
        horizontalAlignment: Text.AlignRight
        // Reading translator.language re-runs the binding on a language change.
        text: translator.language, volume.value < 0 && !slider.pressed
              ? qsTr("Game decides")
              : qsTr("%1%").arg(Number(slider.rounded).toLocaleString(Qt.locale(), 'f', 0))
        color: volume.value < 0 ? Ink.muted : Ink.text
        font.pixelSize: 13
        elide: Text.ElideRight
    }
    IconButton {
        objectName: volume.objectName === "" ? "" : volume.objectName + "Reset"
        anchors.verticalCenter: parent.verticalCenter
        iconName: "update"
        enabled: volume.value >= 0
        opacity: enabled ? 1 : 0.35
        toolTipText: qsTr("Let the game decide")
        onClicked: volume.cleared()
    }
}
