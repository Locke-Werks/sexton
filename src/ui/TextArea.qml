// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
// A scrolling multi-line text field. `wrap` breaks long lines; off, the
// field scrolls sideways instead.
B.ScrollView {
    id: root
    SmoothWheel { flick: root.contentItem }

    property alias text: area.text
    property alias textArea: area
    property alias placeholderText: area.placeholderText
    property alias readOnly: area.readOnly
    property bool mono: false
    property bool wrap: false

    implicitWidth: 420
    implicitHeight: 180
    clip: true

    background: Rectangle {
        radius: Metrics.radius
        color: Metrics.surfaceSunken
        border.width: 1
        border.color: area.activeFocus ? Metrics.focus : Metrics.line
    }

    B.TextArea {
        id: area
        padding: Metrics.unit
        font.family: root.mono ? Theme.mono : Theme.font
        font.pixelSize: Metrics.fontBody
        color: Theme.text
        placeholderTextColor: Theme.dim
        selectionColor: Metrics.selection
        selectedTextColor: Theme.text
        selectByMouse: true
        wrapMode: root.wrap ? TextEdit.Wrap : TextEdit.NoWrap
        background: null
    }
}
