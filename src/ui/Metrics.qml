// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick
// Sizes and the few colours the kit derives from Theme. Everything else comes
// from Theme directly, so a theme switch restyles every app at once.
QtObject {
    readonly property int unit: 8
    readonly property int rowHeight: 28
    readonly property int controlHeight: 30
    readonly property int toolbarHeight: 42
    readonly property int radius: Theme.radius

    readonly property int fontSmall: 11
    readonly property int fontBody: 13
    readonly property int fontLarge: 16
    readonly property int fontTitle: 20

    readonly property color surface: Theme.surface
    readonly property color surfaceSunken: Theme.canvas
    readonly property color surfaceRaised: Theme.surface2
    readonly property color line: Theme.line
    readonly property color hover: Theme.hover
    readonly property color selection: Theme.boneWash
    // Selection is marked by a bar of bone at the row's leading edge as well as the wash.
    readonly property int selectionBar: 3
    readonly property color focus: Theme.bone
    readonly property color warning: Theme.crimsonText
    readonly property color success: Theme.dim

    readonly property string iconFont: "segoe fluent icons"

    readonly property GlyphSet glyph: GlyphSet {}
}
