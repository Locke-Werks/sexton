// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import Sexton.Ui

// What an operation will do, shown before it does it: counts on the left, the
// decision on the right. Shown only for a plan with findings. The accept
// button says the result; it is crimson only when accepting loses data.
Rectangle {
    id: root

    required property var session

    implicitWidth: 640
    implicitHeight: column.implicitHeight
    color: Theme.surface
    border.color: Theme.line
    radius: Theme.radius

    ColumnLayout {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 0

        ColumnLayout {
            Layout.fillWidth: true
            Layout.margins: 20
            Layout.bottomMargin: 16
            spacing: 4
            Label {
                Layout.fillWidth: true
                text: root.session ? root.session.heading : ""
                font.pixelSize: Metrics.fontLarge
                font.weight: Font.DemiBold
            }
            Label {
                Layout.fillWidth: true
                dim: true
                font.family: Theme.mono
                text: root.session ? root.session.summary : ""
            }
        }

        Repeater {
            model: root.session ? root.session.rows : []
            delegate: Rectangle {
                id: row
                required property var modelData
                required property int index
                Layout.fillWidth: true
                implicitHeight: rowLayout.implicitHeight + 20
                color: "transparent"
                Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: Theme.line }

                RowLayout {
                    id: rowLayout
                    anchors.fill: parent
                    anchors.leftMargin: 24
                    anchors.rightMargin: 24
                    spacing: 16
                    Label {
                        Layout.preferredWidth: 56
                        font.family: Theme.mono
                        text: row.modelData.count
                        color: row.modelData.loss ? Theme.crimsonText : Theme.text
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        Label { Layout.fillWidth: true; text: row.modelData.title }
                        Label {
                            Layout.fillWidth: true
                            dim: true
                            font.pixelSize: Metrics.fontSmall + 1
                            text: row.modelData.detail
                            visible: text.length > 0
                        }
                    }
                    Row {
                        spacing: 4
                        Repeater {
                            model: row.modelData.choices
                            delegate: Button {
                                required property var modelData
                                text: modelData.label
                                // bone marks the picked answer; the pick is never red
                                kind: modelData.id === row.modelData.choice ? "primary" : "secondary"
                                onClicked: root.session.choose(row.index, modelData.id)
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: footer.implicitHeight + 32
            color: "transparent"
            Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: Theme.line }
            RowLayout {
                id: footer
                anchors.fill: parent
                anchors.leftMargin: 24
                anchors.rightMargin: 24
                spacing: 10
                Label {
                    Layout.fillWidth: true
                    text: root.session ? root.session.footnote : ""
                    color: root.session && !root.session.reversible ? Theme.crimsonText : Theme.dim
                }
                Button {
                    text: root.session ? root.session.cancelLabel : ""
                    onClicked: root.session.cancel()
                }
                Button {
                    text: root.session ? root.session.acceptLabel : ""
                    kind: root.session && !root.session.reversible ? "danger" : "primary"
                    enabled: root.session && root.session.ready
                    onClicked: root.session.accept()
                }
            }
        }
    }
}
