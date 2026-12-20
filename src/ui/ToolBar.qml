// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// A strip along the top of an app: buttons, an address or search field. Lay
// children out with Layout properties; a Layout.fillWidth child takes the rest.
Rectangle {
    default property alias content: row.data

    implicitHeight: Metrics.toolbarHeight
    color: Metrics.surface

    RowLayout {
        id: row
        anchors.fill: parent
        anchors.leftMargin: Metrics.unit
        anchors.rightMargin: Metrics.unit
        spacing: Metrics.unit / 2
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: Metrics.line
    }
}
