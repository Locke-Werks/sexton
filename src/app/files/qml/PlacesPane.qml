// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic as B
import Sexton.Ui
import "FilesFormat.js" as FilesFormat

// The navigation pane: PlacesModel's roots in Explorer's groups, drives with
// a free-space bar. Shared by Files and its picker. The kit's SideNav takes
// glyphs only; places want the shell's own icons and the drive bars, so this
// draws its own rows in the same style.
ListView {
    id: pane
    SmoothWheel { flick: pane }

    // The place to mark as current, by parsing name.
    property string currentParsingName
    // Files lets items be dropped on places (through its DropSite); the
    // picker does not.
    property bool acceptDrops: false
    // Files offers pinning (a place's menu, folders dropped on the Quick
    // access heading) and opening places elsewhere; the picker does not.
    property bool allowPinning: false

    signal activated(var location)
    // Middle-click: the place in a new tab.
    signal activatedInNewTab(var location)
    signal activatedInNewWindow(var location)
    // Pin (or, with pin false, unpin) folders in Quick access.
    signal pinRequested(var paths, bool pin)
    // A "just landed" file: its folder opens with it selected.
    signal pathActivated(string path)

    // Files that arrived most recently anywhere on the local disks, from the
    // index service's journal follow. Empty, and hidden, without the service.
    property var landed: []
    function refreshLanded() {
        landed = Host.indexOnline ? Host.justLanded(8) : []
    }
    Timer {
        interval: 5000
        running: pane.visible
        repeat: true
        triggeredOnStart: true
        onTriggered: { Host.refreshIndexState(); pane.refreshLanded() }
    }
    footer: Column {
        width: pane.width
        visible: pane.landed.length > 0
        topPadding: 12
        Label {
            x: 16
            height: 28
            verticalAlignment: Text.AlignVCenter
            text: qsTr("just landed")
            dim: true
        }
        Repeater {
            model: pane.landed
            delegate: Item {
                id: landedRow
                required property var modelData
                width: pane.width
                height: Theme.rowHeight
                HoverHandler { id: landedHover }
                Rectangle { anchors.fill: parent; color: landedHover.hovered ? Theme.hover : "transparent" }
                Label {
                    x: 16
                    width: parent.width - 24
                    anchors.verticalCenter: parent.verticalCenter
                    text: landedRow.modelData.name
                    elide: Text.ElideMiddle
                }
                TapHandler { onTapped: pane.pathActivated(landedRow.modelData.path) }
            }
        }
    }

    function refresh() {
        (model as PlacesModel).refreshAll()
    }

    implicitWidth: Theme.railWidth
    topMargin: 12
    clip: true
    focus: true
    keyNavigationEnabled: true
    boundsBehavior: Flickable.StopAtBounds
    currentIndex: -1
    model: PlacesModel {}

    B.ScrollIndicator.vertical: B.ScrollIndicator {}

    Keys.onReturnPressed: {
        if (currentItem)
            pane.activated((currentItem as PlaceRow).location)
    }
    Keys.onSpacePressed: {
        if (currentItem)
            pane.activated((currentItem as PlaceRow).location)
    }

    section.property: "group"
    section.criteria: ViewSection.FullString
    section.delegate: Label {
        id: heading
        required property string section
        readonly property string title: FilesFormat.groupTitle(section)
        readonly property bool pins: pane.allowPinning && section === "quick"
        width: pane.width
        height: title.length > 0 ? 32 : Metrics.unit
        text: heading.pins && pane.pinHover ? qsTr("drop to pin to quick access") : title.toLowerCase()
        color: heading.pins && pane.pinHover ? Theme.bone : Theme.dim
        font.pixelSize: Theme.sizeHead
        font.letterSpacing: 0.4
        leftPadding: 22
        verticalAlignment: Text.AlignBottom
        bottomPadding: 4
    }

    // Drops, as the window's DropSite hit-tests them: the row a drag is
    // over is outlined, and the Quick access heading says it pins.
    property int dropIndex: -1
    property bool pinHover: false

    // {folder, kind} for DropSite.setTarget, at (x, y) in the pane's own
    // coordinates. Folders dropped on the Quick access heading or on Home
    // are pinned, as in Explorer's navigation pane; on the Recycle Bin,
    // deleted; on a place on disk, copied or moved there.
    function dropTargetAt(x, y) {
        clearDropHighlight()
        if (!acceptDrops)
            return { folder: "", kind: "" }
        const cy = y + contentY
        const first = itemAtIndex(0)
        if (allowPinning && first && cy >= 0 && cy < first.y) {
            pinHover = true
            return { folder: "", kind: "pin" }
        }
        const index = indexAt(x, cy)
        if (index < 0)
            return { folder: "", kind: "" }
        const row = itemAtIndex(index) as PlaceRow
        if (!row)
            return { folder: "", kind: "" }
        dropIndex = index
        if (row.kind === "home")
            return allowPinning ? { folder: "", kind: "pin" } : { folder: "", kind: "" }
        if (row.isBin)
            return { folder: "", kind: "recycle" }
        if (row.location.isFileSystem)
            return { folder: row.location.path, kind: "folder" }
        return { folder: row.location.parsingName, kind: "virtual" }
    }

    function clearDropHighlight() {
        dropIndex = -1
        pinHover = false
    }

    // A place's own menu: where to open it, and its Quick access pin.
    property var menuPlace: null
    Menu {
        id: placeMenu
        MenuItem {
            text: qsTr("open in new tab")
            onTriggered: pane.activatedInNewTab(pane.menuPlace.location)
        }
        MenuItem {
            text: qsTr("open in new window")
            onTriggered: pane.activatedInNewWindow(pane.menuPlace.location)
        }
        MenuSeparator {
            visible: pinItem.visible
            height: visible ? implicitHeight : 0
        }
        MenuItem {
            id: pinItem
            readonly property bool pinned: pane.menuPlace ? pane.menuPlace.pinned : false
            visible: pane.menuPlace !== null && (pinned || (pane.menuPlace.location.isFileSystem && pane.menuPlace.kind !== "drive"))
            height: visible ? implicitHeight : 0
            text: pinned ? qsTr("unpin from quick access") : qsTr("pin to quick access")
            onTriggered: pane.pinRequested([pane.menuPlace.location.parsingName], !pinned)
        }
    }

    component PlaceRow: B.ItemDelegate {
        id: row

        required property int index
        required property string name
        required property var location
        required property string iconSource
        required property string kind
        required property real totalBytes
        required property real freeBytes
        required property bool pinned

        readonly property bool isDrive: kind === "drive" && totalBytes > 0
        readonly property bool isBin: kind === "recyclebin"
        readonly property bool current: pane.currentParsingName.length > 0
            && String(location.parsingName).toLowerCase() === pane.currentParsingName.toLowerCase()

        width: pane.width
        // Rail entries: 14px names, a mono readout on the right, and for a
        // volume a 3px used-space track under it. No padding on the delegate
        // itself; the content places everything.
        height: isDrive ? 46 : 34
        implicitHeight: height
        padding: 0
        hoverEnabled: true
        highlighted: current || pane.dropIndex === index
        focusPolicy: Qt.NoFocus
        onClicked: {
            pane.currentIndex = index
            pane.activated(location)
        }

        readonly property real used: totalBytes > 0 ? 1 - freeBytes / totalBytes : 0
        // Under 5% free is the one place red belongs in the rail: it is about
        // to stop taking files.
        readonly property bool low: isDrive && freeBytes >= 0 && freeBytes / totalBytes < 0.05

        // The delegate takes the left button only; a middle press lands here.
        TapHandler {
            acceptedButtons: Qt.MiddleButton
            onTapped: pane.activatedInNewTab(row.location)
        }
        TapHandler {
            acceptedButtons: Qt.RightButton
            enabled: pane.allowPinning
            onTapped: point => {
                pane.menuPlace = row
                const p = row.mapToItem(pane, point.position.x, point.position.y)
                placeMenu.popup(pane, p.x, p.y)
            }
        }

        background: Rectangle {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            anchors.topMargin: 1
            anchors.bottomMargin: 1
            radius: Theme.radius
            color: row.current ? Theme.surface2 : pane.dropIndex === row.index ? Theme.boneWash
                 : row.hovered ? Theme.hover : "transparent"
            Behavior on color { enabled: !row.current; ColorAnimation { duration: Theme.hoverMs } }
            border.width: pane.dropIndex === row.index || (pane.activeFocus && pane.currentIndex === row.index) ? 1 : 0
            border.color: Theme.bone
            Rectangle {
                visible: row.current
                width: 3
                height: 20
                radius: 2
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                color: Theme.bone
            }
        }

        contentItem: Item {
            // The shell's own icon: the rail's colour comes from what the
            // places are, not from painted categories.
            Image {
                id: placeIcon
                source: row.iconSource
                sourceSize: Qt.size(16, 16)
                width: 16
                height: 16
                asynchronous: true
                opacity: row.current || row.hovered ? 1 : 0.85
                anchors.left: parent.left
                anchors.leftMargin: 8 + 12
                anchors.verticalCenter: title.verticalCenter
            }
            Text {
                id: title
                text: row.name
                color: row.current ? Theme.text : Theme.dim
                font.family: Theme.font
                font.pixelSize: Theme.sizeNav
                elide: Text.ElideRight
                renderType: Text.QtRendering
                anchors.left: placeIcon.right
                anchors.leftMargin: 9
                anchors.right: readout.left
                anchors.rightMargin: 8
                y: row.isDrive ? 7 : (parent.height - height) / 2
            }
            Text {
                id: readout
                text: row.isDrive ? qsTr("%1 free").arg(Format.size(row.freeBytes)) : ""
                color: row.low ? Theme.crimsonText : Theme.dim
                font.family: Theme.mono
                font.pixelSize: Theme.sizeMicro
                renderType: Text.QtRendering
                anchors.right: parent.right
                anchors.rightMargin: 8 + 12
                anchors.baseline: title.baseline
            }
            Rectangle {
                visible: row.isDrive
                anchors.left: title.left
                anchors.right: readout.right
                anchors.top: title.bottom
                anchors.topMargin: 6
                height: 3
                radius: 2
                color: Theme.faint
                Rectangle {
                    width: parent.width * row.used
                    height: parent.height
                    radius: 2
                    color: row.low ? Theme.crimson : Theme.bone
                }
            }
        }
    }

    delegate: PlaceRow {}
}
