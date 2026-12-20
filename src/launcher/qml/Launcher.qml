// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Sexton.Ui

// The launcher surface: one field and a short list. Sized 680 wide; the host
// window places it a third of the way down the active display. No animation
// anywhere: it has to feel like part of the keyboard.
Rectangle {
    id: root

    // A sexton::launcher::LauncherController.
    required property var controller
    // Lets the host move keyboard focus into the field after showing.
    function focusField() { field.forceActiveFocus() }

    // Kind key ("code", "docs", ...) to its band colour; unknown kinds draw hollow.
    function hueKnown(key) { return Theme.kinds.some(k => k.key === key) }
    function hueFor(key) {
        const k = Theme.kinds.find(k => k.key === key)
        return k ? k.hue : "transparent"
    }

    width: 680
    implicitHeight: column.implicitHeight
    height: implicitHeight
    color: Theme.surface
    border.color: Theme.line
    border.width: 1
    radius: Theme.radius

    Column {
        id: column
        width: parent.width

        // The ask: the largest text in Sexton.
        Item {
            width: parent.width
            height: 56
            TextInput {
                id: field
                objectName: "launcherField"
                anchors.fill: parent
                anchors.leftMargin: 18
                anchors.rightMargin: 18
                verticalAlignment: TextInput.AlignVCenter
                font.family: Theme.font
                font.pixelSize: 22
                color: Theme.text
                selectionColor: Theme.boneWash
                selectedTextColor: Theme.text
                cursorDelegate: Rectangle { width: 2; color: Theme.bone; visible: field.activeFocus }
                focus: true
                onTextEdited: root.controller.text = text
                // Follows the controller when it clears the text (Esc, after
                // activation) without a binding typing would fight with.
                Connections {
                    target: root.controller
                    function onTextChanged() {
                        if (field.text !== root.controller.text)
                            field.text = root.controller.text
                    }
                }

                Keys.onPressed: (event) => {
                    switch (event.key) {
                    case Qt.Key_Down:
                        root.controller.moveSelection(1); event.accepted = true; break
                    case Qt.Key_Up:
                        root.controller.moveSelection(-1); event.accepted = true; break
                    case Qt.Key_Return:
                    case Qt.Key_Enter:
                        // The field's text is authoritative: push it before
                        // acting so Enter never works on an older string.
                        root.controller.text = field.text
                        root.controller.activate(event.modifiers); event.accepted = true; break
                    case Qt.Key_Escape:
                        root.controller.escape(); event.accepted = true; break
                    }
                }
            }
        }

        Rectangle { width: parent.width; height: 1; color: Theme.line; visible: list.count > 0 }

        Column {
            width: parent.width
            topPadding: list.count > 0 ? 4 : 0
            bottomPadding: list.count > 0 ? 4 : 0
            Repeater {
                id: list
                model: root.controller ? root.controller.results : null
                delegate: Item {
                    id: row
                    required property int index
                    required property string nameRich
                    required property string detail
                    required property string hue
                    required property string meta
                    required property bool isWeb
                    readonly property bool on: root.controller && index === root.controller.selectedIndex
                    width: list.parent.width
                    height: 44

                    // Same bar and wash as a selected file.
                    Rectangle {
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        radius: Theme.radiusRow
                        color: row.on ? Theme.boneWash : "transparent"
                        Rectangle {
                            width: 3; height: parent.height - 12
                            anchors.verticalCenter: parent.verticalCenter
                            color: Theme.bone
                            visible: row.on
                        }
                    }

                    // Kind mark: a stone in the kind's hue, or the line globe
                    // for the web row.
                    Item {
                        id: mark
                        x: 18; width: 18; height: parent.height
                        Rectangle {
                            anchors.centerIn: parent
                            visible: !row.isWeb
                            width: 10; height: 10; radius: 2
                            color: root.hueFor(row.hue)
                            border.color: Theme.dim
                            border.width: root.hueKnown(row.hue) ? 0 : 1
                        }
                        Canvas {
                            anchors.centerIn: parent
                            visible: row.isWeb
                            width: 14; height: 14
                            onPaint: {
                                const c = getContext("2d")
                                c.reset()
                                c.strokeStyle = Theme.dim
                                c.lineWidth = 1.5
                                c.beginPath(); c.arc(7, 7, 5.5, 0, Math.PI * 2); c.stroke()
                                c.beginPath(); c.moveTo(1.5, 7); c.lineTo(12.5, 7); c.stroke()
                                c.beginPath(); c.moveTo(7, 1.5); c.bezierCurveTo(10.2, 4.5, 10.2, 9.5, 7, 12.5); c.stroke()
                                c.beginPath(); c.moveTo(7, 1.5); c.bezierCurveTo(3.8, 4.5, 3.8, 9.5, 7, 12.5); c.stroke()
                            }
                        }
                    }

                    Column {
                        anchors.left: mark.right
                        anchors.leftMargin: 12
                        anchors.right: metaText.left
                        anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        Text {
                            width: parent.width
                            text: row.nameRich
                            textFormat: Text.StyledText
                            elide: Text.ElideRight
                            color: Theme.text
                            font.family: Theme.font
                            font.pixelSize: 14
                        }
                        Text {
                            width: parent.width
                            visible: row.detail.length > 0
                            text: row.detail
                            elide: Text.ElideMiddle
                            color: Theme.dim
                            font.family: Theme.font
                            font.pixelSize: 12
                        }
                    }
                    Text {
                        id: metaText
                        anchors.right: parent.right
                        anchors.rightMargin: 18
                        anchors.verticalCenter: parent.verticalCenter
                        text: row.meta
                        color: Theme.dim
                        font.family: Theme.font
                        font.pixelSize: 12
                    }
                }
            }
        }

        Rectangle { width: parent.width; height: 1; color: Theme.line }

        // Keyboard hints.
        Row {
            x: 18
            height: 32
            spacing: 18
            Repeater {
                model: [["enter", "open"], ["shift+enter", "show in sexton"], ["ctrl+enter", "search the web"]]
                delegate: Row {
                    required property var modelData
                    spacing: 6
                    anchors.verticalCenter: parent ? parent.verticalCenter : undefined
                    Text {
                        text: modelData[0]
                        color: Theme.text
                        font.family: Theme.mono
                        font.pixelSize: 11
                    }
                    Text {
                        text: modelData[1]
                        color: Theme.dim
                        font.family: Theme.font
                        font.pixelSize: 12
                    }
                }
            }
        }
    }
}
