// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The focus ring: solid 1px bone, 1px outside the control. Put it inside a
// control and bind `shown` to its visualFocus / activeFocus.
Rectangle {
    property bool shown: false
    property real controlRadius: Theme.radius

    visible: shown
    anchors.fill: parent
    anchors.margins: -2
    radius: controlRadius > 0 ? controlRadius + 2 : 0
    color: "transparent"
    border.width: 1
    border.color: Theme.bone
    z: 100
}
