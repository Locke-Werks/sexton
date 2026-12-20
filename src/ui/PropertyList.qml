// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
// Label and value pairs down a page (a device's driver, an event's fields).
// `model` is a list of { label, value, mono } objects; values are selectable
// so they can be copied.
GridLayout {
    id: list

    property var model: []

    columns: 2
    columnSpacing: Metrics.unit * 2
    rowSpacing: Metrics.unit * 0.75

    Repeater {
        model: list.model.length * 2
        delegate: Loader {
            required property int index
            readonly property var entry: list.model[Math.floor(index / 2)]
            readonly property bool isLabel: index % 2 === 0
            Layout.alignment: Qt.AlignTop | Qt.AlignLeft
            Layout.fillWidth: !isLabel
            sourceComponent: isLabel ? labelCell : valueCell
        }
    }

    Component {
        id: labelCell
        Label {
            text: parent ? parent.entry.label : ""
            dim: true
        }
    }
    Component {
        id: valueCell
        TextEdit {
            text: parent ? String(parent.entry.value ?? "") : ""
            readOnly: true
            selectByMouse: true
            wrapMode: TextEdit.Wrap
            color: Theme.text
            selectionColor: Metrics.selection
            font.family: parent && parent.entry.mono ? Theme.mono : Theme.font
            font.pixelSize: Metrics.fontBody
        }
    }
}
