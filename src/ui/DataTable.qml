// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
// Rows of a list model (QAbstractListModel with roles) shown as columns.
// Virtualized, so a model of a million rows costs what the visible ones do.
//
//   columns: [
//       { title: "name", role: "name", width: 260 },
//       { title: "size", role: "size", width: 90, align: Text.AlignRight,
//         format: v => Qt.formatNumber(v) },
//       { title: "", role: "state", width: 28, delegate: stateCell },
//   ]
//
// A column's `delegate` is a Component; its root gets `value`, `row` and
// `rowData` (the row's roles) as properties. Header clicks emit
// sortRequested(column, ascending); the model does the sorting.
// Selection is by row index: click, Ctrl+click, Shift+click, arrows,
// Ctrl+A. `selection` is a sorted array of selected rows.
//
// Or by key, with `keyRole` set, for a model whose rows move, arrive and
// leave while it is on screen (a process list re-sorted every second). The
// model then provides keyAt(row) and rowOfKey(key). The selection is kept
// only as keys (`selectedKeys`, `currentKey`): a press takes the key of the
// row under the pointer at that moment, every row draws itself selected or
// current from its own key, and after each change to the model the current
// row is found again by key. A key whose row leaves the model (it ended, or
// a filter hid it) is dropped: nothing is selected in its place. `selection`
// and `currentRow` are derived from the keys after every change, for callers
// that read rows; neither is ever read back into a key.
FocusScope {
    id: table

    property alias model: list.model
    property var columns: []
    property int sortColumn: -1
    property bool sortAscending: true
    property bool multiSelect: true
    property var selection: []
    property alias currentRow: list.currentIndex
    property alias view: list
    property bool showHeader: true
    readonly property int rowCount: list.count

    // A row the caller is hovering a drop over (a folder under a file drag);
    // drawn outlined. -1 for none.
    property int dropRow: -1

    signal activated(int row)
    signal sortRequested(int column, bool ascending)
    // `modifiers` carries Shift for the extended menu (Shift+right-click).
    signal contextMenuRequested(int row, point globalPos, int modifiers)
    // The pointer moved far enough with a row pressed: the caller starts the
    // drag it wants (a file drag, a tab move) for the selection.
    signal dragRequested(var rows, point globalPos)

    // Selection by key (see above). Empty keyRole: by row, as before.
    property string keyRole: ""
    property var selectedKeys: []
    property string currentKey: ""
    // With keyRole set, these carry the key the gesture began on, taken from
    // the row itself when it was pressed.
    signal keyActivated(string key)
    signal keyContextMenuRequested(string key, point globalPos, int modifiers)

    property int _anchor: -1
    property string _anchorKey: ""
    readonly property bool _byKey: keyRole.length > 0

    // Asks the model, never the view: the view's rows and count lag behind a
    // change it has not applied yet.
    function _keyAt(row) {
        return row >= 0 && row < list.model.rowCount() ? String(list.model.keyAt(row)) : ""
    }
    function _rowOf(key) {
        return key.length > 0 ? list.model.rowOfKey(key) : -1
    }
    // Puts the derived row state back where the keys are. Run after every
    // change to the model and to the keys. It only ever removes keys, those
    // whose rows have left the model; no row number is ever turned into a
    // key here, so the view moving its current row onto a neighbour when the
    // selected row goes cannot select that neighbour.
    function syncFromKeys() {
        if (!_byKey)
            return
        _syncSelection()
        const current = _rowOf(currentKey)
        if (list.currentIndex !== current)
            list.currentIndex = current
    }
    function _syncSelection() {
        const rows = []
        const kept = []
        for (const key of selectedKeys) {
            const row = _rowOf(key)
            if (row >= 0) {
                rows.push(row)
                kept.push(key)
            }
        }
        if (kept.length !== selectedKeys.length)
            selectedKeys = kept
        if (currentKey.length > 0 && _rowOf(currentKey) < 0)
            currentKey = ""
        if (_anchorKey.length > 0 && _rowOf(_anchorKey) < 0)
            _anchorKey = ""
        rows.sort((a, b) => a - b)
        selection = rows
    }
    function selectKey(key) {
        selectedKeys = key.length > 0 ? [key] : []
        currentKey = key
        _anchorKey = key
        syncFromKeys()
    }
    function _toggleKey(key) {
        if (!multiSelect) { selectKey(key); return }
        const out = selectedKeys.slice()
        const at = out.indexOf(key)
        if (at >= 0) out.splice(at, 1); else out.push(key)
        selectedKeys = out
        currentKey = key
        _anchorKey = key
        syncFromKeys()
    }
    function _extendToKey(key) {
        const from = _rowOf(_anchorKey)
        const to = _rowOf(key)
        if (!multiSelect || from < 0 || to < 0) { selectKey(key); return }
        const out = []
        for (let i = Math.min(from, to); i <= Math.max(from, to); ++i)
            out.push(_keyAt(i))
        selectedKeys = out
        currentKey = key
        syncFromKeys()
    }

    function isSelected(row) { return _byKey ? selectedKeys.indexOf(_keyAt(row)) >= 0 : selection.indexOf(row) >= 0 }
    function selectOnly(row) {
        if (_byKey) { selectKey(_keyAt(row)); return }
        selection = row >= 0 ? [row] : []; _anchor = row; list.currentIndex = row
    }
    function selectAll() {
        if (!multiSelect) return
        if (_byKey) {
            const keys = []
            for (let i = 0; i < list.count; ++i) keys.push(_keyAt(i))
            selectedKeys = keys
            syncFromKeys()
            return
        }
        const all = []
        for (let i = 0; i < list.count; ++i) all.push(i)
        selection = all
    }
    function clearSelection() {
        if (_byKey) { selectedKeys = []; currentKey = ""; _anchorKey = ""; syncFromKeys(); return }
        selection = []; _anchor = -1
    }
    function _extendTo(row) {
        if (_byKey) { _extendToKey(_keyAt(row)); return }
        if (!multiSelect || _anchor < 0) { selectOnly(row); return }
        const lo = Math.min(_anchor, row), hi = Math.max(_anchor, row)
        const out = []
        for (let i = lo; i <= hi; ++i) out.push(i)
        selection = out
        list.currentIndex = row
    }
    function _toggle(row) {
        if (_byKey) { _toggleKey(_keyAt(row)); return }
        if (!multiSelect) { selectOnly(row); return }
        const out = selection.slice()
        const at = out.indexOf(row)
        if (at >= 0) out.splice(at, 1); else out.push(row)
        out.sort((a, b) => a - b)
        selection = out
        _anchor = row
        list.currentIndex = row
    }
    function _columnX(i) {
        let x = 0
        for (let c = 0; c < i; ++c) x += columns[c].width
        return x
    }
    readonly property real contentWidth: {
        let w = 0
        for (let c = 0; c < columns.length; ++c) w += columns[c].width
        return Math.max(w, width)
    }

    // A model reset (a new folder, a refilter) invalidates row indexes. By
    // key, every change is followed by finding the rows again. `selection`
    // at once; the view's current row once the view has taken the change in,
    // since moving it before then makes the view build rows from a model it
    // has not caught up with. Until then nothing reads it: rows draw from
    // their keys, and a press or a key press looks the key up itself.
    Connections {
        target: list.model
        ignoreUnknownSignals: true
        function onModelReset() { table._modelChanged(true) }
        function onRowsInserted() { table._modelChanged(false) }
        function onRowsRemoved() { table._modelChanged(false) }
        function onRowsMoved() { table._modelChanged(false) }
        function onLayoutChanged() { table._modelChanged(false) }
    }
    function _modelChanged(reset) {
        if (!_byKey) {
            if (reset)
                clearSelection()
            return
        }
        _syncSelection()
        Qt.callLater(syncFromKeys)
    }

    Flickable {
        id: hscroll
        anchors.fill: parent
        contentWidth: table.contentWidth
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        interactive: contentWidth > width
        B.ScrollBar.horizontal: B.ScrollBar { policy: hscroll.contentWidth > hscroll.width ? B.ScrollBar.AsNeeded : B.ScrollBar.AlwaysOff }

        Rectangle {
            id: header
            visible: table.showHeader
            width: table.contentWidth
            height: table.showHeader ? Metrics.rowHeight : 0
            color: Theme.canvas
            z: 2

            Repeater {
                model: table.columns
                delegate: Item {
                    id: headCell
                    required property var modelData
                    required property int index
                    x: table._columnX(index)
                    width: modelData.width
                    height: header.height

                    // Column heads: 12px dim with 0.4px tracking; the sorted
                    // one in bone with its direction as an arrow.
                    readonly property bool sorted: table.sortColumn === headCell.index
                    Label {
                        anchors.fill: parent
                        anchors.leftMargin: Metrics.unit * 2
                        anchors.rightMargin: Metrics.unit * 2
                        text: headCell.modelData.title + (headCell.sorted ? (table.sortAscending ? " \u2191" : " \u2193") : "")
                        color: headCell.sorted ? Theme.bone : (headMouse.containsMouse ? Theme.text : Theme.dim)
                        font.pixelSize: Theme.sizeHead
                        font.letterSpacing: 0.4
                        horizontalAlignment: headCell.modelData.align ?? Text.AlignLeft
                    }
                    MouseArea {
                        id: headMouse
                        anchors.fill: parent
                        anchors.rightMargin: 6
                        hoverEnabled: true
                        onClicked: {
                            const asc = table.sortColumn === headCell.index ? !table.sortAscending : true
                            table.sortColumn = headCell.index
                            table.sortAscending = asc
                            table.sortRequested(headCell.index, asc)
                        }
                    }
                    // Drag the right edge to resize the column.
                    MouseArea {
                        width: 6
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        cursorShape: Qt.SplitHCursor
                        property real startX
                        property real startW
                        onPressed: mouse => { startX = mapToItem(table, mouse.x, 0).x; startW = headCell.modelData.width }
                        onPositionChanged: mouse => {
                            const dx = mapToItem(table, mouse.x, 0).x - startX
                            const cols = table.columns.slice()
                            const col = Object.assign({}, cols[headCell.index])
                            col.width = Math.max(32, startW + dx)
                            cols[headCell.index] = col
                            table.columns = cols
                        }
                        Rectangle {
                            width: 1
                            height: parent.height - 10
                            anchors.centerIn: parent
                            color: Metrics.line
                        }
                    }
                }
            }
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Metrics.line
            }
        }

        ListView {
            id: list
            SmoothWheel { flick: list }
            y: header.height
            width: table.contentWidth
            height: hscroll.height - header.height
            clip: true
            focus: true
            reuseItems: true
            boundsBehavior: Flickable.StopAtBounds
            currentIndex: -1
            highlightMoveDuration: 0
            // Removed rows close up; a new folder is a reset and lands at once.
            displaced: Transition {
                enabled: Theme.animations
                NumberAnimation { properties: "y"; duration: Theme.closeMs; easing.type: Easing.OutCubic }
            }
            // By key, the view may still move its current row while it
            // applies a model change it had queued; put it back after.
            onCurrentIndexChanged: if (table._byKey) Qt.callLater(table.syncFromKeys)
            onCountChanged: if (table._byKey) Qt.callLater(table.syncFromKeys)
            // Outside the horizontal flick, so it stays at the visible right
            // edge however far the columns scroll.
            B.ScrollBar.vertical: vbar

            Keys.onPressed: event => {
                const shift = event.modifiers & Qt.ShiftModifier
                const ctrl = event.modifiers & Qt.ControlModifier
                const page = Math.max(1, Math.floor(list.height / Metrics.rowHeight) - 1)
                // By key, the current row is looked up now rather than trusted.
                const current = table._byKey ? table._rowOf(table.currentKey) : list.currentIndex
                let to = -1
                if (event.key === Qt.Key_Down) to = Math.min(list.count - 1, current + 1)
                else if (event.key === Qt.Key_Up) to = Math.max(0, current - 1)
                else if (event.key === Qt.Key_PageDown) to = Math.min(list.count - 1, current + page)
                else if (event.key === Qt.Key_PageUp) to = Math.max(0, current - page)
                else if (event.key === Qt.Key_Home) to = 0
                else if (event.key === Qt.Key_End) to = list.count - 1
                else if (event.key === Qt.Key_A && ctrl) { table.selectAll(); event.accepted = true; return }
                else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    if (current >= 0) {
                        table.activated(current)
                        if (table._byKey) table.keyActivated(table.currentKey)
                    }
                    event.accepted = true
                    return
                } else if (event.key === Qt.Key_Menu) {
                    const item = list.itemAtIndex(current)
                    if (item) {
                        const at = item.mapToGlobal(Metrics.unit * 4, item.height / 2)
                        table.contextMenuRequested(current, at, event.modifiers)
                        if (table._byKey) table.keyContextMenuRequested(table.currentKey, at, event.modifiers)
                    }
                    event.accepted = true
                    return
                }
                if (to < 0 || list.count === 0) return
                if (shift) table._extendTo(to); else table.selectOnly(to)
                list.positionViewAtIndex(to, ListView.Contain)
                event.accepted = true
            }

            delegate: Item {
                id: rowItem
                required property int index
                required property var model
                width: table.contentWidth
                height: Metrics.rowHeight
                // A delegate parked in the reuse pool stays a child of the
                // list, where it last stood, culled but still visible to
                // input: over a live row it would take that row's clicks
                // for the row it used to show. It takes no input while
                // parked.
                property bool pooled: false
                ListView.onPooled: pooled = true
                ListView.onReused: pooled = false
                enabled: !pooled
                // By key, what this row shows right now, read from the row
                // itself: selection and the current outline follow it.
                readonly property string rowKey: table._byKey && index >= 0 ? String(rowItem.model[table.keyRole] ?? "") : ""
                readonly property bool selected: table._byKey ? rowKey.length > 0 && table.selectedKeys.indexOf(rowKey) >= 0
                                                              : table.selection.indexOf(index) >= 0
                readonly property bool isCurrent: table._byKey ? rowKey.length > 0 && rowKey === table.currentKey
                                                               : list.currentIndex === index

                // Rows sit 4px in from the list's edges with radius-row
                // corners. Hover fades in; selection does not (it is you).
                Rectangle {
                    x: 4
                    width: parent.width - 8
                    height: parent.height
                    radius: Theme.radiusRow
                    color: Theme.hover
                    opacity: rowMouse.containsMouse && !rowItem.selected ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: Theme.hoverMs; easing.type: Easing.OutCubic } }
                }
                Rectangle {
                    x: 4
                    width: parent.width - 8
                    height: parent.height
                    radius: Theme.radiusRow
                    color: rowItem.selected ? Theme.boneWash : "transparent"
                    border.width: table.dropRow === rowItem.index || (list.activeFocus && rowItem.isCurrent) ? 1 : 0
                    border.color: Theme.bone
                }

                Rectangle {
                    visible: rowItem.selected
                    x: 4
                    y: 5
                    width: Metrics.selectionBar
                    height: parent.height - 10
                    radius: 2
                    color: Theme.bone
                }

                Repeater {
                    model: table.columns
                    delegate: Loader {
                        id: cell
                        required property var modelData
                        required property int index
                        readonly property var value: rowItem.model[modelData.role]
                        x: table._columnX(index)
                        width: modelData.width
                        height: rowItem.height
                        sourceComponent: modelData.delegate ?? textCell
                        onLoaded: {
                            if (!cell.modelData.delegate) return
                            item.value = Qt.binding(() => cell.value)
                            item.row = Qt.binding(() => rowItem.index)
                            item.rowData = Qt.binding(() => rowItem.model)
                        }
                    }
                }

                MouseArea {
                    id: rowMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    property point pressAt
                    property bool dragging: false
                    // By key, the row the press landed on, kept for the
                    // release, the click and the double-click: the model may
                    // move rows under the pointer before the button comes up.
                    property string pressKey
                    onPressed: mouse => {
                        list.forceActiveFocus()
                        pressAt = Qt.point(mouse.x, mouse.y)
                        dragging = false
                        pressKey = rowItem.rowKey
                        if (table._byKey) {
                            // The row must be what the model says is at its
                            // place right now; a row the view has not yet
                            // updated after a change selects nothing.
                            if (pressKey.length === 0 || table._keyAt(rowItem.index) !== pressKey) {
                                pressKey = ""
                                return
                            }
                            if (mouse.button === Qt.RightButton) {
                                if (!rowItem.selected) table.selectKey(pressKey)
                                return
                            }
                            if (mouse.modifiers & Qt.ControlModifier) table._toggleKey(pressKey)
                            else if (mouse.modifiers & Qt.ShiftModifier) table._extendToKey(pressKey)
                            else if (!rowItem.selected) table.selectKey(pressKey)
                            else { table.currentKey = pressKey; table.syncFromKeys() }
                            return
                        }
                        if (mouse.button === Qt.RightButton) {
                            if (!rowItem.selected) table.selectOnly(rowItem.index)
                            return
                        }
                        // A press on an already selected row keeps the
                        // selection, so dragging several rows works; the
                        // click alone then narrows it on release.
                        if (mouse.modifiers & Qt.ControlModifier) table._toggle(rowItem.index)
                        else if (mouse.modifiers & Qt.ShiftModifier) table._extendTo(rowItem.index)
                        else if (!rowItem.selected) table.selectOnly(rowItem.index)
                    }
                    onPositionChanged: mouse => {
                        if (dragging || !(mouse.buttons & Qt.LeftButton))
                            return
                        if (Math.abs(mouse.x - pressAt.x) + Math.abs(mouse.y - pressAt.y) > 8) {
                            dragging = true
                            table.dragRequested(table.selection.slice(), mapToGlobal(mouse.x, mouse.y))
                        }
                    }
                    onReleased: mouse => {
                        const narrow = !dragging && mouse.button === Qt.LeftButton
                                       && !(mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier))
                        if (table._byKey) {
                            if (narrow && pressKey.length > 0 && table.selectedKeys.length > 1)
                                table.selectKey(pressKey)
                            return
                        }
                        if (narrow && rowItem.selected && table.selection.length > 1)
                            table.selectOnly(rowItem.index)
                    }
                    onClicked: mouse => {
                        if (mouse.button !== Qt.RightButton)
                            return
                        const at = mapToGlobal(mouse.x, mouse.y)
                        if (table._byKey) {
                            if (pressKey.length > 0) {
                                table.contextMenuRequested(table._rowOf(pressKey), at, mouse.modifiers)
                                table.keyContextMenuRequested(pressKey, at, mouse.modifiers)
                            }
                            return
                        }
                        table.contextMenuRequested(rowItem.index, at, mouse.modifiers)
                    }
                    onDoubleClicked: mouse => {
                        if (mouse.button !== Qt.LeftButton)
                            return
                        if (table._byKey) {
                            if (pressKey.length > 0) {
                                table.activated(table._rowOf(pressKey))
                                table.keyActivated(pressKey)
                            }
                            return
                        }
                        table.activated(rowItem.index)
                    }
                }
            }

            // Right-click on empty space below the rows.
            MouseArea {
                anchors.fill: parent
                z: -1
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onPressed: mouse => {
                    list.forceActiveFocus()
                    table.clearSelection()
                    if (mouse.button === Qt.RightButton)
                        table.contextMenuRequested(-1, mapToGlobal(mouse.x, mouse.y), mouse.modifiers)
                }
            }
        }
    }

    B.ScrollBar {
        id: vbar
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: header.height
        anchors.bottom: parent.bottom
    }

    Component {
        id: textCell
        // The Loader is the parent; it holds the column and the cell's value.
        Label {
            readonly property var col: parent ? parent.modelData : ({})
            readonly property var raw: parent ? parent.value : undefined
            text: col.format ? col.format(raw) : (raw === undefined || raw === null ? "" : String(raw))
            leftPadding: Metrics.unit * 2
            rightPadding: Metrics.unit * 2
            horizontalAlignment: col.align ?? Text.AlignLeft
            // Readouts (sizes, dates, counts) are Cascadia Mono 12px in dim,
            // so digits line up column to column.
            font.family: col.mono ? Theme.mono : Theme.font
            font.pixelSize: col.mono ? Theme.sizeValue : Theme.sizeName
            color: col.mono || col.dim ? Theme.dim : Theme.text
        }
    }
}
