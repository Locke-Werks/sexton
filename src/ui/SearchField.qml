// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
// A text field with a search glyph and a clear button. Esc clears it; the
// query is reported after a short pause in typing so a model filters once per
// word rather than once per key.
//
// With `modes` set (["name", "regex", "meaning"]) a small segmented switch
// sits at the right; `mode` is the active one and changing it re-runs the
// search at once. `error` (from TextField) is shown under the box.
TextField {
    id: field

    property int settleMs: 180
    property var modes: []
    property string mode: modes.length > 0 ? modes[0] : ""
    // Shown under the box in dim when there is no error ("partial: ...").
    property string note
    signal search(string query)

    leftPadding: Metrics.unit + 22
    rightPadding: (clear.visible ? 26 : Metrics.unit) + (switcher.visible ? switcher.width + 4 : 0)
    placeholderText: qsTr("search")

    onTextChanged: settle.restart()
    onModeChanged: if (text.length > 0) { settle.stop(); field.search(field.text) }
    Keys.onEscapePressed: event => {
        if (text.length > 0) {
            text = ""
            event.accepted = true
        } else {
            event.accepted = false
        }
    }

    // alt+r and alt+m toggle a mode; toggling the active one returns to the first.
    function toggleMode(m) {
        if (modes.indexOf(m) < 0)
            return
        mode = mode === m ? modes[0] : m
    }

    Timer {
        id: settle
        interval: field.settleMs
        onTriggered: field.search(field.text)
    }

    // The key hint, in micro mono, while the field is idle.
    property string hint: "ctrl+f"
    Text {
        visible: !field.activeFocus && field.text.length === 0 && field.hint.length > 0 && !switcher.visible
        text: field.hint
        color: Theme.dim
        font.family: Theme.mono
        font.pixelSize: Theme.sizeMicro
        anchors.right: parent.right
        anchors.rightMargin: Metrics.unit + 2
        anchors.verticalCenter: parent.verticalCenter
    }
    Glyph {
        glyph: Metrics.glyph.search
        size: 13
        color: Theme.dim
        anchors.left: parent.left
        anchors.leftMargin: Metrics.unit
        anchors.verticalCenter: parent.verticalCenter
    }

    ToolButton {
        id: clear
        glyph: Metrics.glyph.close
        tip: qsTr("clear")
        visible: field.text.length > 0
        implicitHeight: 22
        implicitWidth: 22
        anchors.right: switcher.visible ? switcher.left : parent.right
        anchors.rightMargin: 4
        anchors.verticalCenter: parent.verticalCenter
        onClicked: field.text = ""
    }

    Row {
        id: switcher
        objectName: "searchModes"
        visible: field.modes.length > 1
        spacing: 0
        anchors.right: parent.right
        anchors.rightMargin: 3
        anchors.verticalCenter: parent.verticalCenter
        Repeater {
            model: field.modes
            delegate: B.AbstractButton {
                id: seg
                required property string modelData
                readonly property bool active: field.mode === modelData
                objectName: "searchMode_" + modelData
                focusPolicy: Qt.NoFocus
                hoverEnabled: true
                implicitHeight: 22
                implicitWidth: label.implicitWidth + 10
                onClicked: field.mode = modelData
                B.ToolTip.visible: hovered
                B.ToolTip.delay: 600
                B.ToolTip.text: modelData === "regex" ? qsTr("regex  (alt+r)")
                              : modelData === "meaning" ? qsTr("by meaning  (alt+m)") : qsTr("by name")
                background: Rectangle {
                    radius: Metrics.radius - 2
                    color: seg.active ? Theme.boneWash : seg.hovered ? Theme.surface2 : "transparent"
                }
                contentItem: Text {
                    id: label
                    text: seg.modelData
                    color: seg.active ? Theme.bone : Theme.dim
                    font.family: Theme.font
                    font.pixelSize: Theme.sizeMicro
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
    }

    // Under the box. A popup, so the row below (column headers, the list)
    // cannot paint over it and the toolbar does not have to grow.
    B.Popup {
        id: message
        readonly property string shown: field.error.length > 0 ? field.error : field.note
        visible: shown.length > 0 && field.visible && field.enabled
        y: field.height + 2
        x: field.width - width
        width: Math.min(Math.max(field.width, messageText.implicitWidth + 2 * Metrics.unit), 520)
        padding: 4
        leftPadding: Metrics.unit
        rightPadding: Metrics.unit
        closePolicy: B.Popup.NoAutoClose
        focus: false
        background: Rectangle {
            radius: Metrics.radius
            color: Theme.surface
            border.width: 1
            border.color: field.error.length > 0 ? Theme.crimson : Theme.line
        }
        contentItem: Text {
            id: messageText
            objectName: "searchError"
            text: message.shown
            color: field.error.length > 0 ? Theme.crimsonText : Theme.dim
            font.family: Theme.font
            font.pixelSize: Theme.sizeMicro
            elide: Text.ElideRight
        }
    }
}
