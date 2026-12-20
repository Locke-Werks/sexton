// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import Sexton.Ui

// Files' own Properties for several items at once: what they are, where,
// how much they hold (measured on the app pool, filling in as it goes), and
// their read-only and hidden attributes. One item keeps the shell's own
// sheet, which the helper shows.
Dialog {
    id: dialog

    // Parsing paths of items on disk.
    property var paths: []

    signal failed(string message)

    function show(list) {
        paths = list
        info.paths = list
        // The same selection again is measured again.
        if (!info.running)
            info.refresh()
        open()
    }

    title: qsTr("%1 items").arg(paths.length)
    acceptText: qsTr("apply")
    rejectText: qsTr("close")
    acceptEnabled: dialog.primed && (readOnlyBox.checkState !== readOnlyBox.initial || hiddenBox.checkState !== hiddenBox.initial)

    // A tri-state box starts as the items are (none, all, some) and gives
    // -1, 0 or 1 for SelectionInfo.setAttributes.
    component AttributeBox: CheckBox {
        property int initial: Qt.Unchecked
        function start(state) {
            tristate = state === 2
            initial = state === 1 ? Qt.Checked : state === 2 ? Qt.PartiallyChecked : Qt.Unchecked
            checkState = initial
        }
        function wanted() {
            if (checkState === initial)
                return -1
            return checkState === Qt.Checked ? 1 : checkState === Qt.Unchecked ? 0 : -1
        }
    }

    // The boxes take the items' attributes once, when the first count is
    // in; later counts only fill in sizes.
    property bool primed: false
    onPathsChanged: primed = false

    SelectionInfo {
        id: info
        onChanged: {
            if (!info.running && !dialog.primed && info.paths.length > 0) {
                dialog.primed = true
                readOnlyBox.start(info.readOnly)
                hiddenBox.start(info.hidden)
            }
        }
        onAttributesApplied: (ok, errors) => {
            if (!ok)
                dialog.failed(errors.join("\n"))
        }
    }

    PropertyList {
        Layout.fillWidth: true
        Layout.preferredWidth: 420
        model: [
            { label: qsTr("type"), value: info.typeText.length > 0 ? qsTr("all of type %1").arg(info.typeText) : qsTr("multiple types") },
            { label: qsTr("location"), value: info.location.length > 0 ? info.location : qsTr("multiple folders") },
            { label: qsTr("size"), value: Format.size(info.bytes) + (info.running ? "  " + qsTr("(counting)") : "") },
            { label: qsTr("contains"), value: qsTr("%1, %2")
                  .arg(Format.count(info.files, qsTr("file"), qsTr("files")))
                  .arg(Format.count(info.folders, qsTr("folder"), qsTr("folders"))) },
        ]
    }

    Label {
        text: qsTr("attributes")
        dim: true
        Layout.topMargin: Metrics.unit
    }
    RowLayout {
        spacing: Metrics.unit * 2
        AttributeBox {
            id: readOnlyBox
            text: qsTr("read-only")
            enabled: dialog.primed
        }
        AttributeBox {
            id: hiddenBox
            text: qsTr("hidden")
            enabled: dialog.primed
        }
    }

    onAccepted: info.setAttributes(readOnlyBox.wanted(), hiddenBox.wanted())
    onClosed: info.cancel()
}
