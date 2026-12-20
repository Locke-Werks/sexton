// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Sexton.Ui
import Sexton.Collections

// Custom actions editor. The app runs an action with model.run(row, paths).
Rectangle {
    id: root
    property alias model: actions
    property var selection: []
    property int editing: -1
    color: Theme.surface

    ActionsModel { id: actions }

    Column {
        anchors.fill: parent
        anchors.margins: Metrics.unit
        spacing: Metrics.unit
        Label { text: "custom actions"; font.pixelSize: Metrics.fontLarge; height: Metrics.toolbarHeight }
        ListView {
            id: list
            width: parent.width
            height: Math.min(contentHeight, parent.height / 2)
            clip: true
            model: actions
            delegate: Rectangle {
                id: actionRow
                required property int index
                required property string name
                required property string program
                required property string arguments
                required property bool perItem
                width: ListView.view.width
                height: Theme.rowHeight
                color: root.editing === index ? Theme.boneWash : hover.hovered ? Theme.hover : "transparent"
                Rectangle { width: Metrics.selectionBar; height: parent.height; color: Theme.bone; visible: root.editing === index }
                HoverHandler { id: hover }
                TapHandler { onTapped: { root.editing = index; nameField.text = name; programField.text = program; argsField.text = actionRow.arguments; perItemBox.checked = perItem } }
                Label { x: Metrics.unit; anchors.verticalCenter: parent.verticalCenter; text: name; width: parent.width * 0.3 }
                Label { x: parent.width * 0.3; anchors.verticalCenter: parent.verticalCenter; dim: true; elide: Text.ElideMiddle
                        width: parent.width * 0.6; text: program + " " + actionRow.arguments }
            }
        }
        TextField { id: nameField; width: 360; placeholderText: "name" }
        TextField { id: programField; width: 360; placeholderText: "program" }
        TextField { id: argsField; width: 360; placeholderText: "arguments: {paths} {path} {dir} {name}" }
        CheckBox { id: perItemBox; text: "run once per item"; checked: true }
        Label {
            dim: true
            font.family: Theme.mono
            visible: root.editing >= 0 && root.selection.length > 0
            text: root.editing >= 0 ? actions.preview(root.editing, root.selection) : ""
        }
        Row {
            spacing: Metrics.unit
            Button { text: root.editing >= 0 ? "save" : "add"; kind: "primary"; enabled: nameField.text && programField.text
                onClicked: { actions.upsert(root.editing, nameField.text, programField.text, argsField.text, perItemBox.checked, ""); root.editing = -1 } }
            Button { text: "new"; onClicked: { root.editing = -1; nameField.text = ""; programField.text = ""; argsField.text = "" } }
            Button { text: "delete"; kind: "danger"; visible: root.editing >= 0; onClicked: { actions.removeAt(root.editing); root.editing = -1 } }
        }
    }
}
