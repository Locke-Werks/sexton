// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The mark in front of every name: a headstone for a file, a plot for a
// folder. Drawn from rectangles, not an icon font. `kind` is an index into
// Theme.kinds (Kinds.kindOf(name)); folders are always bone. `scale` 1 is the
// list size (10x13 stone, 14x10 plot in a 14px box); the grid uses ~3.4.
Item {
    id: mark

    property bool folder: false
    property int kind: 7
    property string fileName: ""
    property real size: 1

    readonly property int _kind: fileName.length > 0 ? Kinds.kindOf(fileName) : kind
    readonly property color hue: folder ? Theme.bone : Theme.kindHue(_kind)
    readonly property real _pen: size > 1.5 ? 2 : 1.5

    implicitWidth: 14 * size
    implicitHeight: 14 * size

    // Headstone: outline with round top corners, a 32% fill inset by 1.
    Rectangle {
        visible: !mark.folder
        width: 10 * mark.size
        height: 13 * mark.size
        anchors.centerIn: parent
        color: "transparent"
        border.width: mark._pen
        border.color: mark.hue
        topLeftRadius: mark.size > 1.5 ? width / 2 : Theme.radiusStone
        topRightRadius: topLeftRadius
        bottomLeftRadius: Theme.radiusHair * (mark.size > 1.5 ? 2 : 1)
        bottomRightRadius: bottomLeftRadius
        Rectangle {
            anchors.fill: parent
            anchors.margins: mark._pen + (mark.size > 1.5 ? 1 : 0)
            color: mark.hue
            opacity: 0.32
            topLeftRadius: Math.max(0, parent.topLeftRadius - anchors.margins)
            topRightRadius: topLeftRadius
        }
    }

    // Plot: a box with a tab above its left corner.
    Item {
        visible: mark.folder
        width: 14 * mark.size
        height: 12 * mark.size
        anchors.centerIn: parent
        Rectangle {
            width: parent.width * 6 / 14
            height: 2.5 * mark.size
            color: mark.hue
            topLeftRadius: Theme.radiusHair
            topRightRadius: Theme.radiusHair
        }
        Rectangle {
            y: 2 * mark.size
            width: parent.width
            height: 10 * mark.size
            color: "transparent"
            border.width: mark._pen
            border.color: mark.hue
            radius: Theme.radiusHair * (mark.size > 1.5 ? 2 : 1)
        }
    }
}
