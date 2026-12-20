// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Shapes

// Minimise, maximise/restore, close: 46px wide, a 10px line drawing in text.
// Close is not red on hover; nothing is lost by closing a file manager.
Item {
    id: btn

    property string role: "minimize"   // minimize | maximize | restore | close
    signal clicked()

    implicitWidth: 46
    implicitHeight: Theme.titleBarHeight

    Rectangle {
        anchors.fill: parent
        color: area.pressed ? Theme.line : Theme.surface2
        opacity: area.containsMouse ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: Theme.hoverMs; easing.type: Easing.OutCubic } }
    }

    Shape {
        width: 10
        height: 10
        anchors.centerIn: parent
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeColor: Theme.text
            strokeWidth: 1
            fillColor: "transparent"
            PathSvg {
                path: btn.role === "minimize" ? "M0 5 L10 5"
                    : btn.role === "close" ? "M0.5 0.5 L9.5 9.5 M9.5 0.5 L0.5 9.5"
                    : btn.role === "restore" ? "M2.5 0.5 L9.5 0.5 L9.5 7.5 M0.5 2.5 L7.5 2.5 L7.5 9.5 L0.5 9.5 Z"
                    : "M0.5 0.5 L9.5 0.5 L9.5 9.5 L0.5 9.5 Z"
            }
        }
    }

    MouseArea {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        onClicked: btn.clicked()
    }
}
