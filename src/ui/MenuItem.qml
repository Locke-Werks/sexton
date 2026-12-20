// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
B.MenuItem {
    id: item

    property string glyph
    // An image instead of a glyph (a shell verb's own icon); wins over glyph.
    property url iconSource
    property string shortcutText
    // The item Enter or a double-click would run, drawn bold as Windows does.
    property bool isDefault: false

    implicitHeight: Metrics.rowHeight
    implicitWidth: contentItem.implicitWidth + 2 * Metrics.unit
    hoverEnabled: true
    font.family: Theme.font
    font.pixelSize: Metrics.fontBody

    // Wide enough for the text, the shortcut and the submenu arrow, so a menu
    // sizes to its longest entry instead of a fixed width.
    contentItem: Item {
        implicitWidth: row.implicitWidth + (item.shortcutText.length > 0 ? shortcut.implicitWidth + Metrics.unit : 0)
            + (arrow.visible ? arrow.implicitWidth + Metrics.unit : 0)
        Row {
            id: row
            spacing: Metrics.unit
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            Item {
                width: 18
                height: 18
                anchors.verticalCenter: parent.verticalCenter
                Image {
                    anchors.fill: parent
                    visible: item.iconSource.toString().length > 0 && !item.checkable
                    source: item.iconSource
                    sourceSize: Qt.size(32, 32)
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                    opacity: item.enabled ? 1 : 0.4
                }
                Glyph {
                    anchors.fill: parent
                    visible: item.checkable || item.iconSource.toString().length === 0
                    glyph: item.checkable ? (item.checked ? "" : "") : item.glyph
                    size: 13
                    color: item.checked ? Theme.bone : Theme.dim
                }
            }
            Label {
                text: item.text
                // The default item (what Enter would run) is bone, not bold:
                // bone is what Enter will do.
                color: !item.enabled ? Theme.faint : item.isDefault ? Theme.bone : Theme.text
                anchors.verticalCenter: parent.verticalCenter
            }
            Item { width: Metrics.unit * 3; height: 1 }
        }
        Label {
            id: shortcut
            text: item.shortcutText
            dim: true
            font.family: Theme.mono
            font.pixelSize: Theme.sizeMicro
            anchors.right: arrow.visible ? arrow.left : parent.right
            anchors.rightMargin: Metrics.unit
            anchors.verticalCenter: parent.verticalCenter
        }
        Glyph {
            id: arrow
            visible: item.subMenu !== null
            glyph: Metrics.glyph.chevronRight
            size: 9
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
        }
    }

    arrow: null
    indicator: null

    background: Rectangle {
        radius: Theme.radiusRow
        color: item.highlighted ? Theme.boneWash : "transparent"
    }
}
