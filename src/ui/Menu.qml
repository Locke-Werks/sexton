// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
// A context or drop-down menu drawn inside the window. Fill it with MenuItem
// and B.MenuSeparator (or kit's MenuSeparator); open with popup().
B.Menu {
    id: menu

    // A top-level window of its own, so a menu opened near an edge is not
    // cut off by the window it belongs to.
    popupType: B.Popup.Window
    padding: 4
    // The widest item, so shortcuts and long entries fit without a width set
    // by hand in every app.
    readonly property real widest: {
        let w = 0
        for (let i = 0; i < count; ++i) {
            const it = itemAt(i)
            if (it)
                w = Math.max(w, it.implicitWidth)
        }
        return w
    }
    implicitWidth: Math.max(200, widest + leftPadding + rightPadding)

    delegate: MenuItem {}

    // A floating layer: surface2, a line border, and the one shadow, lift
    // (0 18px 48px at 70% black), approximated with stacked translucent
    // rounded rects since the kit does not pull in QtQuick.Effects.
    background: Item {
        implicitWidth: 200
        Repeater {
            model: Theme.contrast ? 0 : 6
            Rectangle {
                required property int index
                anchors.fill: parent
                anchors.topMargin: 18 - index * 3 + 6
                anchors.bottomMargin: -18 - index * 4
                anchors.leftMargin: -index * 4
                anchors.rightMargin: -index * 4
                radius: Metrics.radius + index * 4
                color: "#000000"
                opacity: 0.12
            }
        }
        Rectangle {
            anchors.fill: parent
            radius: Metrics.radius
            color: Theme.surface2
            border.color: Theme.line
        }
    }
}
