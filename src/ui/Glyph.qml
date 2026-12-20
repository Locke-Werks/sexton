// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
// One icon from the theme's icon font. Code points are in Metrics.glyph.
Text {
    property string glyph
    property real size: 16

    text: glyph
    font.family: Metrics.iconFont
    font.pixelSize: size
    color: Theme.text
    horizontalAlignment: Text.AlignHCenter
    verticalAlignment: Text.AlignVCenter
    // Qt's renderer, which main.cpp sets to grayscale: native rendering
    // follows ClearType's subpixel setting and fringes on some panels.
    renderType: Text.QtRendering
}
