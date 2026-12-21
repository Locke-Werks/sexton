// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A core sample: length is how big something is, bands are what it is made
// of, in Theme.kinds order, 1px apart, never narrower than 2px.
//
//   bands     8 numbers (bytes per kind). Empty or all zero: a faint track,
//             since an unknown is never drawn as a guess.
//   share     0..1 of the available width (callers pass sqrt(size/largest)).
//   tall      14px instead of 8px (the strip along the window bottom).
//   interactive  bands take clicks and report them through bandClicked.
Item {
    id: core

    property var bands: []
    property real share: 1
    property bool tall: false
    property bool interactive: false
    signal bandClicked(int kind)

    implicitHeight: tall ? 14 : 8
    implicitWidth: 170

    readonly property real _total: {
        let t = 0
        for (let i = 0; i < bands.length; ++i)
            t += Math.max(0, Number(bands[i]) || 0)
        return t
    }
    readonly property var _present: {
        const out = []
        for (let i = 0; i < bands.length; ++i)
            if ((Number(bands[i]) || 0) > 0)
                out.push(i)
        return out
    }
    readonly property real _length: Math.max(2, width * Math.max(0, Math.min(1, share)))

    Rectangle {
        visible: core._total <= 0
        width: parent.width
        height: 3
        anchors.verticalCenter: parent.verticalCenter
        radius: 2
        color: Theme.faint
    }

    Row {
        visible: core._total > 0
        spacing: 1
        height: parent.height
        Behavior on width { enabled: Theme.animations; NumberAnimation { duration: Theme.resizeMs; easing.type: Easing.OutCubic } }
        Repeater {
            model: core._present
            Rectangle {
                required property int modelData
                readonly property real avail: core._length - Math.max(0, core._present.length - 1)
                width: Math.max(2, avail * (Number(core.bands[modelData]) || 0) / core._total)
                height: core.height
                radius: Theme.radiusHair
                color: Theme.kindHue(modelData)
                opacity: bandHover.hovered || !core.interactive ? 1 : 0.88
                HoverHandler {
                    id: bandHover
                    enabled: core.interactive
                    cursorShape: Qt.PointingHandCursor
                }
                TapHandler {
                    enabled: core.interactive
                    onTapped: core.bandClicked(parent.modelData)
                }
            }
        }
    }
}
