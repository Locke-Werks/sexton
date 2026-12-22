// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import Sexton.Ui

// Running work: speed, a count and the state in plain words. Red only when a
// job is stuck on another program or failed.
Rectangle {
    id: root

    required property var queue

    implicitWidth: 380
    implicitHeight: column.implicitHeight
    color: Theme.surface
    border.color: Theme.line
    radius: Theme.radius

    function speed(bps) {
        return bps > 0 ? Format.size(Math.round(bps)) + "/s" : ""
    }

    ColumnLayout {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 14
            Layout.bottomMargin: 8
            Label { Layout.fillWidth: true; dim: true; text: qsTr("working") }
            Button {
                objectName: "pauseAll"
                text: root.queue && root.queue.paused ? qsTr("resume all") : qsTr("pause all")
                onClicked: root.queue.paused = !root.queue.paused
            }
        }

        Repeater {
            model: root.queue
            delegate: Rectangle {
                id: job
                required property int index
                required property string title
                required property string jobState
                required property string detail
                required property double rate
                required property double progress
                required property bool stuck
                Layout.fillWidth: true
                implicitHeight: jobColumn.implicitHeight + 20
                color: "transparent"
                Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: Theme.line }

                ColumnLayout {
                    id: jobColumn
                    anchors.fill: parent
                    anchors.margins: 10
                    anchors.leftMargin: 14
                    anchors.rightMargin: 14
                    spacing: 6
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        Label { Layout.fillWidth: true; text: job.title }
                        Label {
                            font.family: Theme.mono
                            text: job.jobState === "running" ? root.speed(job.rate) : job.jobState
                            color: job.stuck ? Theme.crimsonText : Theme.dim
                        }
                        ToolButton {
                            objectName: "pauseJob"
                            visible: job.jobState === "running" || job.jobState === "paused"
                            glyph: job.jobState === "paused" ? Metrics.glyph.play : Metrics.glyph.pause
                            tip: job.jobState === "paused" ? qsTr("resume") : qsTr("pause")
                            onClicked: job.jobState === "paused" ? root.queue.resume(job.index) : root.queue.pause(job.index)
                        }
                        ToolButton {
                            objectName: "cancelJob"
                            visible: job.jobState === "running" || job.jobState === "paused" || job.jobState === "queued"
                                     || job.jobState === "waiting"
                            glyph: Metrics.glyph.close
                            tip: qsTr("cancel")
                            onClicked: root.queue.cancel(job.index)
                        }
                        ToolButton {
                            objectName: "dismissJob"
                            visible: job.jobState === "done" || job.jobState === "failed" || job.jobState === "cancelled"
                            glyph: Metrics.glyph.close
                            tip: qsTr("dismiss")
                            onClicked: root.queue.dismiss(job.index)
                        }
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        height: 3
                        radius: 1
                        color: Theme.line
                        Rectangle {
                            width: parent.width * Math.max(0, Math.min(1, job.progress))
                            height: parent.height
                            radius: 1
                            color: job.stuck ? Theme.crimson : Theme.bone
                        }
                    }
                    Label { Layout.fillWidth: true; dim: true; font.pixelSize: Metrics.fontSmall + 1; text: job.detail }
                }
            }
        }
    }
}
