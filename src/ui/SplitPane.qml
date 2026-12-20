// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic as B

// SplitView with the kit's thin handle. Children set SplitView.preferredWidth
// and SplitView.minimumWidth as usual; the attached type comes from
// QtQuick.Controls, so a file importing it under an alias (as the kit does,
// `as B`) writes B.SplitView.preferredWidth.
B.SplitView {
    handle: Rectangle {
        implicitWidth: 5
        implicitHeight: 5
        color: B.SplitHandle.pressed || B.SplitHandle.hovered ? Metrics.selection : "transparent"
        Rectangle {
            anchors.centerIn: parent
            width: parent.width > parent.height ? parent.width : 1
            height: parent.width > parent.height ? 1 : parent.height
            color: Metrics.line
        }
    }
}
