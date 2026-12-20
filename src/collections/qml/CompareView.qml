// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Sexton.Ui
import Sexton.Collections

// Compare two folders and preview a sync. The sync button only hands the
// plan to the app (CompareModel.syncRequested); the queue runs it.
Rectangle {
    id: root
    property string leftPath
    property string rightPath
    property alias model: cmp
    property string mode: "update"
    readonly property var plan: cmp.running || cmp.left === "" ? null : cmp.preview(mode)
    color: Theme.surface

    CompareModel { id: cmp }

    Column {
        anchors.fill: parent
        anchors.margins: Metrics.unit
        spacing: Metrics.unit
        Row {
            spacing: Metrics.unit
            height: Metrics.toolbarHeight
            Label { text: "compare"; font.pixelSize: Metrics.fontLarge; anchors.verticalCenter: parent.verticalCenter }
            TextField { id: l; width: 260; text: root.leftPath; placeholderText: "left folder" }
            TextField { id: r; width: 260; text: root.rightPath; placeholderText: "right folder" }
            CheckBox { id: byHash; text: "compare contents" }
            Button { text: "compare"; kind: "primary"; enabled: !cmp.running && l.text && r.text; onClicked: cmp.compare(l.text, r.text, byHash.checked) }
        }
        Row {
            spacing: Metrics.unit
            visible: root.plan !== null
            ComboBox {
                width: 140
                model: ["update", "mirror", "two-way"]
                onActivated: root.mode = currentText
            }
            Label {
                anchors.verticalCenter: parent.verticalCenter
                font.family: Theme.mono
                text: root.plan ? root.plan.copies + " copies, " + root.plan.deletes + " deletes, "
                                  + Format.size(root.plan.bytes) : ""
            }
            Label {
                anchors.verticalCenter: parent.verticalCenter
                visible: root.plan && root.plan.conflicts > 0
                color: Theme.crimsonText
                text: root.plan ? root.plan.conflicts + " conflicts left alone" : ""
            }
            Button {
                text: "sync"
                // Mirror deletes on the right, so it reads as a destructive action.
                kind: root.mode === "mirror" ? "danger" : "primary"
                enabled: root.plan && root.plan.operations > 0
                onClicked: cmp.sync(root.mode)
            }
        }
        ListView {
            id: list
            width: parent.width
            height: parent.height - Metrics.toolbarHeight * 2
            clip: true
            model: cmp
            SmoothWheel { flick: list }
            delegate: Item {
                required property string relPath
                required property string status
                required property var leftSize
                required property var rightSize
                width: ListView.view.width
                height: Theme.rowHeight
                Label { x: Metrics.unit; width: parent.width * 0.5; anchors.verticalCenter: parent.verticalCenter; text: relPath }
                Label {
                    x: parent.width * 0.5
                    width: 110
                    anchors.verticalCenter: parent.verticalCenter
                    dim: status === "same"
                    text: status
                }
                Label {
                    anchors.right: parent.right
                    anchors.rightMargin: Metrics.unit
                    anchors.verticalCenter: parent.verticalCenter
                    font.family: Theme.mono
                    color: Theme.dim
                    horizontalAlignment: Text.AlignRight
                    text: (leftSize === undefined ? "-" : Format.size(leftSize)) + "  " + (rightSize === undefined ? "-" : Format.size(rightSize))
                }
            }
        }
    }
}
