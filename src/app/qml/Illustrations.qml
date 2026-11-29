// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// The pictures the window can show (Settings > Appearance). Each file is a
// resource named in illustrations.qrc, so another painting replaces one by
// changing a line there. `fire` is where the picture's fire burns, as a
// share of its width and height, for the firelight; `name` is what the
// settings list calls it.
QtObject {
    readonly property var all: [
        { id: "fireside", source: "qrc:/tavern/app/illustrations/fireside.png",
          fireX: 0.858, fireY: 0.42, fireRadius: 0.11 },
        { id: "hearth", source: "qrc:/tavern/app/illustrations/hearth.png",
          fireX: 0.672, fireY: 0.36, fireRadius: 0.12 },
        { id: "table", source: "qrc:/tavern/app/illustrations/table.png",
          fireX: 0.875, fireY: 0.14, fireRadius: 0.10 }
    ]

    function entry(id) {
        for (const item of all)
            if (item.id === id)
                return item
        return all[0]
    }
}
