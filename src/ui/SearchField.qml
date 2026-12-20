// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
// A text field with a search glyph and a clear button. Esc clears it; the
// query is reported after a short pause in typing so a model filters once per
// word rather than once per key.
TextField {
    id: field

    property int settleMs: 180
    signal search(string query)

    leftPadding: Metrics.unit + 22
    rightPadding: clear.visible ? 28 : Metrics.unit
    placeholderText: qsTr("search")

    onTextChanged: settle.restart()
    Keys.onEscapePressed: event => {
        if (text.length > 0) {
            text = ""
            event.accepted = true
        } else {
            event.accepted = false
        }
    }

    Timer {
        id: settle
        interval: field.settleMs
        onTriggered: field.search(field.text)
    }

    // The key hint, in micro mono, while the field is idle.
    property string hint: "ctrl+f"
    Text {
        visible: !field.activeFocus && field.text.length === 0 && field.hint.length > 0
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
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.verticalCenter: parent.verticalCenter
        onClicked: field.text = ""
    }
}
