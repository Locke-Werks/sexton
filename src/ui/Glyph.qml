// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
// One icon from the theme's icon font. Code points are in Metrics.glyph.
//
// The box is size x size and the ink is centred in it by its own bounds.
// Centring the text's line box instead (AlignVCenter) leaves the icon off
// by the font's ascent/descent imbalance, which shows inside a square hover.
Text {
    id: g
    property string glyph
    property real size: 16

    text: glyph
    font.family: Metrics.iconFont
    font.pixelSize: size
    color: Theme.text
    width: size
    height: size
    horizontalAlignment: Text.AlignLeft
    verticalAlignment: Text.AlignTop
    leftPadding: (size - ink.tightBoundingRect.width) / 2 - ink.tightBoundingRect.x
    topPadding: (size - ink.tightBoundingRect.height) / 2 - (metrics.ascent + ink.tightBoundingRect.y)
    // Qt's renderer, which main.cpp sets to grayscale: native rendering
    // follows ClearType's subpixel setting and fringes on some panels.
    renderType: Text.QtRendering

    TextMetrics { id: ink; font: g.font; text: g.glyph }
    FontMetrics { id: metrics; font: g.font }
}
