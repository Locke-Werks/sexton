// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
B.TextField {
    id: control

    // Shown under the field in the error colour; empty when valid.
    property string error

    implicitHeight: Metrics.controlHeight
    leftPadding: Metrics.unit
    rightPadding: Metrics.unit
    font.family: Theme.font
    font.pixelSize: Metrics.fontBody
    color: activeFocus ? Theme.bone : Theme.text
    placeholderTextColor: Theme.dim
    selectionColor: Metrics.selection
    selectedTextColor: Theme.selectedText
    selectByMouse: true

    // Inputs carry an `edge` border so they read as controls; focused, the
    // border turns bone and the typed text with it.
    background: Rectangle {
        radius: Metrics.radius
        color: Theme.surface
        border.width: 1
        border.color: control.error.length > 0 ? Theme.crimson : control.activeFocus ? Theme.bone : Theme.edge
    }
}
