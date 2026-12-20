// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic as B
import QtQuick.Layouts
import Sexton.Ui
import "FilesFormat.js" as FilesFormat

// Choosing files to open or a name to save under, for any native app, in
// place of IFileDialog. A modal popup inside the calling window, sized like
// a large kit Dialog, never a window of its own; nothing in it loads shell
// extensions into Sexton.
//
//   import Sexton.Files
//
//   FilePicker {
//       id: picker
//       mode: "save"
//       fileName: "notes.txt"
//       nameFilters: [{ name: qsTr("text files"), patterns: ["*.txt", "*.log"] },
//                     { name: qsTr("all files"), patterns: ["*"] }]
//       onPicked: paths => editor.saveTo(paths[0])
//   }
//   ... picker.open()
//
// Open mode returns existing files (several when `multiple`); save mode
// returns one path, asking before it names a file that exists. Typing a
// path, a folder name, a shell: name or %VAR% in the name field goes there.
//
// Folder mode returns one folder on disk: the selected one, the one named
// in the field, or, with nothing selected, the folder shown. Only folders
// are listed, and New folder asks for the name first.
//
//   FilePicker {
//       mode: "folder"
//       title: qsTr("choose the folder to share")
//       onPicked: paths => share.path = paths[0]
//   }
B.Popup {
    id: picker

    // "open", "save" or "folder".
    property string mode: "open"
    // Open mode: allow several files.
    property bool multiple: false
    property string title: mode === "save" ? qsTr("Save as") : mode === "folder" ? qsTr("Choose a folder") : qsTr("Open")
    property string acceptText: mode === "save" ? qsTr("Save") : mode === "folder" ? qsTr("Select folder") : qsTr("Open")
    // Where to start: any address text. Empty: the last folder this picker
    // showed, or Documents the first time.
    property string folder
    // The name field's text when the picker opens.
    property string fileName
    // [{ name, patterns }]; patterns are wildcards matched against file
    // names ("*.txt"). "*" is every file.
    property var nameFilters: [{ name: qsTr("all files"), patterns: ["*"] }]
    property int selectedFilter: 0
    // Save mode: added to a name typed without an extension. Empty: taken
    // from the chosen filter's first pattern when it is a plain "*.ext".
    property string defaultSuffix

    // The folder shown, when it is on disk.
    readonly property string currentFolder: nav.location.path
    readonly property var currentPatterns: nameFilters.length > 0
        ? nameFilters[Math.max(0, Math.min(typeBox.currentIndex, nameFilters.length - 1))].patterns : []

    // Full paths. Open: one or more existing files. Save: the one path.
    // Folder: the one folder.
    signal picked(var paths)
    signal cancelled()

    readonly property bool folderMode: mode === "folder"

    property string _error
    property bool _finished: false
    property bool _awaitingLoad: false
    property bool _awaitingNav: false
    property string _pendingSave
    // Folder mode: a typed path is gone to, then taken.
    property bool _pickAfterNav: false
    // A folder just made, to select once it is listed.
    property string _selectWhenListed

    parent: B.Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(parent ? parent.width - 48 : 860, 860)
    height: Math.min(parent ? parent.height - 48 : 600, 600)
    modal: true
    focus: true
    closePolicy: B.Popup.CloseOnEscape
    padding: Metrics.unit * 2

    B.Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.45) }

    background: Rectangle {
        radius: Metrics.radius + 2
        color: Metrics.surfaceRaised
        border.color: Metrics.line
    }

    onOpened: {
        _finished = false
        _error = ""
        _awaitingLoad = false
        _awaitingNav = false
        _pendingSave = ""
        _pickAfterNav = false
        _selectWhenListed = ""
        typeBox.currentIndex = Math.max(0, Math.min(selectedFilter, nameFilters.length - 1))
        nameField.text = fileName
        const start = folder.length > 0 ? folder : nav.location.valid ? nav.location.addressText : "shell:Personal"
        nav.navigate(start)
        nameField.forceActiveFocus()
        // A save selects the name without its extension, as Windows does.
        const dot = nameField.text.lastIndexOf(".")
        if (mode === "save" && dot > 0)
            nameField.select(0, dot)
        else
            nameField.selectAll()
    }
    onClosed: {
        if (!_finished)
            cancelled()
    }

    function finish(paths) {
        _finished = true
        close()
        picked(paths)
    }

    function reject() {
        close()
    }

    // The folder the listing has finished loading, by parsing name. A name is
    // only looked up in a listing of the folder shown: right after the
    // navigator arrives somewhere, the model may still hold the folder
    // before (it takes the new one a moment later) or be halfway through.
    property string _listedFor

    function listed() {
        return !folderModel.loading && nav.location.valid && _listedFor === nav.location.parsingName
    }

    function accept() {
        _error = ""
        if (!listed()) {
            // Decide once the whole folder is listed, so an existing file is
            // never missed for not having streamed in yet.
            _awaitingLoad = true
            return
        }
        const typed = nameField.text.trim()
        if (folderMode) {
            acceptFolder(typed)
            return
        }
        if (typed.length === 0) {
            acceptSelection()
            return
        }
        if (FilesFormat.isPath(typed)) {
            _awaitingNav = true
            if (mode === "save" && !typed.endsWith("\\") && !typed.endsWith("/")) {
                // A new file's full path: go to its folder, then save there.
                const folderPart = FilesFormat.parent(typed.replace(/\//g, "\\"))
                _pendingSave = FilesFormat.leaf(typed.replace(/\//g, "\\"))
                nav.navigate(folderPart.length > 0 ? folderPart : typed)
            } else {
                nav.navigate(typed)
            }
            return
        }
        if (mode === "open")
            acceptNames(FilesFormat.names(typed))
        else
            acceptSave(typed)
    }

    // Folder mode, in the order the field and the view are read: a typed
    // path (gone to, then taken), a typed name in this folder, the selected
    // folder, then the folder shown.
    function acceptFolder(typed) {
        if (typed.length > 0 && FilesFormat.isPath(typed)) {
            _awaitingNav = true
            _pickAfterNav = true
            nav.navigate(typed)
            return
        }
        if (typed.length > 0) {
            const found = folderModel.find(typed)
            if (!found.exists || !found.isFolder) {
                _error = qsTr("there is no folder named “%1” here.").arg(typed)
                return
            }
            takeFolder(found.parsingPath)
            return
        }
        const rows = table.selection
        if (rows.length === 1) {
            takeFolder(folderModel.get(rows[0]).parsingPath)
            return
        }
        takeFolder(currentFolder)
    }

    // Only a folder on a drive or a share: This PC and the like are not
    // places anything can be kept in.
    function takeFolder(path) {
        if (!FilesFormat.onDisk(path)) {
            _error = qsTr("choose a folder on a drive or a network share.")
            return
        }
        finish([path])
    }

    function makeFolder(name) {
        const op = FileOperations.newFolder(currentFolder, name)
        if (!op)
            return
        op.finished.connect(ok => {
            // The picker can close before the folder is made.
            if (!picker)
                return
            if (ok && op.results.length > 0) {
                picker._selectWhenListed = FilesFormat.leaf(op.results[0])
                picker.selectPending()
            } else if (op.errors.length > 0) {
                picker._error = op.errors[0].message
            }
        })
    }

    function selectPending() {
        if (_selectWhenListed.length === 0)
            return
        const row = folderModel.indexOfName(_selectWhenListed)
        if (row < 0)
            return
        _selectWhenListed = ""
        table.selectOnly(row)
        table.view.positionViewAtIndex(row, ListView.Contain)
    }

    function acceptSelection() {
        const rows = table.selection
        if (rows.length === 0)
            return
        const first = folderModel.get(rows[0])
        if (rows.length === 1 && first.isFolder) {
            nav.navigate(first.parsingPath)
            return
        }
        if (mode === "save") {
            nameField.text = first.name
            acceptSave(first.name)
            return
        }
        const paths = []
        for (let i = 0; i < rows.length; ++i) {
            const entry = folderModel.get(rows[i])
            if (!entry.isFolder)
                paths.push(entry.parsingPath)
        }
        if (paths.length > 0)
            finish(multiple ? paths : [paths[0]])
    }

    function acceptNames(list) {
        if (!multiple && list.length > 1) {
            _error = qsTr("choose one file.")
            return
        }
        const paths = []
        for (let i = 0; i < list.length; ++i) {
            const found = folderModel.find(list[i])
            if (!found.exists) {
                _error = qsTr("“%1” is not in this folder.").arg(list[i])
                return
            }
            if (found.isFolder) {
                if (list.length === 1) {
                    nameField.text = ""
                    nav.navigate(found.parsingPath)
                } else {
                    _error = qsTr("“%1” is a folder.").arg(list[i])
                }
                return
            }
            paths.push(found.parsingPath)
        }
        finish(paths)
    }

    function acceptSave(name) {
        if (currentFolder.length === 0) {
            _error = qsTr("choose a folder on a drive to save in.")
            return
        }
        let chosen = name
        const suffix = defaultSuffix.length > 0 ? defaultSuffix : FilesFormat.suffixOf(currentPatterns)
        if (suffix.length > 0 && chosen.lastIndexOf(".") <= 0)
            chosen += "." + suffix
        const why = FileOperations.validateName(chosen)
        if (why.length > 0) {
            _error = why
            return
        }
        const found = folderModel.find(chosen)
        if (found.exists && found.isFolder) {
            nameField.text = ""
            nav.navigate(found.parsingPath)
            return
        }
        const path = FilesFormat.join(currentFolder, chosen)
        if (found.exists) {
            overwrite.path = path
            overwrite.open()
            return
        }
        finish([path])
    }

    Navigator {
        id: nav
        onLocationChanged: {
            address.text = nav.addressText
            table.clearSelection()
            picker._error = ""
            if (!picker._awaitingNav)
                return
            picker._awaitingNav = false
            if (picker._pickAfterNav) {
                picker._pickAfterNav = false
                nameField.text = ""
                picker.takeFolder(nav.location.path)
                return
            }
            if (nav.pendingSelection.length > 0) {
                // The typed path named a file.
                nameField.text = nav.pendingSelection
                picker.accept()
            } else if (picker._pendingSave.length > 0) {
                nameField.text = picker._pendingSave
                picker._pendingSave = ""
                picker.accept()
            } else {
                nameField.text = ""
            }
        }
        // A shortcut to a file opens what it points at, as the Windows
        // dialogs do; one that points nowhere is refused.
        onLinkNotFolder: (path, target) => {
            if (target.length > 0)
                picker.finish([target])
            else
                picker._error = qsTr("“%1” doesn't point to a file.").arg(FilesFormat.leaf(path))
        }
        onNavigationFailed: (text, error) => {
            picker._awaitingNav = false
            picker._pickAfterNav = false
            picker._pendingSave = ""
            picker._error = error
        }
    }

    FolderModel {
        id: folderModel
        location: nav.location
        nameFilters: picker.folderMode ? [] : picker.currentPatterns
        foldersOnly: picker.folderMode
        onCountChanged: picker.selectPending()
        onLoaded: {
            picker._listedFor = folderModel.location.valid ? folderModel.location.parsingName : ""
            if (picker._awaitingLoad && picker.listed()) {
                picker._awaitingLoad = false
                picker.accept()
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: Metrics.unit * 1.5

        Label {
            text: picker.title
            font.pixelSize: Metrics.fontLarge
            Layout.fillWidth: true
        }

        RowLayout {
            spacing: Metrics.unit / 2
            Layout.fillWidth: true
            ToolButton {
                glyph: Metrics.glyph.back
                tip: qsTr("back")
                shortcutText: "alt+left"
                enabled: nav.canGoBack
                onClicked: nav.goBack()
            }
            ToolButton {
                glyph: Metrics.glyph.up
                tip: qsTr("up")
                shortcutText: "alt+up"
                enabled: nav.canGoUp
                onClicked: nav.goUp()
            }
            TextField {
                id: address
                Layout.fillWidth: true
                placeholderText: qsTr("folder")
                onAccepted: nav.navigate(text)
                Keys.onEscapePressed: event => {
                    text = nav.addressText
                    event.accepted = false
                }
            }
            ToolButton {
                glyph: Metrics.glyph.add
                text: qsTr("new folder")
                showText: true
                visible: picker.mode === "save" || picker.folderMode
                enabled: picker.currentFolder.length > 0
                onClicked: {
                    newFolderDialog.name = qsTr("new folder")
                    newFolderDialog.open()
                }
            }
        }

        RowLayout {
            spacing: 0
            Layout.fillWidth: true
            Layout.fillHeight: true

            PlacesPane {
                Layout.preferredWidth: 210
                Layout.fillHeight: true
                currentParsingName: nav.location.parsingName
                onActivated: location => nav.navigateTo(location)
            }
            Rectangle {
                Layout.preferredWidth: 1
                color: Metrics.line
                Layout.fillHeight: true
            }
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                FileTable {
                    id: table
                    objectName: "pickerTable"
                    anchors.fill: parent
                    model: folderModel
                    multiSelect: picker.mode === "open" && picker.multiple
                    onActivated: row => {
                        const entry = folderModel.get(row)
                        if (entry.isFolder)
                            nav.navigate(entry.parsingPath)
                        else if (entry.extension === ".lnk" && picker.mode === "open")
                            nav.followLink(entry.parsingPath)
                        else
                            picker.accept()
                    }
                    onSelectionChanged: {
                        // Folder mode names the selected folder; the others
                        // name files only, folders being places to go.
                        if (picker.folderMode) {
                            nameField.text = ""
                            return
                        }
                        const names = []
                        for (let i = 0; i < selection.length; ++i) {
                            const entry = folderModel.get(selection[i])
                            if (!entry.isFolder)
                                names.push(entry.name)
                        }
                        if (names.length > 0)
                            nameField.text = picker.mode === "save" ? names[0] : FilesFormat.quoted(names)
                    }
                    Keys.onPressed: event => {
                        if (event.key === Qt.Key_Backspace
                                || (event.key === Qt.Key_Up && (event.modifiers & Qt.AltModifier))) {
                            nav.goUp()
                            event.accepted = true
                        } else if (event.key === Qt.Key_Left && (event.modifiers & Qt.AltModifier)) {
                            nav.goBack()
                            event.accepted = true
                        }
                    }
                }
                EmptyState {
                    anchors.centerIn: parent
                    visible: folderModel.count === 0 && !folderModel.loading
                    glyph: Metrics.glyph.folder
                    title: folderModel.error.length > 0 ? qsTr("this folder can't be shown") : qsTr("this folder is empty")
                    text: folderModel.error
                }
            }
        }

        InlineMessage {
            kind: "error"
            text: picker._error
            visible: text.length > 0
            closable: false
            Layout.fillWidth: true
        }

        RowLayout {
            spacing: Metrics.unit
            Layout.fillWidth: true
            Label {
                text: picker.folderMode ? qsTr("folder:") : qsTr("file name:")
            }
            TextField {
                id: nameField
                objectName: "nameField"
                Layout.fillWidth: true
                placeholderText: picker.folderMode
                    ? (table.selection.length === 1 ? qsTr("The selected folder") : qsTr("This folder"))
                    : ""
                onAccepted: picker.accept()
                Keys.onEscapePressed: picker.reject()
            }
            ComboBox {
                id: typeBox
                visible: !picker.folderMode
                Layout.preferredWidth: 240
                model: picker.nameFilters.map(f => FilesFormat.filterLabel(f.name, f.patterns))
            }
        }

        RowLayout {
            spacing: Metrics.unit
            Layout.fillWidth: true
            Item {
                Layout.fillWidth: true
            }
            Button {
                text: qsTr("cancel")
                onClicked: picker.reject()
            }
            Button {
                text: picker.acceptText
                kind: "primary"
                enabled: picker.folderMode || nameField.text.trim().length > 0 || table.selection.length > 0
                onClicked: picker.accept()
            }
        }
    }

    // New folder asks for the name first, then selects what was made.
    Dialog {
        id: newFolderDialog
        property alias name: newFolderName.text
        title: qsTr("new folder")
        acceptText: qsTr("create")
        acceptEnabled: newFolderName.text.trim().length > 0 && newFolderName.error.length === 0
        TextField {
            id: newFolderName
            Layout.fillWidth: true
            Layout.preferredWidth: 360
            error: text.trim().length > 0 ? FileOperations.validateName(text.trim()) : ""
        }
        onOpened: {
            newFolderName.forceActiveFocus()
            newFolderName.selectAll()
        }
        onAccepted: picker.makeFolder(newFolderName.text.trim())
    }

    Dialog {
        id: overwrite
        property string path
        title: qsTr("replace “%1”?").arg(FilesFormat.leaf(path))
        acceptText: qsTr("replace")
        acceptKind: "danger"
        Label {
            text: qsTr("a file with this name already exists in this folder. replacing it overwrites what is there.")
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            Layout.fillWidth: true
            Layout.preferredWidth: 380
        }
        onAccepted: picker.finish([overwrite.path])
    }
}
