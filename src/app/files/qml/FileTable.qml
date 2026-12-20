// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import Sexton.Ui
import "FilesFormat.js" as FilesFormat

// The details view: a kit DataTable over a FolderModel (or a FolderSearch),
// with the item's icon beside its name. Header clicks sort the model itself,
// so a sort of 100k rows runs where FolderModel puts it (the pool), not here.
DataTable {
    id: table

    // Search results arrive in the order they were found and do not sort.
    property bool sortable: true
    // For search results: the folder each hit is in, as a column.
    property bool showFolder: false
    // The Recycle Bin's columns: where each item came from and when it went.
    property bool recycleBin: false

    // Core length is relative to the largest item in view; re-read when the
    // rows change. Kinds.largest walks the model in C++.
    readonly property real largest: rowCount >= 0 && model ? Kinds.largest(model) : 0

    readonly property var sortKeys: recycleBin
        ? [FolderModel.Name, FolderModel.OriginalLocation, FolderModel.DateDeleted, FolderModel.Size, FolderModel.Type]
        : showFolder
            ? [FolderModel.Name, FolderModel.Size, FolderModel.Size, FolderModel.DateModified, FolderModel.Type]
            : [FolderModel.Name, FolderModel.Size, FolderModel.Size, FolderModel.DateModified, FolderModel.Type]

    columns: {
        if (recycleBin) {
            return [
                { title: qsTr("name"), role: "displayName", width: 300, delegate: nameCell },
                { title: qsTr("original location"), role: "originalLocation", width: 300, dim: true },
                { title: qsTr("deleted"), role: "dateDeleted", width: 150, align: Text.AlignRight, mono: true, format: v => FilesFormat.date(v) },
                { title: qsTr("size"), role: "size", width: 100, align: Text.AlignRight, mono: true, format: v => FilesFormat.size(v) },
                { title: qsTr("type"), role: "typeText", width: 160, dim: true },
            ]
        }
        // As the MainWindow design: name, made of, size, modified. Type
        // trails, for the sort it offers.
        const cols = [
            { title: qsTr("name"), role: "displayName", width: 360, delegate: nameCell },
            { title: qsTr("made of"), role: "size", width: 202, delegate: coreCell },
            { title: qsTr("size"), role: "size", width: 100, align: Text.AlignRight, mono: true, format: v => FilesFormat.size(v) },
            { title: qsTr("modified"), role: "dateModified", width: 146, align: Text.AlignRight, mono: true, format: v => FilesFormat.isoDate(v) },
            { title: qsTr("type"), role: "typeText", width: 170, dim: true },
        ]
        if (showFolder)
            cols.push({ title: qsTr("folder"), role: "folder", width: 320, dim: true })
        return cols
    }

    sortColumn: sortable ? 0 : -1
    onSortRequested: (column, ascending) => {
        if (!sortable || !model || column >= sortKeys.length)
            return
        model.sortColumn = sortKeys[column]
        model.sortOrder = ascending ? Qt.AscendingOrder : Qt.DescendingOrder
    }

    Component {
        id: nameCell
        Item {
            property var value
            property int row
            property var rowData

            readonly property bool folder: rowData ? !!rowData.isFolder : false
            KindMark {
                id: mark
                folder: parent.folder
                fileName: parent.rowData && !parent.folder ? String(parent.rowData.name ?? "") : ""
                anchors.left: parent.left
                anchors.leftMargin: 16
                anchors.verticalCenter: parent.verticalCenter
            }
            Label {
                text: parent.value ?? ""
                opacity: parent.rowData && parent.rowData.isHidden ? 0.6 : 1
                anchors.left: mark.right
                anchors.leftMargin: 10
                anchors.right: parent.right
                anchors.rightMargin: Metrics.unit
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }

    // A file is one band of its own kind. A folder's per-kind totals come
    // from the index; until it has them the core is an empty faint track.
    Component {
        id: coreCell
        Item {
            property var value
            property int row
            property var rowData

            readonly property bool folder: rowData ? !!rowData.isFolder : false
            readonly property real bytes: Number(value ?? -1)
            Core {
                x: 16
                width: parent.width - 32
                anchors.verticalCenter: parent.verticalCenter
                share: table.largest > 0 && parent.bytes > 0 ? Math.sqrt(parent.bytes / table.largest) : 0
                bands: {
                    if (parent.folder || parent.bytes < 0 || !parent.rowData)
                        return []
                    const b = [0, 0, 0, 0, 0, 0, 0, 0]
                    b[Kinds.kindOf(String(parent.rowData.name ?? ""))] = Math.max(1, parent.bytes)
                    return b
                }
            }
        }
    }
}
