// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
// Body text in the theme's UI font. `dim` for secondary text.
Text {
    property bool dim: false

    color: dim ? Theme.dim : Theme.text
    font.family: Theme.font
    font.pixelSize: Metrics.fontBody
    elide: Text.ElideRight
    verticalAlignment: Text.AlignVCenter
    // Qt's renderer, which main.cpp sets to grayscale: native rendering
    // follows ClearType's subpixel setting and fringes on some panels.
    renderType: Text.QtRendering
}
