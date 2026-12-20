// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic as B
import QtQuick.Layouts
import Sexton.Ui
import "FilesFormat.js" as FilesFormat

// The questions a FileOperation stops on, one conflict at a time: a name
// that is taken (Replace, Keep both, Skip), a rename onto a taken name
// (Keep both, Skip), a delete that cannot go to the Recycle Bin (Delete
// permanently, Skip). "do this for all" answers the rest the same way.
// Cancel stops the whole operation.
//
// Drawn like the kit's Dialog, which has room for only two buttons.
B.Popup {
    id: dialog

    property FileOperation operation: null
    property int index: -1
    property var _queue: []

    readonly property var conflict: operation && index >= 0 && index < operation.conflicts.length
        ? operation.conflicts[index] : ({})
    readonly property string kind: conflict.kind ?? ""
    readonly property var choices: conflict.choices ?? []
    readonly property int remaining: {
        if (!operation)
            return 0
        let n = 0
        const list = operation.conflicts
        for (let i = 0; i < list.length; ++i) {
            if (list[i].resolution === FileOperation.Unresolved)
                ++n
        }
        return n
    }

    // Takes over `op`'s questions now, or after the one being asked.
    function ask(op) {
        if (!op)
            return
        if (visible && operation !== op) {
            if (_queue.indexOf(op) < 0)
                _queue = _queue.concat([op])
            return
        }
        operation = op
        index = _next()
        if (index >= 0)
            open()
    }

    function _next() {
        if (!operation)
            return -1
        const list = operation.conflicts
        for (let i = 0; i < list.length; ++i) {
            if (list[i].resolution === FileOperation.Unresolved)
                return i
        }
        return -1
    }

    function choose(resolution) {
        if (!operation)
            return
        if (applyAll.checked)
            operation.resolveAll(resolution)
        else
            operation.resolve(index, resolution)
        applyAll.checked = false
        index = _next()
        if (index < 0)
            close()
    }

    function cancelOperation() {
        if (operation)
            operation.cancel()
        close()
    }

    onClosed: {
        operation = null
        index = -1
        if (_queue.length > 0) {
            const next = _queue[0]
            _queue = _queue.slice(1)
            ask(next)
        }
    }

    parent: B.Overlay.overlay
    anchors.centerIn: parent
    modal: true
    focus: true
    closePolicy: B.Popup.NoAutoClose
    padding: Metrics.unit * 2.5
    width: Math.min(parent ? parent.width - 64 : 520, 520)

    B.Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.45) }

    background: Rectangle {
        radius: Metrics.radius + 2
        color: Metrics.surfaceRaised
        border.color: Metrics.line
    }

    contentItem: ColumnLayout {
        spacing: Metrics.unit * 2
        Keys.onEscapePressed: dialog.cancelOperation()

        Label {
            Layout.fillWidth: true
            font.pixelSize: Metrics.fontLarge
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            text: dialog.kind === "noRecycleBin"
                ? qsTr("delete “%1” permanently?").arg(dialog.conflict.name ?? "")
                : dialog.kind === "nameTaken"
                    ? qsTr("“%1” is taken").arg(dialog.conflict.name ?? "")
                    : qsTr("“%1” is already there").arg(dialog.conflict.name ?? "")
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            dim: true
            text: dialog.kind === "noRecycleBin"
                ? qsTr("it can't go to the recycle bin: the drive has none, the recycle bin is set to delete files right away, or the item is too large for it. deleted now, it can't be restored.")
                : dialog.kind === "nameTaken"
                    ? qsTr("another item in this folder already has that name.")
                    : qsTr("the destination, %1, already has an item with this name.").arg(FilesFormat.parent(dialog.conflict.destination ?? ""))
        }

        // Which is which, when two files are compared.
        GridLayout {
            visible: dialog.kind === "exists" && !(dialog.conflict.isFolder ?? false)
            columns: 3
            columnSpacing: Metrics.unit * 2
            rowSpacing: 4
            Layout.fillWidth: true

            Label { text: "" }
            Label { text: qsTr("size"); dim: true }
            Label { text: qsTr("modified"); dim: true }

            Label { text: qsTr("copying") }
            Label { text: Format.size(dialog.conflict.sourceSize ?? -1) }
            Label { text: FilesFormat.date(dialog.conflict.sourceModified) }

            Label { text: qsTr("already there") }
            Label { text: Format.size(dialog.conflict.destinationSize ?? -1) }
            Label { text: FilesFormat.date(dialog.conflict.destinationModified) }
        }

        CheckBox {
            id: applyAll
            visible: dialog.remaining > 1
            text: qsTr("do this for the other %1 conflicts").arg(dialog.remaining - 1)
        }

        RowLayout {
            spacing: Metrics.unit
            Layout.fillWidth: true

            Button {
                text: qsTr("cancel")
                onClicked: dialog.cancelOperation()
            }
            Item {
                Layout.fillWidth: true
            }
            Button {
                text: qsTr("skip")
                visible: dialog.choices.indexOf("skip") >= 0
                onClicked: dialog.choose(FileOperation.Skip)
            }
            Button {
                text: qsTr("keep both")
                kind: "primary"
                visible: dialog.choices.indexOf("keepboth") >= 0
                onClicked: dialog.choose(FileOperation.KeepBoth)
            }
            Button {
                text: qsTr("replace")
                kind: "danger"
                visible: dialog.choices.indexOf("replace") >= 0
                onClicked: dialog.choose(FileOperation.Replace)
            }
            Button {
                text: qsTr("delete permanently")
                kind: "danger"
                visible: dialog.choices.indexOf("deletepermanently") >= 0
                onClicked: dialog.choose(FileOperation.DeletePermanently)
            }
        }
    }
}
