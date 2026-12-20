// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
// Icon button for toolbars, with an optional label and a tooltip. The
// tooltip names the shortcut, if there is one.
B.AbstractButton {
    id: control

    property string glyph
    property string tip
    property string shortcutText
    property bool showText: false

    implicitHeight: Metrics.controlHeight
    implicitWidth: showText ? row.implicitWidth + 2 * Metrics.unit : Metrics.controlHeight
    focusPolicy: Qt.TabFocus
    hoverEnabled: true
    opacity: enabled ? 1 : 0.4

    B.ToolTip.visible: hovered && (tip.length > 0 || !showText)
    B.ToolTip.delay: 600
    B.ToolTip.text: (tip.length > 0 ? tip : text) + (shortcutText.length > 0 ? "  (" + shortcutText + ")" : "")

    background: Rectangle {
        radius: Metrics.radius
        color: control.down || control.checked ? Theme.boneWash : control.hovered ? Theme.surface2 : "transparent"
        Behavior on color { ColorAnimation { duration: Theme.hoverMs } }
        FocusRing { shown: control.visualFocus }
    }

    // The control sizes its contentItem itself, which overrides anchors set
    // on it, so the row is centred inside a plain item instead.
    padding: 0
    contentItem: Item {
    Row {
        id: row
        spacing: Metrics.unit * 0.75
        anchors.centerIn: parent
        Glyph {
            glyph: control.glyph
            visible: control.glyph.length > 0
            color: control.checked ? Theme.bone : Theme.dim
            anchors.verticalCenter: parent.verticalCenter
        }
        Label {
            text: control.text
            visible: control.showText
            anchors.verticalCenter: parent.verticalCenter
        }
    }
    }
}
