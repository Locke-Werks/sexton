// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
// What a view shows when it has nothing to show: say what would appear and,
// where it helps, how to get it there.
Column {
    property string glyph: Metrics.glyph.info
    property string title
    property string text

    spacing: Metrics.unit
    width: Math.min(parent ? parent.width - 4 * Metrics.unit : 360, 420)

    Glyph {
        glyph: parent.glyph
        size: 32
        color: Theme.dim
        anchors.horizontalCenter: parent.horizontalCenter
    }
    Label {
        text: parent.title
        font.pixelSize: Metrics.fontLarge
        width: parent.width
        horizontalAlignment: Text.AlignHCenter
    }
    Label {
        text: parent.text
        dim: true
        visible: text.length > 0
        width: parent.width
        wrapMode: Text.Wrap
        elide: Text.ElideNone
        horizontalAlignment: Text.AlignHCenter
    }
}
