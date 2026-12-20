// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import Sexton.Ui
import "FilesFormat.js" as FilesFormat

// The preview pane (Alt+P): the start of a text file, a picture at the
// pane's size, or for anything else the thumbnail its type's provider draws
// in sexton-shellhost.exe. See FilePreview for why third-party preview
// handlers are not hosted here.
Rectangle {
    id: pane

    // One row's roles (FolderModel.get or FolderSearch.get), or null.
    property var entry: null
    // Selected rows, to say how many when it is more than one.
    property int selectedCount: 0

    color: Metrics.surface

    FilePreview {
        id: preview
        objectName: "filePreview"
        path: pane.entry ? pane.entry.parsingPath : ""
        isFolder: pane.entry ? pane.entry.isFolder === true : false
    }

    // Thumbnails are requested in steps, so resizing the pane does not ask
    // the helper for a new one at every pixel.
    function step(v) {
        return Math.min(1024, Math.max(128, Math.ceil(v / 128) * 128))
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Metrics.unit
        spacing: Metrics.unit
        visible: preview.kind !== "none" || preview.loading

        TextArea {
            visible: preview.kind === "text"
            readOnly: true
            mono: true
            text: preview.text
            Layout.fillWidth: true
            Layout.fillHeight: true
        }

        Item {
            visible: preview.kind === "image" || preview.kind === "other" || preview.kind === "folder"
            Layout.fillWidth: true
            Layout.fillHeight: true

            Image {
                id: picture
                anchors.fill: parent
                source: parent.visible ? preview.imageSource : ""
                sourceSize: Qt.size(pane.step(width), pane.step(height))
                asynchronous: true
                cache: false
                // A type icon standing in for a thumbnail stays at its own
                // size rather than being blown up to the pane's. Decided by kind,
                // not by implicit size, which Qt 6.11 ties back to fillMode.
                fillMode: preview.kind === "image" ? Image.PreserveAspectFit : Image.Pad
            }
        }

        Label {
            visible: preview.truncated
            dim: true
            text: qsTr("showing the first %1").arg(Format.size(preview.textLimit))
            Layout.fillWidth: true
        }

        Label {
            visible: preview.error.length > 0
            text: preview.error
            color: Theme.crimsonText
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            Layout.fillWidth: true
        }

        // What Explorer's details pane would say about it.
        Label {
            text: pane.entry ? pane.entry.displayName : ""
            font.pixelSize: Metrics.fontLarge
            Layout.fillWidth: true
        }
        Label {
            dim: true
            text: {
                if (!pane.entry)
                    return ""
                const parts = [pane.entry.typeText]
                if (!pane.entry.isFolder && pane.entry.size >= 0)
                    parts.push(Format.size(pane.entry.size))
                if (pane.entry.dateModified)
                    parts.push(FilesFormat.date(pane.entry.dateModified))
                return parts.filter(p => p && String(p).length > 0).join("  ·  ")
            }
            Layout.fillWidth: true
        }
    }

    EmptyState {
        anchors.centerIn: parent
        width: parent.width - Metrics.unit * 4
        visible: preview.kind === "none" && !preview.loading
        glyph: Metrics.glyph.document
        title: pane.selectedCount > 1 ? qsTr("%1 items selected").arg(pane.selectedCount) : qsTr("no preview")
        text: pane.selectedCount > 1 ? "" : qsTr("select a file to see its contents here.")
    }
}
