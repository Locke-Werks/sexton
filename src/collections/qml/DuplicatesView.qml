// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Sexton.Ui
import Sexton.Collections

Rectangle {
    id: root
    property var roots: []
    property alias model: dups
    color: Theme.surface

    DuplicatesModel { id: dups }

    Column {
        anchors.fill: parent
        anchors.margins: Metrics.unit
        Item {
            width: parent.width
            height: Metrics.toolbarHeight
            Label { text: "duplicates"; font.pixelSize: Metrics.fontLarge; anchors.verticalCenter: parent.verticalCenter }
            Label {
                anchors.right: buttons.left
                anchors.rightMargin: Metrics.unit
                anchors.verticalCenter: parent.verticalCenter
                font.family: Theme.mono
                dim: true
                text: dups.running ? "scanning" : Format.size(dups.reclaimable) + " reclaimable"
            }
            Row {
                id: buttons
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: Metrics.unit
                Button { text: "scan"; kind: "primary"; enabled: !dups.running && root.roots.length > 0; onClicked: dups.scan(root.roots) }
                Button { text: "cancel"; visible: dups.running; onClicked: dups.cancel() }
            }
        }
        ListView {
            id: list
            width: parent.width
            height: parent.height - Metrics.toolbarHeight
            clip: true
            model: dups
            spacing: Metrics.unit
            SmoothWheel { flick: list }
            delegate: Column {
                required property var paths
                required property double size
                required property double reclaimable
                required property int count
                width: ListView.view.width
                Item {
                    width: parent.width
                    height: Theme.rowHeight
                    Label { anchors.verticalCenter: parent.verticalCenter; dim: true; text: count + " copies" }
                    Label {
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        font.family: Theme.mono
                        color: Theme.dim
                        text: Format.size(size) + " each, " + Format.size(reclaimable) + " reclaimable"
                    }
                }
                Repeater {
                    model: paths
                    Label {
                        required property string modelData
                        width: parent.width
                        height: Theme.rowHeight
                        leftPadding: Metrics.unit * 2
                        elide: Text.ElideMiddle
                        text: modelData
                    }
                }
            }
        }
    }
    EmptyState {
        anchors.centerIn: parent
        visible: !dups.running && list.count === 0
        title: "no duplicates"
        text: "files are compared by size, then by content"
    }
}
