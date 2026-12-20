// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
import QtQuick.Layouts
// A bar inside the page that says what happened and, when there is one, the
// action that fixes it ("access denied." [Change as administrator]).
// kind: "info", "warning", "error", "success".
Rectangle {
    id: bar

    property string kind: "info"
    property string text
    property string actionText
    // Metrics.glyph.shield for an action that asks for administrator rights.
    property string actionGlyph
    property bool actionEnabled: true
    // Shown on the action while it is disabled: why it cannot run yet.
    property string actionTip
    // A second, lesser action to the left of the first ("keep mine").
    property string secondaryText
    property bool closable: true
    // Set by the close button and cleared by a new message. The bar collapses
    // rather than touching `visible`, which callers bind to their own state.
    property bool dismissed: false
    onTextChanged: dismissed = false

    signal action()
    signal secondaryAction()
    signal closed()

    clip: true
    Layout.preferredHeight: dismissed ? 0 : implicitHeight
    height: dismissed ? 0 : implicitHeight
    opacity: dismissed ? 0 : 1

    readonly property color tint: kind === "error" ? Theme.crimsonText
                                : kind === "warning" ? Metrics.warning
                                : kind === "success" ? Metrics.success : Theme.bone

    implicitHeight: Math.max(Metrics.controlHeight + Metrics.unit, row.implicitHeight + Metrics.unit)
    radius: Metrics.radius
    color: Qt.rgba(tint.r, tint.g, tint.b, 0.12)
    border.width: 1
    border.color: Qt.rgba(tint.r, tint.g, tint.b, 0.5)

    RowLayout {
        id: row
        anchors.fill: parent
        anchors.leftMargin: Metrics.unit * 1.5
        anchors.rightMargin: Metrics.unit / 2
        spacing: Metrics.unit
        Glyph {
            glyph: bar.kind === "error" ? Metrics.glyph.error
                 : bar.kind === "warning" ? Metrics.glyph.warning : Metrics.glyph.info
            color: bar.tint
        }
        Label {
            text: bar.text
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            Layout.fillWidth: true
        }
        Button {
            visible: bar.secondaryText.length > 0
            text: bar.secondaryText
            onClicked: bar.secondaryAction()
        }
        Button {
            visible: bar.actionText.length > 0
            text: bar.actionText
            glyph: bar.actionGlyph
            enabled: bar.actionEnabled
            B.ToolTip.visible: hovered && bar.actionTip.length > 0
            B.ToolTip.delay: 400
            B.ToolTip.text: bar.actionTip
            onClicked: bar.action()
        }
        ToolButton {
            visible: bar.closable
            glyph: Metrics.glyph.close
            tip: qsTr("dismiss")
            onClicked: {
                bar.dismissed = true
                bar.closed()
            }
        }
    }
}
