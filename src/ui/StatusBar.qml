// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// A thin strip along the bottom: counts, positions, encodings. Children are
// laid out left to right; a Layout.fillWidth child pushes the rest right.
Rectangle {
    default property alias content: row.data

    implicitHeight: 26
    color: Theme.surface

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: Theme.line
    }
    RowLayout {
        id: row
        anchors.fill: parent
        anchors.leftMargin: Metrics.unit * 1.5
        anchors.rightMargin: Metrics.unit * 1.5
        spacing: Metrics.unit * 2.5
    }
}
