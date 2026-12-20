// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic as B
import Sexton.Ui

// Breadcrumbs for where the window is, each with a chevron that drops down
// its subfolders. A click on the bar's empty space, Ctrl+L or Alt+D turns
// it into a text field holding the path; Enter goes there, Esc goes back to
// the crumbs. A failed address keeps the field open with the reason.
FocusScope {
    id: bar

    required property Navigator navigator
    property bool editing: false

    implicitHeight: Metrics.controlHeight
    implicitWidth: 400

    function edit() {
        field.error = ""
        field.text = navigator.addressText
        editing = true
        field.forceActiveFocus()
        field.selectAll()
    }

    // The breadcrumb segment a drag is over, outlined; -1 for none.
    property int dropCrumb: -1

    // The segment at (x, y) in the bar's coordinates: {index, location}, or
    // null. Only while the crumbs, not the text field, are showing.
    function crumbAt(x, y) {
        if (editing)
            return null
        for (let i = 0; i < crumbs.count; ++i) {
            const item = crumbs.itemAtIndex(i)
            if (!item)
                continue
            const p = item.mapFromItem(bar, x, y)
            if (item.contains(p))
                return { index: i, location: bar.navigator.breadcrumbs[i].location }
        }
        return null
    }

    function stopEditing() {
        editing = false
        field.error = ""
    }

    Connections {
        target: bar.navigator
        function onLocationChanged() {
            bar.stopEditing()
            crumbs.positionViewAtEnd()
        }
        function onNavigationFailed(text, error) {
            if (bar.editing)
                field.error = error
        }
        function onCrumbChildrenReady(index, children) {
            childMenu.fill(index, children)
        }
    }

    Rectangle {
        anchors.fill: parent
        visible: !bar.editing
        // The path reads as text on the canvas, not a field: the volume in
        // bone, the folder you are in in text, the rest dim. Click a part to
        // go there, the empty space to type.
        color: "transparent"

        MouseArea {
            anchors.fill: parent
            cursorShape: Qt.IBeamCursor
            onClicked: bar.edit()
        }

        Image {
            id: placeIcon
            source: bar.navigator.location.iconSource
            sourceSize: Qt.size(16, 16)
            width: 0
            height: 16
            visible: false
            asynchronous: true
            anchors.left: parent.left
            anchors.leftMargin: Metrics.unit
            anchors.verticalCenter: parent.verticalCenter
        }

        ListView {
            id: crumbs
            anchors.left: placeIcon.right
            anchors.leftMargin: 2
            anchors.right: parent.right
            anchors.rightMargin: Metrics.unit
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            orientation: ListView.Horizontal
            clip: true
            interactive: contentWidth > width
            boundsBehavior: Flickable.StopAtBounds
            model: bar.navigator.breadcrumbs
            onCountChanged: positionViewAtEnd()

            delegate: Row {
                id: crumb
                required property var modelData
                required property int index
                height: crumbs.height

                B.AbstractButton {
                    id: crumbButton
                    height: parent.height - 6
                    anchors.verticalCenter: parent.verticalCenter
                    width: crumbLabel.implicitWidth + Metrics.unit * 1.5
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    onClicked: bar.navigator.goToCrumb(crumb.index)
                    background: Rectangle {
                        radius: Metrics.radius
                        color: crumbButton.down ? Theme.boneWash : crumbButton.hovered ? Theme.surface2 : "transparent"
                        // Outlined while a drag is over this segment.
                        border.width: bar.dropCrumb === crumb.index ? 1 : 0
                        border.color: Theme.bone
                    }
                    contentItem: Label {
                        id: crumbLabel
                        text: crumb.modelData.title
                        readonly property bool volume: crumb.index === 0 && /^[A-Za-z]:/.test(String(crumb.modelData.title).replace(/.*\(([A-Za-z]:)\).*/, "$1"))
                        color: crumb.index === crumbs.count - 1 ? Theme.text : volume ? Theme.bone : Theme.dim
                        font.pixelSize: Theme.sizeName
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideNone
                    }
                }
                B.AbstractButton {
                    id: chevron
                    height: parent.height - 6
                    width: 18
                    anchors.verticalCenter: parent.verticalCenter
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    onClicked: {
                        childMenu.anchorItem = chevron
                        bar.navigator.requestCrumbChildren(crumb.index)
                    }
                    background: Rectangle {
                        radius: Metrics.radius
                        color: chevron.down ? Theme.boneWash : chevron.hovered ? Theme.surface2 : "transparent"
                    }
                    contentItem: Text {
                        text: "/"
                        color: Theme.dim
                        font.family: Theme.font
                        font.pixelSize: Theme.sizeName
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }
    }

    TextField {
        id: field
        anchors.fill: parent
        visible: bar.editing
        placeholderText: qsTr("type a path, a folder name or shell:downloads")
        onAccepted: bar.navigator.navigate(text)
        onTextEdited: error = ""
        Keys.onEscapePressed: event => {
            bar.stopEditing()
            event.accepted = true
        }
        onActiveFocusChanged: {
            if (!activeFocus)
                bar.stopEditing()
        }

        B.ToolTip.visible: error.length > 0 && bar.editing
        B.ToolTip.text: error
    }

    // A crumb's subfolders; filled when the navigator answers.
    Menu {
        id: childMenu

        property Item anchorItem
        property var entries: []

        function fill(index, children) {
            while (count > 0)
                takeItem(0).destroy()
            entries = children
            if (children.length === 0) {
                addItem(emptyEntry.createObject(childMenu))
            } else {
                for (let i = 0; i < children.length; ++i) {
                    const item = entry.createObject(childMenu, { text: children[i].title, location: children[i].location })
                    addItem(item)
                }
            }
            if (anchorItem)
                popup(anchorItem, 0, anchorItem.height)
        }

        Component {
            id: entry
            MenuItem {
                property var location
                glyph: Metrics.glyph.folder
                onTriggered: bar.navigator.navigateTo(location)
            }
        }
        Component {
            id: emptyEntry
            MenuItem {
                text: qsTr("no subfolders")
                enabled: false
            }
        }
    }
}
