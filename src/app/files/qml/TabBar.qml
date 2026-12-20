// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic as B
import Sexton.Ui

// The window's folder tabs: each with its folder's icon, title and a close
// button. Middle-click closes a tab. Dragging one along the strip moves it;
// dropping it well below the strip opens its folder in a window of its own.
//
// The kit TabStrip is titles only; these need icons, close buttons and drag.
Item {
    id: bar

    // FolderTab objects, in order.
    property var tabs: []
    property var current: null

    signal selected(var tab)
    signal closeRequested(var tab)
    signal newTabRequested()
    signal detachRequested(var tab)
    signal moveRequested(var tab, int to)

    // A tab a drag is hovering over, outlined; null for none.
    property var dropTab: null

    // The tab at x, in the bar's coordinates, or null.
    function tabAt(x) {
        const slot = tabWidth + row.spacing
        const i = Math.floor((x - row.x) / slot)
        return i >= 0 && i < tabs.length && x - row.x - i * slot <= tabWidth ? tabs[i] : null
    }

    readonly property real tabWidth: {
        const room = bar.width - addButton.width - Metrics.unit * 2
        const each = room / Math.max(1, tabs.length) - row.spacing
        return Math.max(72, Math.min(180, each))
    }

    // The strip lives in the title bar, on its surface; the active tab is
    // canvas so it reads as part of the list below it.
    implicitHeight: Theme.titleBarHeight

    Row {
        id: row
        x: Metrics.unit / 2
        height: parent.height
        spacing: 2

        Repeater {
            model: bar.tabs
            delegate: Item {
                id: chip

                required property var modelData
                required property int index
                readonly property bool isCurrent: modelData === bar.current

                width: bar.tabWidth
                height: row.height
                z: mouse.dragging ? 2 : 0

                B.ToolTip.visible: mouse.containsMouse && !mouse.pressed && modelData.currentAddress().length > 0
                B.ToolTip.delay: 800
                B.ToolTip.text: modelData.currentAddress()

                Rectangle {
                    id: face
                    x: mouse.dragX
                    y: parent.height - 31 + mouse.dragY
                    width: parent.width
                    height: 32
                    topLeftRadius: Theme.radius
                    topRightRadius: Theme.radius
                    color: chip.isCurrent ? Theme.canvas : mouse.containsMouse ? Theme.hover : "transparent"
                    Behavior on color { enabled: !chip.isCurrent; ColorAnimation { duration: Theme.hoverMs } }
                    border.width: bar.dropTab === chip.modelData || chip.isCurrent ? 1 : 0
                    border.color: bar.dropTab === chip.modelData ? Theme.bone : Theme.line
                    opacity: mouse.detaching ? 0.6 : 1

                    // Open the bottom edge so the current tab joins the list,
                    // covering the title bar's hairline.
                    Rectangle {
                        visible: chip.isCurrent && mouse.dragY === 0
                        anchors.bottom: parent.bottom
                        x: 1
                        width: parent.width - 2
                        height: 2
                        color: Theme.canvas
                    }

                    Label {
                        id: title
                        text: chip.modelData.title
                        color: chip.isCurrent ? Theme.text : Theme.dim
                        anchors.left: parent.left
                        anchors.leftMargin: 12
                        anchors.right: close.left
                        anchors.rightMargin: 2
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    ToolButton {
                        id: close
                        glyph: Metrics.glyph.close
                        tip: qsTr("close tab")
                        shortcutText: "ctrl+w"
                        implicitWidth: 20
                        implicitHeight: 20
                        focusPolicy: Qt.NoFocus
                        visible: mouse.containsMouse || hovered
                        anchors.right: parent.right
                        anchors.rightMargin: 4
                        anchors.verticalCenter: parent.verticalCenter
                        z: 1
                        onClicked: bar.closeRequested(chip.modelData)
                    }
                }

                MouseArea {
                    id: mouse

                    property real pressX
                    property real pressY
                    property real dragX: 0
                    property real dragY: 0
                    property bool dragging: false
                    readonly property bool detaching: dragging && dragY > bar.height * 1.5

                    anchors.fill: parent
                    anchors.rightMargin: close.visible ? close.width + 4 : 0
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.MiddleButton
                    onPressed: event => {
                        pressX = event.x
                        pressY = event.y
                        if (event.button === Qt.LeftButton)
                            bar.selected(chip.modelData)
                    }
                    onPositionChanged: event => {
                        if (!(event.buttons & Qt.LeftButton))
                            return
                        const dx = event.x - pressX
                        const dy = event.y - pressY
                        if (!dragging && Math.abs(dx) + Math.abs(dy) > 8)
                            dragging = true
                        if (dragging) {
                            dragX = dx
                            dragY = Math.max(0, dy)
                        }
                    }
                    onReleased: event => {
                        if (event.button === Qt.MiddleButton) {
                            if (containsMouse)
                                bar.closeRequested(chip.modelData)
                            return
                        }
                        if (!dragging)
                            return
                        const detach = detaching
                        const slot = bar.tabWidth + row.spacing
                        const to = Math.max(0, Math.min(bar.tabs.length - 1,
                                                        Math.round((chip.x + dragX) / slot)))
                        dragging = false
                        dragX = 0
                        dragY = 0
                        // Either one rebuilds the strip, so nothing here
                        // runs after it.
                        if (detach)
                            bar.detachRequested(chip.modelData)
                        else if (to !== chip.index)
                            bar.moveRequested(chip.modelData, to)
                    }
                    onCanceled: {
                        dragging = false
                        dragX = 0
                        dragY = 0
                    }
                }
            }
        }
    }

    ToolButton {
        id: addButton
        glyph: Metrics.glyph.add
        tip: qsTr("new tab")
        shortcutText: "ctrl+t"
        focusPolicy: Qt.NoFocus
        x: row.x + row.width + 2
        implicitWidth: 28
        implicitHeight: 28
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: 2
        onClicked: bar.newTabRequested()
    }
}
