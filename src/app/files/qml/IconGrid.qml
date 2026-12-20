// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic as B
import Sexton.Ui

// The icons view: thumbnails in a virtualized grid. Its selection API is the
// kit DataTable's (selection, selectOnly, selectAll, clearSelection,
// activated, contextMenuRequested), so Files drives either view the same way.
//
// Items drag out as a native file drag: onto a folder here, into another
// Files window, or into Explorer or any other app that takes files.
FocusScope {
    id: grid

    property alias model: view.model
    property alias view: view
    property alias currentRow: view.currentIndex
    property var selection: []
    property bool multiSelect: true
    property int tile: 104
    // A folder tile a drop is hovering over, outlined; -1 for none.
    property int dropRow: -1
    readonly property int rowCount: view.count

    signal activated(int row)
    // `modifiers` carries Shift for the extended menu, as DataTable does.
    signal contextMenuRequested(int row, point globalPos, int modifiers)
    // The pointer moved far enough with a tile pressed: the caller starts
    // the drag, as with DataTable's signal of the same name.
    signal dragRequested(var rows)

    property int _anchor: -1

    function isSelected(row) { return selection.indexOf(row) >= 0 }
    function selectOnly(row) {
        selection = row >= 0 ? [row] : []
        _anchor = row
        view.currentIndex = row
    }
    function selectAll() {
        if (!multiSelect)
            return
        const all = []
        for (let i = 0; i < view.count; ++i)
            all.push(i)
        selection = all
    }
    function clearSelection() {
        selection = []
        _anchor = -1
    }
    function _extendTo(row) {
        if (!multiSelect || _anchor < 0) {
            selectOnly(row)
            return
        }
        const lo = Math.min(_anchor, row)
        const hi = Math.max(_anchor, row)
        const out = []
        for (let i = lo; i <= hi; ++i)
            out.push(i)
        selection = out
        view.currentIndex = row
    }
    function _toggle(row) {
        if (!multiSelect) {
            selectOnly(row)
            return
        }
        const out = selection.slice()
        const at = out.indexOf(row)
        if (at >= 0)
            out.splice(at, 1)
        else
            out.push(row)
        out.sort((a, b) => a - b)
        selection = out
        _anchor = row
        view.currentIndex = row
    }

    Connections {
        target: view.model
        ignoreUnknownSignals: true
        function onModelReset() { grid.clearSelection() }
    }

    GridView {
        id: view

        SmoothWheel { flick: view }
        anchors.fill: parent
        anchors.leftMargin: Metrics.unit
        clip: true
        focus: true
        reuseItems: true
        currentIndex: -1
        cellWidth: grid.tile
        cellHeight: grid.tile + 22
        boundsBehavior: Flickable.StopAtBounds
        highlightMoveDuration: 0
        B.ScrollBar.vertical: B.ScrollBar {}

        Keys.onPressed: event => {
            const shift = event.modifiers & Qt.ShiftModifier
            const ctrl = event.modifiers & Qt.ControlModifier
            const columns = Math.max(1, Math.floor(view.width / view.cellWidth))
            const page = columns * Math.max(1, Math.floor(view.height / view.cellHeight) - 1)
            const last = view.count - 1
            let to = -1
            const at = view.currentIndex
            if (event.key === Qt.Key_Right) to = Math.min(last, at + 1)
            else if (event.key === Qt.Key_Left) to = Math.max(0, at - 1)
            else if (event.key === Qt.Key_Down) to = Math.min(last, at + columns)
            else if (event.key === Qt.Key_Up) to = Math.max(0, at - columns)
            else if (event.key === Qt.Key_PageDown) to = Math.min(last, at + page)
            else if (event.key === Qt.Key_PageUp) to = Math.max(0, at - page)
            else if (event.key === Qt.Key_Home) to = 0
            else if (event.key === Qt.Key_End) to = last
            else if (event.key === Qt.Key_A && ctrl) {
                grid.selectAll()
                event.accepted = true
                return
            } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                if (view.currentIndex >= 0)
                    grid.activated(view.currentIndex)
                event.accepted = true
                return
            } else if (event.key === Qt.Key_Menu) {
                const item = view.itemAtIndex(view.currentIndex)
                if (item)
                    grid.contextMenuRequested(view.currentIndex, item.mapToGlobal(item.width / 2, item.height / 2), event.modifiers)
                event.accepted = true
                return
            }
            // Alt+arrows are Files' navigation keys, not selection moves.
            if (to < 0 || view.count === 0 || (event.modifiers & Qt.AltModifier))
                return
            if (at < 0)
                to = 0
            if (shift)
                grid._extendTo(to)
            else
                grid.selectOnly(to)
            view.positionViewAtIndex(to, GridView.Contain)
            event.accepted = true
        }

        // Presses on the space between tiles.
        MouseArea {
            anchors.fill: parent
            z: -1
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onPressed: mouse => {
                view.forceActiveFocus()
                grid.clearSelection()
                if (mouse.button === Qt.RightButton)
                    grid.contextMenuRequested(-1, mapToGlobal(mouse.x, mouse.y), mouse.modifiers)
            }
        }

        delegate: Item {
            id: tile

            required property int index
            required property string displayName
            required property string thumbnailSource
            required property bool isHidden
            required property string name
            required property bool isFolder

            readonly property bool selected: grid.selection.indexOf(index) >= 0

            width: view.cellWidth
            height: view.cellHeight

            Rectangle {
                anchors.fill: parent
                anchors.margins: 2
                radius: Theme.radiusRow
                color: Theme.hover
                opacity: mouse.containsMouse && !tile.selected ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: Theme.hoverMs; easing.type: Easing.OutCubic } }
            }
            Rectangle {
                anchors.fill: parent
                anchors.margins: 2
                radius: Theme.radiusRow
                color: tile.selected ? Theme.boneWash : "transparent"
                border.width: grid.dropRow === tile.index || (view.activeFocus && view.currentIndex === tile.index) ? 1 : 0
                border.color: Theme.bone
            }

            Rectangle {
                visible: tile.selected
                x: 2
                y: 8
                width: Metrics.selectionBar
                height: parent.height - 16
                radius: 2
                color: Theme.bone
            }

            // The kind mark holds the place at once; the thumbnail replaces
            // it in the same box when it arrives, so nothing reflows. Never
            // cropped, letterboxed, framed or shadowed.
            Item {
                id: thumb
                width: grid.tile - 32
                height: grid.tile - 32
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.top: parent.top
                anchors.topMargin: 8
                KindMark {
                    anchors.centerIn: parent
                    visible: picture.status !== Image.Ready
                    folder: tile.isFolder
                    fileName: tile.isFolder ? "" : tile.name
                    size: 3.4
                }
                Image {
                    id: picture
                    anchors.fill: parent
                    source: tile.isFolder ? "" : tile.thumbnailSource
                    sourceSize: Qt.size(width, height)
                    fillMode: Image.PreserveAspectFit
                    asynchronous: true
                    opacity: tile.isHidden ? 0.6 : 1
                }
            }

            Label {
                text: tile.displayName
                width: parent.width - 8
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.top: thumb.bottom
                anchors.topMargin: 4
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignTop
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
                font.pixelSize: Theme.sizeName
            }

            // Moved by the mouse area only to measure the drag threshold;
            // the tile itself stays put.
            Item {
                id: dragProxy
                width: 1
                height: 1
            }

            MouseArea {
                id: mouse
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                drag.target: dragProxy
                drag.threshold: 8
                drag.onActiveChanged: {
                    if (drag.active)
                        grid.dragRequested(grid.selection.slice())
                }
                onPressed: event => {
                    view.forceActiveFocus()
                    if (event.button === Qt.RightButton) {
                        if (!tile.selected)
                            grid.selectOnly(tile.index)
                        return
                    }
                    if (event.modifiers & Qt.ControlModifier)
                        grid._toggle(tile.index)
                    else if (event.modifiers & Qt.ShiftModifier)
                        grid._extendTo(tile.index)
                    else if (!tile.selected)
                        grid.selectOnly(tile.index)
                }
                onReleased: event => {
                    // A plain click on one of several selected tiles narrows
                    // to it, once it is clear no drag was meant.
                    if (event.button === Qt.LeftButton && !drag.active
                            && !(event.modifiers & (Qt.ControlModifier | Qt.ShiftModifier))
                            && grid.selection.length > 1)
                        grid.selectOnly(tile.index)
                    dragProxy.x = 0
                    dragProxy.y = 0
                }
                onClicked: event => {
                    if (event.button === Qt.RightButton)
                        grid.contextMenuRequested(tile.index, mapToGlobal(event.x, event.y), event.modifiers)
                }
                onDoubleClicked: event => {
                    if (event.button === Qt.LeftButton)
                        grid.activated(tile.index)
                }
            }
        }
    }
}
