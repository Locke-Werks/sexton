// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import Sexton.Ui
import Sexton.Ops
import Sexton.App
import "FilesFormat.js" as FilesFormat

// One tab of a Files window: its own navigator, listing, search and views.
// The window around it owns what tabs share (the toolbar, the places pane,
// operations and their questions, the preview pane) and reaches the current
// tab through its functions.
Item {
    id: tab

    // The Files window (Main.qml): operations, messages, the view setting.
    required property var host
    // Where the tab starts: an address, a Location, or neither for Home.
    property string initialPath
    property var initialLocation: null

    property bool searching: false
    // A name to rename in place as soon as it appears (a new folder).
    property string pendingRename
    // A name to select as soon as it appears (after a rename or a typed path).
    property string pendingSelect
    property string lastOpened

    readonly property alias nav: nav
    readonly property alias folder: folder
    readonly property alias search: search
    // Details or icons, per folder as FolderViews remembers it; the window's
    // setting is the default for a folder never seen.
    property bool iconView: host.iconView
    readonly property var model: searching ? search : folder
    readonly property var activeView: iconView && !searching && !inBin ? grid : table
    readonly property var selection: activeView.selection
    readonly property string here: nav.location.path
    readonly property string title: nav.title.length > 0 ? nav.title : qsTr("files")
    readonly property string iconSource: nav.location.valid ? nav.location.iconSource : ""
    // The one selected item, for the preview pane; null for none or several.
    readonly property var previewEntry: selection.length === 1 && model.count > selection[0] ? model.get(selection[0]) : null
    // The Recycle Bin: its own columns, menus and actions, and items are
    // acted on by ID list so the bin's records go with them.
    readonly property bool inBin: nav.location.kind === "recyclebin" && !searching
    // Inside a .zip, browsed through the shell's zip folder.
    readonly property bool inArchive: /\.zip(\\|$)/i.test(nav.location.parsingName) && !searching
    // Where new items, pastes and drops can go: a folder on disk. The zip
    // folder can be read through the shell but not written through it.
    readonly property bool writable: here.length > 0 && !/\.zip(\\|$)/i.test(nav.location.parsingName)

    // Middle-click on a folder, or "open in new tab".
    signal openInNewTab(string path)

    Component.onCompleted: {
        if (initialLocation)
            nav.navigateTo(initialLocation)
        else if (initialPath.length > 0)
            nav.navigate(initialPath)
        else
            nav.goHome()
    }

    function focusView() {
        activeView.forceActiveFocus()
    }

    // -----------------------------------------------------------------
    // The folder's own view, as it was last left
    // -----------------------------------------------------------------

    // Set while a stored view is being applied, so applying it is not taken
    // for the user changing it.
    property bool applyingView: false
    // The user changed this folder's view since it was shown: a store that
    // finishes loading late does not override that.
    property bool viewTouched: false

    function viewKey() {
        return nav.location.valid ? nav.location.parsingName : ""
    }

    function applyView() {
        const key = viewKey()
        if (key.length === 0)
            return
        const v = FolderViews.get(key)
        applyingView = true
        iconView = v.iconView !== undefined ? Boolean(v.iconView) : host.iconView
        folder.sortColumn = v.sortColumn !== undefined ? Number(v.sortColumn) : FolderModel.Name
        folder.sortOrder = v.sortOrder !== undefined ? Number(v.sortOrder) : Qt.AscendingOrder
        applyingView = false
    }

    // Details or icons for this folder, and the default for folders not
    // seen before.
    function setView(icons) {
        iconView = icons
        host.iconView = icons
        viewTouched = true
        const key = viewKey()
        if (key.length > 0)
            FolderViews.put(key, { iconView: icons })
    }

    Connections {
        target: folder
        function onSortChanged() {
            const key = tab.viewKey()
            if (tab.applyingView || key.length === 0)
                return
            tab.viewTouched = true
            FolderViews.put(key, { sortColumn: folder.sortColumn, sortOrder: folder.sortOrder })
        }
    }

    // The views keep their selection as rows. Whenever the listing's rows
    // move (items arrive or go, a rename from outside, a sort), the
    // selection is held by item and put back as the rows it now has, so an
    // item that has gone is no longer selected and the status bar's count
    // and size drop it.
    property var heldSelection: null

    function holdSelection() {
        if (heldSelection !== null)
            return
        heldSelection = {
            table: table.model === folder ? folder.keysOf(table.selection) : null,
            grid: folder.keysOf(grid.selection),
        }
    }

    function restoreSelection() {
        const held = heldSelection
        heldSelection = null
        if (held === null)
            return
        if (held.table !== null) {
            const rows = folder.rowsOf(held.table)
            if (rows.length !== table.selection.length || rows.some((r, i) => r !== table.selection[i]))
                table.selection = rows
        }
        const gridRows = folder.rowsOf(held.grid)
        if (gridRows.length !== grid.selection.length || gridRows.some((r, i) => r !== grid.selection[i]))
            grid.selection = gridRows
    }

    Connections {
        target: folder
        function onRowsAboutToBeInserted() { tab.holdSelection() }
        function onRowsInserted() { tab.restoreSelection() }
        function onRowsAboutToBeRemoved() { tab.holdSelection() }
        function onRowsRemoved() { tab.restoreSelection() }
        function onLayoutAboutToBeChanged() { tab.holdSelection() }
        function onLayoutChanged() { tab.restoreSelection() }
        function onModelReset() {
            tab.heldSelection = null
            table.clearSelection()
            grid.clearSelection()
        }
    }

    Connections {
        target: FolderViews
        function onReadyChanged() {
            if (!tab.viewTouched)
                tab.applyView()
        }
    }

    // A folder's first showing in this tab, for the window to size itself.
    signal locationShown(string parsingName)

    Navigator {
        id: nav
        onLocationChanged: {
            tab.viewTouched = false
            tab.applyView()
            if (nav.location.valid)
                tab.locationShown(nav.location.parsingName)
            tab.clearSearch()
            if (nav.pendingSelection.length > 0)
                tab.pendingSelect = nav.pendingSelection
            if (tab.visible)
                tab.activeView.forceActiveFocus()
        }
        onLinkNotFolder: (path, target) => {
            tab.lastOpened = path
            shell.open(path)
        }
        onNavigationFailed: (text, error) => {
            if (!tab.host.addressEditing)
                tab.host.showMessage(error, "error")
        }
    }

    FolderModel {
        id: folder
        location: nav.location
        onCountChanged: tab.applyPending()
        onLoaded: tab.applyPending()
    }

    FolderSearch {
        id: search
    }

    ShellActions {
        id: shell
        onMenuReady: (token, items) => tab.menuArrived(token, items)
        onMenuFailed: error => tab.menuArrived("", [])
        onOpenWithReady: (token, handlers) => tab.openWithArrived(token, handlers)
        onActionFailed: (action, error, noAssociation) => {
            if (action === "openWith" && tab.pendingMenu && tab.pendingMenu.handlers === null) {
                tab.openWithArrived("", [])
                return
            }
            if (noAssociation && action === "open" && tab.lastOpened.length > 0)
                shell.chooseApp(tab.lastOpened)
            else
                tab.host.showMessage(error, "error")
        }
        onActionDone: action => {
            if (action === "verb:pintohome" || action === "verb:unpinfromhome")
                tab.host.refreshPlaces()
        }
    }

    // Rows as FileOperations sources.
    function selectedItems() {
        return inBin ? folder.itemIds(selection) : selectedPaths()
    }

    // -----------------------------------------------------------------
    // Rows and paths
    // -----------------------------------------------------------------

    function entry(row) {
        return model.get(row)
    }

    function selectedPaths() {
        return model.parsingPaths(selection)
    }

    function currentAddress() {
        return nav.location.valid ? nav.location.addressText : ""
    }

    function selectRow(row) {
        if (row < 0)
            return
        activeView.selectOnly(row)
        activeView.view.positionViewAtIndex(row, iconView && !searching ? GridView.Contain : ListView.Contain)
    }

    // Whether a row opens as a folder here rather than through the shell.
    function opensHere(e) {
        return e && (e.isFolder || e.extension === ".zip")
    }

    function openRow(row) {
        const e = entry(row)
        if (!e || e.parsingPath === undefined)
            return
        // An item in the Recycle Bin cannot be opened where it is; Explorer
        // shows its properties.
        if (inBin) {
            shell.showProperties([e.parsingPath])
            return
        }
        // Archives: alt lists what is inside; a plain double-click extracts
        // to a folder beside it and opens that (the archive goes to the bin).
        if (!e.isFolder && e.path && Host.isArchive(e.path)) {
            if (Host.altHeld())
                host.showArchiveListing(e.path)
            else
                Host.openArchive(e.path)
            return
        }
        // Folders and zip archives open here, not in Explorer.
        if (opensHere(e)) {
            nav.navigate(e.parsingPath)
            return
        }
        // A shortcut to a folder opens here too; any other shortcut comes
        // back through linkNotFolder and opens as usual.
        if (e.extension === ".lnk") {
            nav.followLink(e.parsingPath)
            return
        }
        lastOpened = e.parsingPath
        shell.open(e.parsingPath)
    }

    function openSelection() {
        const rows = selection
        if (rows.length === 1) {
            openRow(rows[0])
            return
        }
        for (let i = 0; i < rows.length; ++i) {
            const e = entry(rows[i])
            if (!e.isFolder)
                shell.open(e.parsingPath)
        }
    }

    function applyPending() {
        if (pendingRename.length > 0) {
            const row = folder.indexOfName(pendingRename)
            if (row >= 0) {
                pendingRename = ""
                selectRow(row)
                startRename(row)
                return
            }
        }
        if (pendingSelect.length > 0 && !searching) {
            const row = folder.indexOfName(pendingSelect)
            if (row >= 0) {
                pendingSelect = ""
                selectRow(row)
            }
        }
    }

    // Another program asked (through IShellView::SelectItem) for an item to
    // be selected. It may name it before the listing has it; then it waits
    // in pendingSelect like a typed file path does.
    function shellSelect(name, parsingPath, deselectOthers, edit) {
        if (searching)
            clearSearch()
        // An item in another folder (the parent this window offered): go
        // there, and select it once it is listed.
        const itemFolder = FilesFormat.parent(parsingPath)
        const trim = p => String(p).length > 3 ? String(p).replace(/\\+$/, "").toLowerCase() : String(p).toLowerCase()
        if (itemFolder.length > 0 && here.length > 0 && trim(itemFolder) !== trim(here)) {
            pendingSelect = name
            nav.navigate(itemFolder)
            return
        }
        const row = folder.indexOfName(name)
        if (row < 0) {
            if (deselectOthers || pendingSelect.length === 0)
                pendingSelect = name
            return
        }
        if (deselectOthers || activeView.selection.length === 0) {
            selectRow(row)
        } else if (!activeView.isSelected(row)) {
            const rows = activeView.selection.concat([row])
            rows.sort((a, b) => a - b)
            activeView.selection = rows
            activeView.view.positionViewAtIndex(row, iconView ? GridView.Contain : ListView.Contain)
        }
        if (edit)
            startRename(row)
    }

    // -----------------------------------------------------------------
    // Operations that name this tab's folder
    // -----------------------------------------------------------------

    function paste(into) {
        if (!writable)
            return
        const target = into && into.length > 0 ? into : here
        const paths = FileClipboard.paths()
        if (target.length === 0 || paths.length === 0)
            return
        if (FileClipboard.isCut) {
            Host.move(paths, target)
            // A cut is used up by its paste, as in Explorer.
            FileClipboard.clear()
        } else {
            Host.copy(paths, target)
        }
    }

    function renameWhenDone(op) {
        if (op)
            op.finished.connect(ok => {
                if (ok && op.results.length > 0) {
                    tab.pendingRename = FilesFormat.leaf(op.results[0])
                    tab.applyPending()
                }
            })
    }

    function newFolder() {
        if (writable)
            renameWhenDone(host.track(FileOperations.newFolder(here)))
    }

    function newFile() {
        if (writable)
            renameWhenDone(host.track(FileOperations.newFile(here)))
    }

    // Recycle Bin: back to where they were deleted from.
    function restoreSelected() {
        const items = inBin ? folder.itemIds(selection) : []
        if (items.length > 0)
            host.track(FileOperations.restore(items))
    }

    function restoreAll() {
        const rows = []
        for (let i = 0; i < folder.count; ++i)
            rows.push(i)
        if (inBin && rows.length > 0)
            host.track(FileOperations.restore(folder.itemIds(rows)))
    }

    // A new zip beside the items, then renamed in place as a new folder is.
    function compress(paths) {
        if (paths.length > 0 && FilesFormat.parent(paths[0]).toLowerCase() === here.toLowerCase())
            renameWhenDone(host.track(FileOperations.compress(paths)))
        else if (paths.length > 0)
            host.track(FileOperations.compress(paths))
    }

    function refresh() {
        if (searching)
            search.start()
        else
            folder.refresh()
    }

    function showProperties() {
        properties(selection.length > 0 ? selectedPaths() : [here])
    }

    // Several items on disk get Files' own Properties; one item, and
    // anything virtual, the shell's sheet through the helper.
    function properties(paths) {
        if (paths.length > 1 && !inBin && paths.every(p => FilesFormat.onDisk(p)))
            host.showSelectionProperties(paths)
        else if (paths.length > 0)
            shell.showProperties(paths)
    }

    // -----------------------------------------------------------------
    // Search
    // -----------------------------------------------------------------

    function runSearch(query, mode) {
        if (query.trim().length === 0 || here.length === 0) {
            clearSearch()
            return
        }
        search.root = here
        search.mode = mode || "name"
        search.query = query
        searching = true
        search.start()
    }

    function clearSearch() {
        if (!searching)
            return
        search.cancel()
        searching = false
        host.searchCleared(tab)
    }

    // -----------------------------------------------------------------
    // Rename in place
    // -----------------------------------------------------------------

    function startRename(row) {
        if (searching || inBin)
            return
        if (row === undefined || row < 0)
            row = selection.length > 0 ? selection[0] : -1
        if (row < 0)
            return
        const view = activeView.view
        view.positionViewAtIndex(row, iconView ? GridView.Contain : ListView.Contain)
        view.forceLayout()
        const item = view.itemAtIndex(row)
        if (!item)
            return
        const e = entry(row)
        renameField.path = e.parsingPath
        renameField.original = e.name
        if (iconView) {
            const p = item.mapToItem(content, 4, item.height - 44)
            renameField.x = p.x
            renameField.y = p.y
            renameField.width = item.width - 8
        } else {
            const p = item.mapToItem(content, 28, 0)
            renameField.x = p.x
            renameField.y = p.y
            renameField.width = Math.max(160, table.columns[0].width - 32)
        }
        renameField.text = e.name
        renameField.visible = true
        renameField.forceActiveFocus()
        const dot = e.name.lastIndexOf(".")
        if (!e.isFolder && dot > 0)
            renameField.select(0, dot)
        else
            renameField.selectAll()
    }

    function commitRename() {
        if (!renameField.visible)
            return
        renameField.visible = false
        const name = renameField.text.trim()
        activeView.forceActiveFocus()
        if (name.length === 0 || name === renameField.original)
            return
        const why = FileOperations.validateName(name)
        if (why.length > 0) {
            host.showMessage(why, "error")
            return
        }
        pendingSelect = name
        host.track(FileOperations.rename(renameField.path, name))
    }

    function cancelRename() {
        renameField.visible = false
        activeView.forceActiveFocus()
    }

    // -----------------------------------------------------------------
    // Context menus
    // -----------------------------------------------------------------

    property var menuPaths: []
    // In the Recycle Bin, the same rows by ID list (FolderModel.itemIds).
    property var menuItems: []
    property bool menuBackground: false
    property bool menuOnFolder: false
    // The one file the menu is for, when there is one: it gets an Open
    // with submenu.
    property string menuFile
    property point menuAt
    property point menuGlobal
    // The shell's menu and the Open with handlers arrive separately; the
    // menu is shown once both are in, or the handlers have taken too long.
    // {token, items, handlersToken, handlers}; items or handlers null while
    // they are still coming.
    property var pendingMenu: null

    // Shift held (a Shift+right-click, Shift+Menu key) asks for the extended
    // verbs as well, as in Explorer.
    function contextMenu(row, globalPos, modifiers) {
        const extended = ((modifiers ?? 0) & Qt.ShiftModifier) !== 0
        menuGlobal = globalPos
        menuAt = tab.mapFromGlobal(globalPos.x, globalPos.y)
        menuFile = ""
        pendingMenu = null
        openWithPending = false
        openWithSub = null
        if (row < 0) {
            menuBackground = true
            menuOnFolder = false
            menuPaths = []
            menuItems = []
            if (here.length > 0 && !searching && !inBin) {
                pendingMenu = { token: "", items: null, handlersToken: "", handlers: [] }
                shell.requestBackgroundMenu(here, extended)
            } else {
                showMenu("", [])
            }
            return
        }
        if (!activeView.isSelected(row))
            activeView.selectOnly(row)
        menuBackground = false
        menuPaths = selectedPaths()
        menuItems = selectedItems()
        // The bin's items get Files' own menu: its shell menu offers nothing
        // Files does not do itself without a Windows dialog.
        if (inBin) {
            menuOnFolder = false
            showMenu("", [])
            return
        }
        // One shell menu covers items of one folder; a search's selection
        // can span several, so it then covers the item clicked.
        if (searching) {
            const parents = menuPaths.map(p => FilesFormat.parent(p).toLowerCase())
            if (parents.some(p => p !== parents[0]))
                menuPaths = model.parsingPaths([row])
        }
        const e = entry(row)
        menuOnFolder = menuPaths.length === 1 && e.isFolder === true
        if (menuPaths.length === 1 && e.isFolder !== true && e.isFileSystem !== false)
            menuFile = menuPaths[0]
        pendingMenu = { token: "", items: null, handlersToken: "", handlers: menuFile.length > 0 ? null : [] }
        shell.requestMenu(menuPaths, extended)
        if (menuFile.length > 0) {
            shell.requestOpenWith(menuFile)
            openWithWait.restart()
        }
    }

    function menuArrived(token, items) {
        if (!pendingMenu || pendingMenu.items !== null)
            return
        pendingMenu.token = token
        pendingMenu.items = items
        showWhenReady()
    }

    function openWithArrived(token, handlers) {
        if (!pendingMenu || pendingMenu.handlers !== null)
            return
        openWithWait.stop()
        pendingMenu.handlersToken = token
        pendingMenu.handlers = handlers
        showWhenReady()
    }

    // The menu opens as soon as the shell's items are in. Finding Open with
    // handlers can take over a second, so its submenu fills in afterwards.
    function showWhenReady() {
        const p = pendingMenu
        if (!p || p.items === null)
            return
        if (p.handlers === null) {
            openWithPending = true
            showMenu(p.token, p.items, "", [])
            return
        }
        pendingMenu = null
        if (openWithSub) {
            fillOpenWith(openWithSub, p.handlersToken, p.handlers)
            openWithSub = null
            return
        }
        if (openWithPending)
            return
        showMenu(p.token, p.items, p.handlersToken, p.handlers)
    }

    property bool openWithPending: false
    property var openWithSub: null

    function fillOpenWith(sub, handlersToken, handlers) {
        const path = menuFile
        for (let i = handlers.length - 1; i >= 0; --i) {
            const h = handlers[i]
            const item = itemComponent.createObject(sub.contentItem, { text: h.name, iconSource: h.iconSource }) as MenuItem
            const index = h.index
            item.triggered.connect(() => shell.openWith(handlersToken, index, [path]))
            sub.insertItem(0, item)
        }
        if (handlers.length > 0)
            sub.insertItem(handlers.length, separatorComponent.createObject(sub.contentItem))
    }

    Timer {
        id: openWithWait
        interval: 1500
        onTriggered: tab.openWithArrived("", [])
    }

    // Files' own entries: views and sorting on empty space, and a plain
    // set for items while the helper is not answering.
    function ownEntries() {
        const sortEntry = (column, text) => ({
            text: text, checkable: true, checked: folder.sortColumn === column,
            action: () => { folder.sortColumn = column }
        })
        if (inBin && menuBackground) {
            return [
                { text: qsTr("empty recycle bin"), enabled: tab.host.binCount !== 0, action: () => tab.host.askEmptyBin() },
                { text: qsTr("restore all items"), enabled: folder.count > 0, action: () => tab.restoreAll() },
                { separator: true },
                { text: qsTr("sort by"), children: [
                    sortEntry(FolderModel.Name, qsTr("name")),
                    sortEntry(FolderModel.OriginalLocation, qsTr("original location")),
                    sortEntry(FolderModel.DateDeleted, qsTr("date deleted")),
                    sortEntry(FolderModel.Size, qsTr("size")),
                    sortEntry(FolderModel.Type, qsTr("type")),
                ] },
                { text: qsTr("refresh"), shortcutText: "F5", action: () => tab.refresh() },
            ]
        }
        if (inBin) {
            return [
                { text: qsTr("restore"), action: () => tab.restoreSelected() },
                { text: qsTr("delete permanently"), shortcutText: "del", action: () => tab.host.confirmDelete(tab.menuItems) },
                { separator: true },
                { text: qsTr("properties"), shortcutText: "alt+enter", action: () => shell.showProperties(tab.menuPaths) },
            ]
        }
        if (menuBackground) {
            return [
                { text: qsTr("view"), children: [
                    { text: qsTr("details"), checkable: true, checked: !tab.iconView, action: () => tab.setView(false) },
                    { text: qsTr("icons"), checkable: true, checked: tab.iconView, action: () => tab.setView(true) },
                    { separator: true },
                    { text: qsTr("preview pane"), shortcutText: "alt+p", checkable: true, checked: tab.host.showPreview,
                      action: () => { tab.host.showPreview = !tab.host.showPreview } },
                ] },
                { text: qsTr("sort by"), children: [
                    sortEntry(FolderModel.Name, qsTr("name")),
                    sortEntry(FolderModel.DateModified, qsTr("date modified")),
                    sortEntry(FolderModel.Type, qsTr("type")),
                    sortEntry(FolderModel.Size, qsTr("size")),
                    { separator: true },
                    { text: qsTr("ascending"), checkable: true, checked: folder.sortOrder === Qt.AscendingOrder,
                      action: () => { folder.sortOrder = Qt.AscendingOrder } },
                    { text: qsTr("descending"), checkable: true, checked: folder.sortOrder === Qt.DescendingOrder,
                      action: () => { folder.sortOrder = Qt.DescendingOrder } },
                    { separator: true },
                    { text: qsTr("folders first"), checkable: true, checked: folder.foldersFirst,
                      action: () => { folder.foldersFirst = !folder.foldersFirst } },
                ] },
                { text: qsTr("show hidden items"), checkable: true, checked: folder.showHidden,
                  action: () => { folder.showHidden = !folder.showHidden } },
                { text: qsTr("show file name extensions"), checkable: true, checked: folder.showExtensions,
                  action: () => { folder.showExtensions = !folder.showExtensions } },
                { text: qsTr("refresh"), shortcutText: "F5", action: () => tab.refresh() },
                { separator: true },
                { text: Operations.canUndo ? Operations.undoText : FileOperations.canUndo ? FileOperations.undoText : qsTr("undo"),
                  shortcutText: "ctrl+z", enabled: Operations.canUndo || FileOperations.canUndo, action: () => tab.host.undo() },
                { text: qsTr("paste"), shortcutText: "ctrl+v", enabled: FileClipboard.hasFiles && tab.here.length > 0,
                  action: () => tab.paste(tab.here) },
                { text: qsTr("new folder"), shortcutText: "ctrl+shift+n", enabled: tab.here.length > 0,
                  action: () => tab.newFolder() },
                { separator: true },
                { text: qsTr("collections"), children: [
                    { text: qsTr("shelf"), action: () => tab.host.openCollection("shelf") },
                    { text: qsTr("find duplicates here"), enabled: tab.here.length > 0, action: () => tab.host.openCollection("duplicates") },
                    { text: qsTr("compare and sync"), action: () => tab.host.openCollection("compare") },
                    { text: qsTr("custom actions"), action: () => tab.host.openCollection("actions") },
                ] },
                { text: qsTr("show running work"), checkable: true, checked: tab.host.showQueue,
                  action: () => { tab.host.showQueue = !tab.host.showQueue } },
            ]
        }
        return [
            { text: qsTr("open"), action: () => tab.openSelection() },
            { openWith: true },
            { separator: true },
            { text: qsTr("cut"), shortcutText: "ctrl+x", action: () => FileClipboard.cut(tab.menuPaths) },
            { text: qsTr("copy"), shortcutText: "ctrl+c", action: () => FileClipboard.copy(tab.menuPaths) },
            { separator: true },
            { text: qsTr("delete"), shortcutText: "del", action: () => tab.host.recycle(tab.menuPaths) },
            { text: qsTr("rename"), shortcutText: "F2", action: () => tab.startRename() },
        ]
    }

    // Entries Files adds above the shell's for items: what it does itself
    // and the shell's menu does not offer the same way.
    function extraEntries() {
        const out = []
        const paths = menuPaths
        // A folder opens in a new tab from here.
        if (menuOnFolder)
            out.push({ text: qsTr("open in new tab"), action: () => tab.openInNewTab(paths[0]) })
        // Archive actions from the archive engine: extract for archives,
        // compress for anything else on disk. The shell's own "compress to"
        // and "send to" run their own progress windows.
        if (!inArchive && paths.length > 0 && paths.every(p => FilesFormat.onDisk(p))) {
            const archive = Host.archiveMenu(paths)
            for (let i = 0; i < archive.length; ++i) {
                const a = archive[i].action
                out.push({ text: archive[i].label, action: () => Host.archiveAction(a, paths) })
            }
        }
        const custom = tab.host.customActionEntries(paths)
        if (custom.length > 0)
            out.push({ text: qsTr("actions"), children: custom })
        return out
    }

    // The Open with submenu, from the helper's handler list: each handler
    // with its icon, then Windows' own chooser.
    function addOpenWith(menu, handlersToken, handlers) {
        const path = menuFile
        const sub = menuComponent.createObject(menu, { title: qsTr("open with") })
        for (let i = 0; i < handlers.length; ++i) {
            const h = handlers[i]
            const item = itemComponent.createObject(sub.contentItem, { text: h.name, iconSource: h.iconSource }) as MenuItem
            const index = h.index
            item.triggered.connect(() => shell.openWith(handlersToken, index, [path]))
            sub.addItem(item)
        }
        if (handlers.length > 0)
            sub.addItem(separatorComponent.createObject(sub.contentItem))
        const choose = itemComponent.createObject(sub.contentItem, { text: qsTr("choose another app") }) as MenuItem
        choose.triggered.connect(() => shell.chooseApp(path))
        sub.addItem(choose)
        menu.addMenu(sub)
        if (openWithPending)
            openWithSub = sub
    }

    function showMenu(token, items, handlersToken, handlers) {
        const menu = menuComponent.createObject(tab)
        const openWith = menuFile.length > 0 ? (handlers ?? []) : null
        menuHandlers = null
        if (menuBackground) {
            addEntries(menu, ownEntries())
            if (items.length > 0) {
                menu.addItem(separatorComponent.createObject(menu.contentItem))
                addShellEntries(menu, token, items, null, "")
            }
        } else {
            const extra = inBin ? [] : extraEntries()
            addEntries(menu, extra)
            if (extra.length > 0)
                menu.addItem(separatorComponent.createObject(menu.contentItem))
            if (items.length > 0) {
                addShellEntries(menu, token, items, openWith, handlersToken ?? "")
            } else {
                menuHandlers = { token: handlersToken ?? "", list: openWith }
                addEntries(menu, ownEntries())
            }
        }
        menu.closed.connect(() => Qt.callLater(() => menu.destroy()))
        menu.popup(menuAt.x, menuAt.y)
    }

    // The handler list for an { openWith: true } entry among Files' own:
    // {token, list}, list null where the menu is not for one file.
    property var menuHandlers: null

    function addEntries(menu, entries) {
        for (let i = 0; i < entries.length; ++i) {
            const e = entries[i]
            if (e.openWith) {
                if (menuHandlers && menuHandlers.list !== null)
                    addOpenWith(menu, menuHandlers.token, menuHandlers.list)
                continue
            }
            if (e.separator) {
                menu.addItem(separatorComponent.createObject(menu.contentItem))
            } else if (e.children) {
                const sub = menuComponent.createObject(menu, { title: e.text })
                addEntries(sub, e.children)
                menu.addMenu(sub)
            } else {
                const item = itemComponent.createObject(menu.contentItem, {
                    text: e.text,
                    shortcutText: e.shortcutText ?? "",
                    checkable: e.checkable ?? false,
                    checked: e.checked ?? false,
                    enabled: e.enabled ?? true,
                }) as MenuItem
                item.triggered.connect(e.action)
                menu.addItem(item)
            }
        }
    }

    // `openWith`, at the top level of a single file's menu, is the handler
    // list: the shell's own Open with entry is replaced by Files' submenu,
    // which goes after the default entry when the shell has none.
    function addShellEntries(menu, token, items, openWith, handlersToken) {
        let placed = openWith === null
        // The shell's entry is a plain "openas" verb, or a submenu whose last
        // entry ("choose another app") is.
        const isOpenWith = e => {
            const v = String(e.verb).toLowerCase()
            return v === "openas" || v === "openwith" || (e.children ?? []).some(isOpenWith)
        }
        if (!placed && !items.some(isOpenWith) && !items.some(e => e.isDefault)) {
            addOpenWith(menu, handlersToken, openWith)
            placed = true
        }
        for (let i = 0; i < items.length; ++i) {
            const e = items[i]
            if (!placed && isOpenWith(e)) {
                addOpenWith(menu, handlersToken, openWith)
                placed = true
                continue
            }
            if (e.separator) {
                menu.addItem(separatorComponent.createObject(menu.contentItem))
            } else if (e.children.length > 0) {
                const sub = menuComponent.createObject(menu, { title: FilesFormat.menuText(e.text) })
                addShellEntries(sub, token, e.children, null, "")
                menu.addMenu(sub)
            } else {
                const item = itemComponent.createObject(menu.contentItem, {
                    text: FilesFormat.menuText(e.text),
                    enabled: !e.disabled,
                    checkable: e.checked,
                    checked: e.checked,
                    iconSource: e.iconSource,
                    isDefault: e.isDefault,
                }) as MenuItem
                const verb = e.verb
                const id = e.id
                item.triggered.connect(() => tab.runVerb(verb, token, id))
                menu.addItem(item)
                if (!placed && e.isDefault && !items.some(isOpenWith)) {
                    addOpenWith(menu, handlersToken, openWith)
                    placed = true
                }
            }
        }
    }

    // What Files does itself rather than letting the shell: anything that
    // would raise a Windows dialog (delete, rename), would open Explorer
    // (open, explore on a folder), or has a Files implementation.
    function runVerb(verb, token, id) {
        const v = String(verb).toLowerCase()
        const paths = menuPaths
        switch (v) {
        case "delete":
            host.recycle(paths)
            return
        case "rename":
            startRename()
            return
        case "cut":
            FileClipboard.cut(paths)
            return
        case "copy":
            FileClipboard.copy(paths)
            return
        case "paste":
            paste(menuOnFolder ? paths[0] : here)
            return
        case "properties":
            properties(menuBackground ? [here] : paths)
            return
        case "newfolder":
            newFolder()
            return
        case "open":
        case "explore":
            if (menuOnFolder) {
                nav.navigate(paths[0])
                return
            }
            break
        case "opennewwindow":
            if (menuOnFolder) {
                Apps.open("files", { path: paths[0] })
                return
            }
            break
        // By name through the helper, so Files hears when it is done and
        // the places pane reads the pinned list again.
        case "pintohome":
        case "unpinfromhome":
            shell.invokeVerb(paths, v)
            return
        // The zip folder's own extract runs a wizard; Files asks where itself.
        case "extract":
        case "extractall":
            if (paths.length === 1 && FilesFormat.extension(paths[0]) === ".zip") {
                host.askExtract(paths[0])
                return
            }
            break
        }
        shell.invokeMenuItem(token, id, Qt.point(menuGlobal.x, menuGlobal.y))
    }

    Component { id: menuComponent; Menu {} }
    Component { id: itemComponent; MenuItem {} }
    Component { id: separatorComponent; MenuSeparator {} }

    // -----------------------------------------------------------------
    // Drag and drop, middle-click
    // -----------------------------------------------------------------

    // The row under a point of the content area, or -1.
    function rowAt(x, y) {
        const view = activeView.view
        const p = content.mapToItem(view, x, y)
        if (p.x < 0 || p.y < 0 || p.x >= view.width || p.y >= view.height)
            return -1
        return view.indexAt(p.x + view.contentX, p.y + view.contentY)
    }

    // Rows dragged out of a view, to anywhere: another Files window, this
    // one, or another program. Not out of the bin, where they would arrive
    // as $R files, nor out of an archive, whose items have no path.
    function dragRows(rows) {
        if (inBin || inArchive)
            return
        const paths = model.parsingPaths(rows).filter(p => FilesFormat.onDisk(p))
        if (paths.length > 0)
            DragSource.start(host, paths)
    }

    // What a drop at (x, y), in the tab's coordinates, would land in:
    // {folder, kind} as DropSite.setTarget takes them. The folder row under
    // the pointer is outlined; elsewhere it is the folder shown.
    function dropTargetAt(x, y) {
        const p = content.mapFromItem(tab, x, y)
        activeView.dropRow = -1
        if (!content.contains(p))
            return { folder: "", kind: "" }
        if (inBin)
            return { folder: "", kind: "recycle" }
        // A folder row, or a zip file's, which takes drops as a folder does
        // (through the helper, as everything inside an archive does).
        const row = rowAt(p.x, p.y)
        const e = row >= 0 ? entry(row) : null
        if (e && (e.isFolder || e.extension === ".zip")) {
            activeView.dropRow = row
            const path = e.parsingPath
            return FilesFormat.onDisk(path) && !/\.zip(\\|$)/i.test(path)
                ? { folder: path, kind: "folder" } : { folder: path, kind: "virtual" }
        }
        if (writable)
            return { folder: here, kind: "folder" }
        return nav.location.valid ? { folder: nav.location.parsingName, kind: "virtual" } : { folder: "", kind: "" }
    }

    function clearDropHighlight() {
        table.dropRow = -1
        grid.dropRow = -1
    }

    // The folder row under a point of the content area, or -1.
    function folderRowAt(x, y) {
        const row = rowAt(x, y)
        return row >= 0 && entry(row).isFolder ? row : -1
    }

    // -----------------------------------------------------------------
    // Type-to-find: letters typed into a view jump to the next name that
    // starts with them; a pause starts a new word.
    // -----------------------------------------------------------------

    property string typed
    Timer {
        id: typedReset
        interval: 900
        onTriggered: tab.typed = ""
    }

    function typeToFind(event) {
        if (searching || (event.modifiers & (Qt.ControlModifier | Qt.AltModifier)))
            return false
        // Backspace edits the pending find text; the window only navigates
        // back once there is none (see Main.qml), so a typo never leaves the folder.
        if (event.key === Qt.Key_Backspace) {
            if (typed.length === 0)
                return false
            typed = typed.slice(0, -1)
            typedReset.restart()
            return true
        }
        if (event.text.length === 0)
            return false
        const c = event.text
        if (c.charCodeAt(0) < 32 || c === " " && typed.length === 0)
            return false
        typed += c
        typedReset.restart()
        const current = activeView.currentRow
        const row = folder.findPrefix(typed, typed.length === 1 ? current : current - 1)
        if (row >= 0)
            selectRow(row)
        return true
    }

    // -----------------------------------------------------------------
    // Views
    // -----------------------------------------------------------------

    // What the Recycle Bin and an open archive offer as a whole, above their
    // items, as Explorer's command bar does there.
    Rectangle {
        id: actionStrip
        visible: tab.inBin || tab.inArchive
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: visible ? Metrics.controlHeight + Metrics.unit * 1.5 : 0
        color: Metrics.surface

        Row {
            anchors.left: parent.left
            anchors.leftMargin: Metrics.unit
            anchors.verticalCenter: parent.verticalCenter
            spacing: Metrics.unit

            Button {
                visible: tab.inBin
                text: qsTr("empty recycle bin")
                kind: "danger"
                enabled: tab.host.binCount !== 0
                onClicked: tab.host.askEmptyBin()
            }
            Button {
                visible: tab.inBin
                text: tab.selection.length > 0 ? qsTr("restore the selected items") : qsTr("restore all items")
                enabled: tab.folder.count > 0
                onClicked: tab.selection.length > 0 ? tab.restoreSelected() : tab.restoreAll()
            }
            Button {
                visible: tab.inArchive
                text: qsTr("extract all…")
                kind: "primary"
                onClicked: tab.host.askExtract(tab.nav.location.parsingName)
            }
        }
        Rectangle {
            anchors.bottom: parent.bottom
            width: parent.width
            height: 1
            color: Metrics.line
        }
    }

    Item {
        id: content
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.top: actionStrip.bottom
        clip: true

        Keys.onPressed: event => {
            if (tab.typeToFind(event))
                event.accepted = true
        }

        FileTable {
            id: table
            anchors.fill: parent
            visible: !tab.iconView || tab.searching || tab.inBin
            focus: visible
            model: tab.model
            sortable: !tab.searching
            showFolder: tab.searching
            recycleBin: tab.inBin
            onActivated: row => tab.openRow(row)
            onContextMenuRequested: (row, pos, modifiers) => tab.contextMenu(row, pos, modifiers)
            onDragRequested: (rows, pos) => tab.dragRows(rows)
        }

        IconGrid {
            id: grid
            anchors.fill: parent
            visible: tab.iconView && !tab.searching && !tab.inBin
            focus: visible
            model: folder
            onActivated: row => tab.openRow(row)
            onContextMenuRequested: (row, pos, modifiers) => tab.contextMenu(row, pos, modifiers)
            onDragRequested: rows => tab.dragRows(rows)
        }

        // The views take left and right buttons only, so a middle press
        // falls through to here: a folder under it opens in a new tab.
        TapHandler {
            acceptedButtons: Qt.MiddleButton
            onTapped: point => {
                const row = tab.rowAt(point.position.x, point.position.y)
                const e = row >= 0 ? tab.entry(row) : null
                if (tab.opensHere(e))
                    tab.openInNewTab(e.parsingPath)
            }
        }

        EmptyState {
            anchors.centerIn: parent
            visible: tab.model.count === 0 && !(tab.searching ? search.running : folder.loading)
            glyph: tab.searching ? Metrics.glyph.search : Metrics.glyph.folder
            title: tab.searching ? qsTr("no results")
                 : folder.error.length > 0 ? qsTr("this folder can't be shown")
                 : tab.inBin ? qsTr("the recycle bin is empty")
                 : qsTr("this folder is empty")
            text: !tab.searching ? folder.error
                : search.error.length > 0 ? search.error
                : search.mode === "regex" ? qsTr("nothing in %1 has a name matching “%2”.").arg(nav.title).arg(search.query)
                : search.mode === "meaning" ? qsTr("nothing in %1 has a name near “%2”.").arg(nav.title).arg(search.query)
                : qsTr("nothing in %1 has a name containing “%2”.").arg(nav.title).arg(search.query)
        }

        // Files dropped from here, another Files window, Explorer or
        // any app: onto a folder row, or into the folder shown.
        TextField {
            id: renameField
            property string path
            property string original
            visible: false
            z: 10
            height: Metrics.rowHeight
            onAccepted: tab.commitRename()
            Keys.onEscapePressed: tab.cancelRename()
            onActiveFocusChanged: {
                if (!activeFocus && visible)
                    tab.commitRename()
            }
        }
    }
}
