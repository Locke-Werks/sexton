// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// The Sexton design system's tokens (artifact project/qml.md), plus the two
// Windows settings it defers to. In a contrast theme every colour falls back
// to the system's; kind is still in the extension and state still in words.
QtObject {
    readonly property bool contrast: SystemLook.highContrast
    // Windows "animation effects". Off: every transition happens at once.
    readonly property bool animations: SystemLook.animations && !contrast

    readonly property color canvas:         contrast ? SystemLook.window : "#000000"
    readonly property color surface:        contrast ? SystemLook.window : "#0e0e0e"
    readonly property color surface2:       contrast ? SystemLook.window : "#161616"
    readonly property color hover:          contrast ? SystemLook.window : "#101010"
    readonly property color line:           contrast ? SystemLook.windowText : "#262626"
    readonly property color edge:           contrast ? SystemLook.windowText : "#6a6a6a"
    readonly property color text:           contrast ? SystemLook.windowText : "#ececec"
    readonly property color dim:            contrast ? SystemLook.windowText : "#8a8a8a"
    readonly property color faint:          contrast ? SystemLook.grayText : "#4a4a4a"
    readonly property color bone:           contrast ? SystemLook.highlight : "#e4d8bf"
    readonly property color boneWash:       contrast ? SystemLook.highlight : "#24e4d8bf"
    readonly property color boneInk:        contrast ? SystemLook.highlightText : "#000000"
    readonly property color crimson:        contrast ? SystemLook.hotlight : "#d6262a"
    readonly property color crimsonText:    contrast ? SystemLook.windowText : "#ff6a62"
    readonly property color crimsonInk:     contrast ? SystemLook.highlightText : "#ffffff"
    readonly property color kindCode:       contrast ? SystemLook.windowText : "#3a9be8"
    readonly property color kindDocs:       contrast ? SystemLook.windowText : "#94e2d5"
    readonly property color kindImage:      contrast ? SystemLook.windowText : "#3fb27f"
    readonly property color kindVideo:      contrast ? SystemLook.windowText : "#b36bff"
    readonly property color kindAudio:      contrast ? SystemLook.windowText : "#e05ab0"
    readonly property color kindArchive:    contrast ? SystemLook.windowText : "#f0a030"
    readonly property color kindProgram:    contrast ? SystemLook.windowText : "#fab387"
    readonly property color kindData:       contrast ? SystemLook.windowText : "#7f7f7f"
    // Text over a bone-wash row: in a contrast theme the wash is the
    // highlight colour, so text on it must switch too.
    readonly property color selectedText:   contrast ? SystemLook.highlightText : text

    // Core bands are always drawn in this order.
    readonly property var kinds: [
        { key: "code", hue: kindCode, label: "code" }, { key: "docs", hue: kindDocs, label: "documents" },
        { key: "image", hue: kindImage, label: "images" }, { key: "video", hue: kindVideo, label: "video" },
        { key: "audio", hue: kindAudio, label: "audio" }, { key: "archive", hue: kindArchive, label: "archives" },
        { key: "program", hue: kindProgram, label: "programs" }, { key: "data", hue: kindData, label: "data" }
    ]
    function kindHue(index) { return kinds[index] ? kinds[index].hue : kindData }

    readonly property string font: "Segoe UI Variable Text"
    readonly property string mono: "Cascadia Mono"
    readonly property int rowHeight: 28      // 24 dense, 34 roomy
    readonly property int railWidth: 184
    readonly property int inspectorWidth: 300
    readonly property int titleBarHeight: 38
    readonly property int addressHeight: 46
    readonly property int stripHeight: 52
    readonly property int radius: 6
    readonly property int radiusRow: 4
    readonly property int radiusStone: 5
    readonly property int radiusHair: 1

    // Type scale (px).
    readonly property int sizeAsk: 22
    readonly property int sizeTitle: 16
    readonly property int sizeNav: 14
    readonly property int sizeName: 13
    readonly property int sizeHead: 12
    readonly property int sizeValue: 12
    readonly property int sizeMicro: 11

    readonly property int hoverMs: animations ? 120 : 0
    readonly property int closeMs: animations ? 160 : 0
    readonly property int resizeMs: animations ? 220 : 0
}
