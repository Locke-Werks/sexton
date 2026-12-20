// SPDX-License-Identifier: GPL-3.0-or-later
// History of one file (model.showFile) or one folder (model.showFolder).
import QtQuick
import QtQuick.Controls
import Sexton.Ui

Rectangle {
    id: root
    property var model
    color: Theme.canvas


    Text {
        id: header
        x: 12; y: 8
        text: root.model && root.model.subject !== "" ? "history: " + root.model.subject : "history"
        color: Theme.dim
        font.family: Theme.font
        font.pixelSize: 12
    }

    Text {
        anchors.centerIn: parent
        visible: !root.model || root.model.count === 0
        text: "no recorded changes"
        color: Theme.faint
        font.family: Theme.font
        font.pixelSize: 13
    }

    ListView {
        id: list
        anchors { left: parent.left; right: parent.right; top: header.bottom; bottom: parent.bottom; topMargin: 6 }
        clip: true
        model: root.model
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}

        delegate: Rectangle {
            required property string op
            required property string name
            required property string process
            required property int pid
            required property string timeText
            required property string image
            width: ListView.view.width
            height: Theme.rowHeight
            color: mouse.containsMouse ? Theme.hover : "transparent"

            Row {
                anchors.verticalCenter: parent.verticalCenter
                x: 12
                spacing: 12
                Text {
                    width: 128
                    text: timeText
                    color: Theme.dim
                    font.family: Theme.mono
                    font.pixelSize: 12
                }
                Text {
                    width: 56
                    text: op
                    // Deletion is loss, the one place crimson belongs here.
                    color: op === "delete" ? Theme.crimsonText : Theme.dim
                    font.family: Theme.font
                    font.pixelSize: 12
                }
                Text {
                    width: Math.max(80, list.width - 128 - 56 - 200 - 60)
                    text: name
                    elide: Text.ElideMiddle
                    color: Theme.text
                    font.family: Theme.font
                    font.pixelSize: 13
                }
                Text {
                    width: 200
                    text: process + "  " + pid
                    elide: Text.ElideRight
                    color: Theme.dim
                    font.family: Theme.mono
                    font.pixelSize: 12
                }
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.line }
            MouseArea { id: mouse; anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.NoButton }
            ToolTip.visible: mouse.containsMouse && image !== ""
            ToolTip.delay: 600
            ToolTip.text: image.toLowerCase()
        }
    }
}
