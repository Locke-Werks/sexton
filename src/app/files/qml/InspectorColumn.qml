// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import Sexton.Ui
import Sexton.Inspector

// The 300px inspector column: the selected file opened up ("inspect"), and
// what has happened to it ("history"). With no file selected, history shows
// the folder's timeline instead.
Item {
    id: root

    property var entry: null      // a FolderModel row: {path, isFolder, ...}
    property string folder        // the tab's folder on disk
    property bool active: false
    property string page: "inspect"

    readonly property string filePath: entry && !entry.isFolder && entry.path ? entry.path : ""
    readonly property string folderPath: entry && entry.isFolder && entry.path ? entry.path : folder

    function refresh() {
        if (!active)
            return
        if (filePath.length > 0) {
            Host.inspector.inspect(filePath)
            if (page === "history")
                Host.history.showFile(filePath)
        } else {
            Host.inspector.cancel()
            if (page === "history" && folderPath.length > 0)
                Host.history.showFolder(folderPath, 7)
        }
    }
    onFilePathChanged: refresh()
    onFolderPathChanged: refresh()
    onPageChanged: refresh()
    onActiveChanged: refresh()

    Row {
        id: tabs
        x: 12
        height: Metrics.toolbarHeight
        spacing: 16
        Repeater {
            model: ["inspect", "history"]
            delegate: Label {
                required property string modelData
                anchors.verticalCenter: parent.verticalCenter
                text: modelData
                dim: root.page !== modelData
                TapHandler { onTapped: root.page = parent.modelData }
                Rectangle {
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: -6
                    width: parent.width
                    height: 2
                    color: Theme.bone
                    visible: root.page === parent.modelData
                }
            }
        }
    }

    Item {
        anchors.top: tabs.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom

        Inspector {
            anchors.fill: parent
            visible: root.page === "inspect" && root.filePath.length > 0
            inspector: Host.inspector
        }
        EmptyState {
            anchors.fill: parent
            visible: root.page === "inspect" && root.filePath.length === 0
            title: qsTr("select a file to open it up")
        }
        Loader {
            anchors.fill: parent
            active: root.page === "history"
            source: "qrc:/qt/qml/Sexton/History/History.qml"
            onLoaded: item.model = Host.history
        }
    }
}
