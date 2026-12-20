// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
B.ComboBox {
    id: control

    implicitHeight: Metrics.controlHeight
    hoverEnabled: true
    font.family: Theme.font
    font.pixelSize: Metrics.fontBody

    contentItem: Label {
        leftPadding: Metrics.unit
        rightPadding: control.indicator.width
        text: control.displayText
        font: control.font
    }

    indicator: Glyph {
        x: control.width - width - Metrics.unit
        y: (control.height - height) / 2
        glyph: Metrics.glyph.chevronDown
        size: 11
        color: Theme.dim
    }

    background: Rectangle {
        radius: Metrics.radius
        color: control.hovered ? Metrics.surfaceRaised : Metrics.surfaceSunken
        border.width: 1
        border.color: control.visualFocus || control.popup.visible ? Metrics.focus : Metrics.line
    }

    delegate: B.ItemDelegate {
        required property int index
        required property var model
        width: ListView.view.width
        height: Metrics.rowHeight
        highlighted: control.highlightedIndex === index
        contentItem: Label {
            text: model[control.textRole] ?? model.modelData ?? ""
            color: highlighted ? Theme.bone : Theme.text
        }
        background: Rectangle { color: highlighted ? Metrics.hover : "transparent" }
    }

    popup: B.Popup {
        y: control.height + 2
        width: control.width
        implicitHeight: Math.min(contentItem.implicitHeight + 2, 320)
        padding: 1
        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: control.popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
            B.ScrollIndicator.vertical: B.ScrollIndicator {}
        }
        background: Rectangle {
            radius: Metrics.radius
            color: Metrics.surfaceRaised
            border.color: Metrics.line
        }
    }
}
