// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Sexton.Ui
import Sexton.Collections

// The shelf: drop anything on it, drag everything off it together.
Rectangle {
    id: root
    property alias model: shelf
    color: Theme.surface

    ShelfModel { id: shelf }

    DropArea {
        anchors.fill: parent
        onDropped: (drop) => { if (drop.hasUrls) { shelf.addUrls(drop.urls); drop.accept(Qt.CopyAction) } }
        Rectangle {
            anchors.fill: parent
            color: "transparent"
            border.width: parent.containsDrag ? 2 : 0
            border.color: Theme.bone
            radius: Theme.radius
        }
    }

    Column {
        anchors.fill: parent
        anchors.margins: Metrics.unit

        Item {
            width: parent.width
            height: Metrics.toolbarHeight
            Label { text: "shelf"; font.pixelSize: Metrics.fontLarge; anchors.verticalCenter: parent.verticalCenter }
            Label {
                anchors.right: actions.left
                anchors.rightMargin: Metrics.unit
                anchors.verticalCenter: parent.verticalCenter
                dim: true
                font.family: Theme.mono
                text: shelf.count + (shelf.missingCount > 0 ? "  " + shelf.missingCount + " missing" : "")
            }
            Row {
                id: actions
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: Metrics.unit
                Button { text: "drag all"; enabled: shelf.count > shelf.missingCount
                    // A drag handle: the whole shelf goes out as one drop.
                    Drag.active: dragArea.drag.active
                    Drag.dragType: Drag.Automatic
                    Drag.supportedActions: Qt.CopyAction | Qt.MoveAction
                    Drag.mimeData: { "text/uri-list": shelf.presentUrls().map(u => u.toString()).join("\r\n") }
                    MouseArea { id: dragArea; anchors.fill: parent; drag.target: parent }
                }
                Button { text: "remove missing"; visible: shelf.missingCount > 0; onClicked: shelf.removeMissing() }
                Button { text: "clear"; kind: "danger"; enabled: shelf.count > 0; onClicked: shelf.clear() }
            }
        }

        ListView {
            id: list
            width: parent.width
            height: parent.height - Metrics.toolbarHeight
            clip: true
            model: shelf
            SmoothWheel { flick: list }
            delegate: Rectangle {
                required property int index
                required property string name
                required property string path
                required property bool missing
                required property bool isDir
                width: ListView.view.width
                height: Theme.rowHeight
                color: hover.hovered ? Theme.hover : "transparent"
                HoverHandler { id: hover }
                Label {
                    anchors.left: parent.left
                    anchors.leftMargin: Metrics.unit
                    anchors.right: where.left
                    anchors.verticalCenter: parent.verticalCenter
                    text: name
                    // Missing is a loss, so it takes crimson; names keep their case.
                    color: missing ? Theme.crimsonText : Theme.text
                    font.strikeout: missing
                }
                Label {
                    id: where
                    anchors.right: remove.left
                    anchors.rightMargin: Metrics.unit
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width * 0.45
                    dim: true
                    elide: Text.ElideMiddle
                    text: missing ? "missing" : path
                }
                ToolButton {
                    id: remove
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    glyph: Metrics.glyph.close
                    tip: "remove from shelf"
                    onClicked: shelf.removeAt(index)
                }
            }
        }
    }

    EmptyState {
        anchors.centerIn: parent
        visible: shelf.count === 0
        title: "the shelf is empty"
        text: "drop files here to hold them across folders"
    }
}
