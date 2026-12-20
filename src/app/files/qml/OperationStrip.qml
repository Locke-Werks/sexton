// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import Sexton.Ui

// One row per running file operation along the bottom of the window: what
// it is doing, the item it is on, how far through it is, and a way to stop
// it. Rows leave as their operations finish.
ColumnLayout {
    id: strip

    // FileOperation objects, oldest first.
    property var operations: []

    spacing: 0
    visible: operations.length > 0

    Repeater {
        model: strip.operations

        delegate: Rectangle {
            id: row

            required property FileOperation modelData

            Layout.fillWidth: true
            implicitHeight: 44
            color: Metrics.surface

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 1
                color: Metrics.line
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Metrics.unit * 1.5
                anchors.rightMargin: Metrics.unit / 2
                spacing: Metrics.unit * 1.5

                ColumnLayout {
                    spacing: 2
                    Layout.fillWidth: true

                    RowLayout {
                        spacing: Metrics.unit
                        Layout.fillWidth: true
                        Label {
                            text: row.modelData.title
                            elide: Text.ElideRight
                            Layout.maximumWidth: 360
                        }
                        Label {
                            text: row.modelData.state === FileOperation.WaitingForDecision
                                ? qsTr("waiting for your answer")
                                : row.modelData.currentItem
                            dim: true
                            elide: Text.ElideMiddle
                            Layout.fillWidth: true
                        }
                        Label {
                            dim: true
                            font.pixelSize: Metrics.fontSmall
                            text: row.modelData.totalBytes > 0
                                ? qsTr("%1 of %2").arg(Format.size(row.modelData.doneBytes)).arg(Format.size(row.modelData.totalBytes))
                                : row.modelData.totalItems > 0
                                    ? qsTr("%1 of %2").arg(row.modelData.doneItems).arg(row.modelData.totalItems) : ""
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 4
                        radius: 2
                        color: Metrics.surfaceSunken
                        clip: true

                        Rectangle {
                            visible: row.modelData.progress >= 0
                            width: parent.width * Math.max(0, row.modelData.progress)
                            height: parent.height
                            radius: 2
                            color: Theme.bone
                        }
                        // Unknown progress sweeps rather than showing a number it does not have.
                        Rectangle {
                            visible: row.modelData.progress < 0
                            width: parent.width / 4
                            height: parent.height
                            radius: 2
                            color: Theme.bone

                            NumberAnimation on x {
                                running: row.modelData.progress < 0
                                from: -row.width / 4
                                to: row.width
                                duration: 1400
                                loops: Animation.Infinite
                            }
                        }
                    }
                }

                ToolButton {
                    glyph: Metrics.glyph.close
                    tip: qsTr("cancel")
                    onClicked: row.modelData.cancel()
                }
            }
        }
    }
}
