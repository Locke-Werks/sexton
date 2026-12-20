// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// App name, tabs and window buttons in one 38px row, for a frameless window.
// Empty space drags the window (Windows snaps it as usual, since the move is
// the system's own) and a double-click maximises. Put the tabs in `tabs`.
Rectangle {
    id: bar

    property Window window: null
    property string appName: "sexton"
    default property alias tabs: tabSlot.data
    // Flash the headstone once: the index took in a batch of changes.
    function pulse() { if (Theme.animations) flash.restart() }

    implicitHeight: Theme.titleBarHeight
    color: Theme.surface

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton
        onPressed: if (bar.window) bar.window.startSystemMove()
        onDoubleClicked: {
            if (!bar.window) return
            bar.window.visibility = bar.window.visibility === Window.Maximized ? Window.Windowed : Window.Maximized
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        // The brand: as wide as the rail below it, so the tabs start where
        // the list does.
        Item {
            Layout.preferredWidth: Theme.railWidth
            Layout.fillHeight: true
            Row {
                anchors.left: parent.left
                anchors.leftMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                spacing: 10
                // The headstone in bone, solid: an interface mark, not a kind.
                Rectangle {
                    id: stone
                    width: 9
                    height: 12
                    anchors.verticalCenter: parent.verticalCenter
                    color: Theme.bone
                    topLeftRadius: 4.5
                    topRightRadius: 4.5
                    bottomLeftRadius: 1
                    bottomRightRadius: 1
                    SequentialAnimation on opacity {
                        id: flash
                        running: false
                        NumberAnimation { to: 0.25; duration: 90 }
                        NumberAnimation { to: 1; duration: 260; easing.type: Easing.OutCubic }
                    }
                }
                Text {
                    text: bar.appName
                    color: Theme.text
                    font.family: Theme.font
                    font.pixelSize: Theme.sizeNav
                    font.weight: Font.DemiBold
                    anchors.verticalCenter: parent.verticalCenter
                    renderType: Text.QtRendering
                }
            }
        }

        Item {
            id: tabSlot
            Layout.fillWidth: true
            Layout.fillHeight: true
        }

        WindowButton {
            role: "minimize"
            onClicked: if (bar.window) bar.window.showMinimized()
        }
        WindowButton {
            role: bar.window && bar.window.visibility === Window.Maximized ? "restore" : "maximize"
            onClicked: {
                if (!bar.window) return
                if (bar.window.visibility === Window.Maximized) bar.window.showNormal(); else bar.window.showMaximized()
            }
        }
        WindowButton {
            role: "close"
            onClicked: if (bar.window) bar.window.close()
        }
    }

    Rectangle {
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: Theme.line
    }
}
