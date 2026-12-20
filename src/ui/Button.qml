// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
// A text button. `kind` is "primary" (the one default action of a dialog or
// page), "secondary", or "danger" (deletes or overwrites something).
B.Button {
    id: control

    property string kind: "secondary"
    property string glyph

    implicitHeight: 32
    leftPadding: Metrics.unit * 1.75
    rightPadding: Metrics.unit * 1.75
    hoverEnabled: true
    font.family: Theme.font
    font.pixelSize: Metrics.fontBody
    font.weight: kind === "secondary" ? Font.Normal : Font.DemiBold

    // bone fill: the main, reversible action (one per view). crimson fill:
    // cannot be undone. Everything else: an `edge` outline.
    readonly property color fill: kind === "primary" ? Theme.bone : kind === "danger" ? Theme.crimson : "transparent"
    readonly property color ink: kind === "primary" ? Theme.boneInk : kind === "danger" ? Theme.crimsonInk : Theme.text

    contentItem: Row {
        spacing: Metrics.unit * 0.75
        Glyph {
            glyph: control.glyph
            visible: control.glyph.length > 0
            size: 14
            anchors.verticalCenter: parent.verticalCenter
        }
        Label {
            text: control.text
            font: control.font
            color: control.enabled ? control.ink : Theme.faint
            anchors.verticalCenter: parent.verticalCenter
        }
    }

    background: Rectangle {
        radius: Metrics.radius
        color: !control.enabled ? "transparent"
             : control.kind !== "secondary" ? control.fill
             : control.down ? Theme.boneWash : control.hovered ? Theme.hover : "transparent"
        border.width: 1
        border.color: !control.enabled ? Theme.line : control.kind === "secondary" ? Theme.edge : control.fill
        opacity: control.enabled && control.kind !== "secondary" && control.down ? 0.85 : 1
        Behavior on color { enabled: control.kind === "secondary"; ColorAnimation { duration: Theme.hoverMs } }
        FocusRing { shown: control.visualFocus }
    }
}
