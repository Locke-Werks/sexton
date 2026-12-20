// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import Sexton.Ui

// The selected file opened up. `made of` is the file's own layers as an
// upright core in its kind's hue; `on disk` is what the file system knows.
// Bind `inspector` to a sexton::inspector::Inspector.
Rectangle {
    id: root
    required property var inspector

    // Layer height: log scale with a 20px floor so a 32-byte header stays
    // clickable beside a gigabyte of data. The printed size is the truth.
    function layerHeight(size) {
        return Math.max(20, Math.round(Math.log(size + 1) / Math.LN10 * 14))
    }
    function hueFor(key) {
        for (let i = 0; i < Theme.kinds.length; ++i)
            if (Theme.kinds[i].key === key)
                return Theme.kinds[i].hue
        return Theme.kindData
    }
    readonly property color hue: hueFor(inspector ? inspector.kindKey : "data")

    implicitWidth: Theme.inspectorWidth
    color: Theme.surface

    Flickable {
        id: flick
        anchors.fill: parent
        anchors.margins: 12
        contentHeight: column.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        SmoothWheel { flick: flick }

        Column {
            id: column
            width: flick.width
            spacing: 10

            Label {
                width: parent.width
                text: root.inspector && root.inspector.path.length ? root.inspector.path.split(/[\\/]/).pop().toLowerCase() : ""
                font.pixelSize: Metrics.fontLarge
            }
            Row {
                spacing: 8
                Label { text: root.inspector ? root.inspector.format : ""; dim: true }
                Label {
                    text: root.inspector && root.inspector.fileSize > 0 ? Format.size(root.inspector.fileSize) : ""
                    font.family: Theme.mono
                    dim: true
                }
            }
            Label {
                visible: root.inspector && root.inspector.busy
                text: "reading"
                dim: true
            }
            Label {
                width: parent.width
                visible: root.inspector && root.inspector.error.length > 0
                text: root.inspector ? root.inspector.error.toLowerCase() : ""
                color: Theme.crimsonText
                wrapMode: Text.Wrap
                elide: Text.ElideNone
            }

            // ------------------------------------------------ made of
            Label { text: "made of"; dim: true; visible: layerRepeater.count > 0 }
            Column {
                width: parent.width
                spacing: 1
                Repeater {
                    id: layerRepeater
                    model: root.inspector ? root.inspector.layers : []
                    delegate: Item {
                        id: layer
                        required property var modelData
                        readonly property bool selected: root.inspector.selectedLayer === modelData.index
                        width: parent ? parent.width : 0
                        height: root.layerHeight(modelData.size)

                        Rectangle {
                            id: band
                            width: 28
                            height: parent.height
                            color: Qt.rgba(root.hue.r, root.hue.g, root.hue.b, 0.3 + 0.7 * layer.modelData.strength)
                            border.width: layer.selected ? 2 : 0
                            border.color: Theme.bone
                        }
                        Rectangle {
                            anchors.fill: parent
                            anchors.leftMargin: 34
                            radius: Theme.radiusRow
                            color: layer.selected ? Theme.boneWash : hover.hovered ? Theme.hover : "transparent"
                        }
                        Label {
                            anchors.left: band.right
                            anchors.leftMargin: 12
                            anchors.right: sizeText.left
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            text: layer.modelData.label.length ? layer.modelData.name + "  " + layer.modelData.label : layer.modelData.name
                            color: layer.modelData.truncated ? Theme.crimsonText : Theme.text
                        }
                        Label {
                            id: sizeText
                            anchors.right: parent.right
                            anchors.rightMargin: 6
                            anchors.verticalCenter: parent.verticalCenter
                            text: layer.modelData.sizeText
                            font.family: Theme.mono
                            dim: true
                        }
                        HoverHandler { id: hover }
                        TapHandler { onTapped: root.inspector.selectedLayer = layer.modelData.index }
                    }
                }
            }

            // ------------------------------------------------ fields
            Column {
                width: parent.width
                spacing: 0
                visible: fieldRepeater.count > 0
                Repeater {
                    id: fieldRepeater
                    model: root.inspector ? root.inspector.fields : []
                    delegate: Item {
                        required property var modelData
                        width: parent ? parent.width : 0
                        height: Math.max(Metrics.rowHeight - 6, valueText.implicitHeight + 6)
                        Label {
                            id: nameText
                            width: parent.width * 0.42
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.name
                            dim: true
                        }
                        Label {
                            id: valueText
                            anchors.left: nameText.right
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.value
                            wrapMode: Text.WrapAnywhere
                            elide: Text.ElideNone
                            maximumLineCount: 3
                            font.family: /^[0-9a-fx., :/-]+$/.test(modelData.value) ? Theme.mono : Theme.font
                        }
                    }
                }
            }

            // Unknown files: first bytes in the same layout.
            Text {
                visible: root.inspector && !root.inspector.busy && !root.inspector.parsed && root.inspector.headHex.length > 0
                width: parent.width
                text: root.inspector ? root.inspector.headHex : ""
                color: Theme.dim
                font.family: Theme.mono
                font.pixelSize: Metrics.fontSmall
                wrapMode: Text.WrapAnywhere
            }

            // ------------------------------------------------ on disk
            Label { text: "on disk"; dim: true; visible: diskRepeater.count > 0 }
            Column {
                width: parent.width
                Repeater {
                    id: diskRepeater
                    model: root.inspector ? root.inspector.disk : []
                    delegate: Item {
                        required property var modelData
                        width: parent ? parent.width : 0
                        height: Math.max(Metrics.rowHeight - 6, diskValue.implicitHeight + 6)
                        Label {
                            id: diskName
                            width: parent.width * 0.42
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.name
                            dim: true
                        }
                        Label {
                            id: diskValue
                            anchors.left: diskName.right
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            text: modelData.value
                            color: modelData.loss ? Theme.crimsonText : Theme.text
                            wrapMode: Text.WrapAnywhere
                            elide: Text.ElideNone
                            maximumLineCount: 3
                        }
                    }
                }
            }
        }
    }
}
