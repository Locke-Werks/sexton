// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
// The root of every native app's Main.qml. Apps.open sets appArgs before the
// window is shown; a single-instance app that is already open is handed new
// args through reopen() instead.
Window {
    id: win

    property var appArgs: ({})
    // Override to take new args while open (Settings jumping to a page).
    function reopen(args) {}

    width: 960
    height: 640
    minimumWidth: 420
    minimumHeight: 300
    color: Theme.canvas
}
