// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
B.CheckBox {
    id: control

    hoverEnabled: true
    font.family: Theme.font
    font.pixelSize: Metrics.fontBody
    spacing: Metrics.unit
    opacity: enabled ? 1 : 0.4

    indicator: Rectangle {
        implicitWidth: 18
        implicitHeight: 18
        x: control.leftPadding
        y: (control.height - height) / 2
        radius: 3
        color: control.checked ? Theme.bone : "transparent"
        border.width: 1
        border.color: control.checked ? Theme.bone : Theme.edge
        FocusRing { shown: control.visualFocus; controlRadius: 3 }
        Glyph {
            anchors.centerIn: parent
            glyph: control.checkState === Qt.PartiallyChecked ? "" : ""
            size: 12
            color: Theme.boneInk
            visible: control.checkState !== Qt.Unchecked
        }
    }

    contentItem: Label {
        text: control.text
        font: control.font
        leftPadding: control.indicator.width + control.spacing
    }
}
