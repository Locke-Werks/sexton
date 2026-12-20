// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B
import QtQuick.Layouts
// A modal dialog inside the app's window. Kept in the window rather than as a
// window of its own so it can never open where the user cannot see it.
//
//   Dialog {
//       title: qsTr("delete 3 items?")
//       acceptText: qsTr("delete"); acceptKind: "danger"
//       Label { text: qsTr("they go to the recycle bin.") }
//       onAccepted: ...
//   }
B.Popup {
    id: dialog

    property string title
    property string acceptText: qsTr("OK")
    property string rejectText: qsTr("cancel")
    property string acceptKind: "primary"
    property bool acceptEnabled: true
    // Enter takes the reject button instead, for dialogs where the safe
    // answer must be the reflex one ("keep these display settings?").
    property bool rejectIsDefault: false
    // A third answer between the two ("don't save" in Save / Don't save /
    // Cancel); hidden while empty.
    property string alternateText
    property string alternateKind: "secondary"
    default property alias content: body.data

    signal accepted()
    signal rejected()
    signal alternated()

    function accept() { if (acceptEnabled) { accepted(); close() } }
    function reject() { rejected(); close() }
    function alternate() { alternated(); close() }

    parent: B.Overlay.overlay
    anchors.centerIn: parent
    modal: true
    focus: true
    closePolicy: B.Popup.CloseOnEscape
    padding: Metrics.unit * 2.5
    width: Math.min(parent ? parent.width - 64 : 480, Math.max(380, implicitContentWidth + 2 * padding))

    B.Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.45) }

    background: Rectangle {
        radius: Metrics.radius + 2
        color: Metrics.surfaceRaised
        border.color: Metrics.line
    }

    contentItem: ColumnLayout {
        spacing: Metrics.unit * 2
        Keys.onReturnPressed: dialog.rejectIsDefault ? dialog.reject() : dialog.accept()
        Keys.onEnterPressed: dialog.rejectIsDefault ? dialog.reject() : dialog.accept()
        Keys.onEscapePressed: dialog.reject()

        Label {
            text: dialog.title
            font.pixelSize: Metrics.fontLarge
            visible: text.length > 0
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            Layout.fillWidth: true
        }
        ColumnLayout {
            id: body
            spacing: Metrics.unit
            Layout.fillWidth: true
        }
        // Windows' order: the action first, then the alternative, then
        // Cancel ("save / don't save / cancel").
        RowLayout {
            spacing: Metrics.unit
            Layout.alignment: Qt.AlignRight
            Button {
                text: dialog.acceptText
                kind: dialog.rejectIsDefault && dialog.acceptKind === "primary" ? "secondary" : dialog.acceptKind
                enabled: dialog.acceptEnabled
                onClicked: dialog.accept()
            }
            Button {
                text: dialog.alternateText
                kind: dialog.alternateKind
                visible: dialog.alternateText.length > 0
                onClicked: dialog.alternate()
            }
            Button {
                text: dialog.rejectText
                kind: dialog.rejectIsDefault ? "primary" : "secondary"
                visible: dialog.rejectText.length > 0
                onClicked: dialog.reject()
            }
        }
    }
}
