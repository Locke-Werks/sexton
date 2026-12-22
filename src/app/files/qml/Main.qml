// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic as B
import QtQuick.Layouts
import QtCore
import Sexton.Ui
import Sexton.App
import Sexton.Ops
import Sexton.Inspector
import Sexton.Collections
import "FilesFormat.js" as FilesFormat

// Sexton: one window per Apps.open("files", { path }), holding one
// or more folder tabs (FolderTab.qml).
//
// Everything that touches the disk or the shell runs in the C++ backend on
// pool threads; this file only arranges it. Other vendors' shell code (the
// context menu, Open with, Properties, icons, thumbnails) runs in
// sexton-shellhost.exe.
AppWindow {
    id: win

    title: tab && tab.title.length > 0 ? qsTr("%1 · sexton").arg(tab.title) : "sexton"
    width: 1280
    height: 760

    property bool iconView: false
    property bool showPreview: false
    // Operations this window started: its strip shows them and it answers
    // their questions. Another window's copy is that window's business.
    property var operations: []
    property string message
    property string messageKind: "error"

    // FolderTab objects in strip order, and the one shown.
    property var tabs: []
    property FolderTab tab: null

    // The current tab's navigator; an idle one stands in for the moment
    // before the first tab exists, so bindings never see null.
    readonly property Navigator nav: tab ? tab.nav : idleNav
    readonly property var selection: tab ? tab.selection : []
    readonly property bool inBin: tab ? tab.inBin : false
    readonly property string here: nav.location.path
    readonly property bool addressEditing: address.editing
    // Keys that edit text (Backspace, Del, Ctrl+C) belong to a focused field.
    readonly property bool textFocused: activeFocusItem !== null && ("cursorPosition" in activeFocusItem)

    Component.onCompleted: {
        const path = appArgs && appArgs.path ? String(appArgs.path) : ""
        openTab(path, null, true)
        // Opened by another program, possibly "show in folder" on a folder,
        // which then looks for a window on its parent. A tab dragged out of
        // another window was not.
        if (path.length > 0 && !(appArgs && appArgs.fromTab))
            shellLink.offerParent(20000)
    }

    Navigator {
        id: idleNav
    }

    // This window in IShellWindows, so "show in folder" from any program
    // finds it and names the item to select, and scripts listing folder
    // windows see it. One entry per window, following the current tab.
    FolderWindowLink {
        id: shellLink
        objectName: "shellLink"
        window: win
        location: win.nav.location
        onSelectRequested: (name, parsingPath, deselectOthers, edit) => {
            if (win.tab)
                win.tab.shellSelect(name, parsingPath, deselectOthers, edit)
        }
        onNavigateRequested: address => win.nav.navigate(address)
        onActivateRequested: {
            win.raise()
            win.requestActivate()
        }
        onCloseRequested: win.close()
    }

    // Per user, the app settings (HKCU\Software\Locke Werks
    // \Sexton): the view the last window used is the one the next opens in.
    Settings {
        category: "files"
        property alias iconView: win.iconView
        property alias showPreview: win.showPreview
    }

    // -----------------------------------------------------------------
    // Tabs
    // -----------------------------------------------------------------

    Component {
        id: tabComponent
        FolderTab {
            id: folderTab
            anchors.fill: parent
            visible: win.tab === folderTab
            host: win
            onOpenInNewTab: path => win.openTab(path, null, false)
            onLocationShown: parsingName => win.sizeFor(folderTab, parsingName)
        }
    }

    // A window opens at the size it last had on its first folder, as
    // Explorer's do; the app host has placed it by then, so only the size
    // changes, kept on the screen it is on. Once per window.
    property bool sized: false

    // The first window of a session can show its folder before the store
    // has been read; it is sized when the read comes in.
    property string sizeWaiting

    function sizeFor(t, parsingName) {
        if (sized || t !== tabs[0])
            return
        if (!FolderViews.ready) {
            sizeWaiting = parsingName
            return
        }
        sized = true
        sizeWaiting = ""
        const v = FolderViews.get(parsingName)
        if (!v.width || !v.height || win.visibility === Window.Maximized || win.visibility === Window.FullScreen)
            return
        let w = Math.max(win.minimumWidth, Number(v.width))
        let h = Math.max(win.minimumHeight, Number(v.height))
        if (win.screen) {
            w = Math.min(w, win.screen.desktopAvailableWidth)
            h = Math.min(h, win.screen.desktopAvailableHeight)
        }
        win.width = w
        win.height = h
    }

    Connections {
        target: FolderViews
        function onReadyChanged() {
            if (win.sizeWaiting.length > 0 && win.tabs.length > 0)
                win.sizeFor(win.tabs[0], win.sizeWaiting)
        }
    }

    // The size goes with the folder shown when the window closes.
    onClosing: {
        const key = nav.location.valid ? nav.location.parsingName : ""
        if (key.length > 0 && win.visibility === Window.Windowed)
            FolderViews.put(key, { width: win.width, height: win.height })
    }

    // A new tab after the current one; `path` or `location` says where,
    // neither means Home.
    function openTab(path, location, activate) {
        const created = tabComponent.createObject(stack, {
            initialPath: path ?? "",
            initialLocation: location ?? null,
        }) as FolderTab
        if (!created)
            return null
        const list = tabs.slice()
        const at = tab ? list.indexOf(tab) + 1 : list.length
        list.splice(at, 0, created)
        tabs = list
        if (activate || !tab)
            setTab(created)
        return created
    }

    function setTab(t) {
        if (!t || tab === t)
            return
        tab = t
        searchField.text = t.searching ? t.search.query : ""
        // The window may be gone by the time this runs.
        Qt.callLater(() => { if (win && win.tab === t) t.focusView() })
    }

    function closeTab(t) {
        if (!t)
            return
        if (tabs.length <= 1) {
            win.close()
            return
        }
        const i = tabs.indexOf(t)
        const list = tabs.filter(x => x !== t)
        tabs = list
        if (tab === t)
            setTab(list[Math.min(i, list.length - 1)])
        t.destroy()
    }

    function cycleTab(step) {
        if (tabs.length < 2)
            return
        const i = tabs.indexOf(tab)
        setTab(tabs[(i + step + tabs.length) % tabs.length])
    }

    function moveTab(t, to) {
        const list = tabs.filter(x => x !== t)
        list.splice(Math.max(0, Math.min(to, list.length)), 0, t)
        tabs = list
    }

    // A tab dragged out of the strip becomes a window of its own at the same
    // folder. Its history stays behind; the new window starts fresh.
    function detachTab(t) {
        if (tabs.length <= 1)
            return
        const address = t.currentAddress()
        if (address.length === 0)
            return
        Apps.open("files", { path: address, fromTab: true })
        closeTab(t)
    }

    function searchCleared(t) {
        if (t === tab)
            searchField.text = ""
    }

    // -----------------------------------------------------------------
    // Messages and operations, shared by every tab
    // -----------------------------------------------------------------

    function showMessage(text, kind) {
        messageKind = kind
        message = text
    }

    function track(op) {
        if (!op)
            return null
        operations = operations.concat([op])
        op.stateChanged.connect(() => win.operationState(op))
        operationState(op)
        return op
    }

    function operationState(op) {
        if (op.state === FileOperation.WaitingForDecision) {
            conflicts.ask(op)
            return
        }
        if (op.state === FileOperation.Finished || op.state === FileOperation.Failed
                || op.state === FileOperation.Cancelled) {
            operations = operations.filter(o => o !== op)
            // The bin is not watched: anything that deleted, restored or
            // emptied shows in its views and totals only when read again.
            refreshBin()
            const errors = op.errors
            if (errors.length > 0) {
                let text = qsTr("%1: %2").arg(op.title).arg(errors[0].message)
                if (errors.length > 1)
                    text += " " + qsTr("(%1 more)").arg(errors.length - 1)
                showMessage(text, errors[0].accessDenied ? "warning" : "error")
            }
        }
    }

    function recycle(paths) {
        if (paths.length > 0)
            Host.recycle(paths)
    }

    function confirmDelete(paths) {
        if (paths.length === 0)
            return
        deleteDialog.paths = paths
        deleteDialog.open()
    }

    // -----------------------------------------------------------------
    // Drag and drop: every drop on this window, from Files or any other
    // program, arrives through the DropSite; what is under the pointer is
    // worked out here.
    // -----------------------------------------------------------------

    DropSite {
        id: dropSite
        window: win
        onHovered: pos => {
            const t = win.dropTargetAt(pos.x, pos.y)
            dropSite.setTarget(t.folder, t.kind)
        }
        onLeft: win.clearDropHighlight()
        onDropped: (paths, target, kind, effect, idList) => win.performDrop(paths, target, kind, effect, idList)
        onMenuRequested: (paths, target, kind, allowed, pos, idList) => {
            dropMenu.paths = paths
            dropMenu.target = target
            dropMenu.kind = kind
            dropMenu.idList = idList
            dropMenu.allowed = allowed
            dropMenu.popup(pos.x, pos.y)
        }
        onRefused: message => win.showMessage(message, "warning")
    }

    // A drag that ended somewhere shows in the views: after a move out of a
    // folder that is not watched (a search, a library), it is read again.
    Connections {
        target: DragSource
        function onFinished(effect, paths) {
            if (effect & 2)
                win.tab?.refresh()
        }
    }

    function clearDropHighlight() {
        tabBar.dropTab = null
        address.dropCrumb = -1
        places.clearDropHighlight()
        if (tab)
            tab.clearDropHighlight()
    }

    // {folder, kind} at (x, y) in the window's coordinates, outlining it.
    function dropTargetAt(x, y) {
        clearDropHighlight()
        let p = tabBar.mapFromItem(null, x, y)
        if (tabBar.contains(p)) {
            const t = tabBar.tabAt(p.x) as FolderTab
            if (!t)
                return { folder: "", kind: "" }
            tabBar.dropTab = t
            if (t !== tab)
                tabSwitch.restart()
            return t.writable ? { folder: t.here, kind: "folder" } : (t.nav.location.valid ? { folder: t.nav.location.parsingName, kind: "virtual" } : { folder: "", kind: "" })
        }
        tabSwitch.stop()
        p = address.mapFromItem(null, x, y)
        if (address.contains(p)) {
            const c = address.crumbAt(p.x, p.y)
            if (!c)
                return { folder: "", kind: "" }
            address.dropCrumb = c.index
            return c.location.isFileSystem && !/\.zip(\\|$)/i.test(c.location.path) ? { folder: c.location.path, kind: "folder" } : { folder: c.location.parsingName, kind: "virtual" }
        }
        p = places.mapFromItem(null, x, y)
        if (places.contains(p))
            return places.dropTargetAt(p.x, p.y)
        if (tab) {
            p = tab.mapFromItem(null, x, y)
            if (tab.contains(p))
                return tab.dropTargetAt(p.x, p.y)
        }
        return { folder: "", kind: "" }
    }

    // Hovering a drag over another tab for a moment shows that tab, as
    // Explorer does, so it can be dropped into a folder there.
    Timer {
        id: tabSwitch
        interval: 700
        onTriggered: {
            if (tabBar.dropTab && tabBar.dropTab !== win.tab)
                win.setTab(tabBar.dropTab)
        }
    }

    function performDrop(paths, target, kind, effect, idList) {
        clearDropHighlight()
        // Into a zip, onto a phone, or of items with no path: the target's
        // own drop handler does it, in the helper.
        if (kind === "shell") {
            dropper.dropInto(target, paths, idList ?? new ArrayBuffer(0), effect)
            return
        }
        if (paths.length === 0)
            return
        if (kind === "recycle")
            recycle(paths)
        else if (kind === "pin")
            pin(paths, true)
        else if (effect === 1)
            Host.copy(paths, target)
        else if (effect === 2)
            Host.move(paths, target)
        else if (effect === 4)
            track(FileOperations.createShortcuts(paths, target))
    }

    ShellActions {
        id: dropper
        // The target refused (the helper is down, or the place takes no
        // drops): said as a refusal is said.
        onActionFailed: (action, error, noAssociation) => {
            win.showMessage(qsTr("files cannot drop items into this location: %1").arg(error), "warning")
        }
        // A zip or a virtual folder is not watched; its view reads again,
        // and once more a little later, since the zip folder copies on a
        // thread of its own after the drop returns.
        onActionDone: action => {
            win.tab?.refresh()
            dropRefresh.restart()
        }
    }

    Timer {
        id: dropRefresh
        interval: 2000
        onTriggered: win.tab?.refresh()
    }

    // A right-button drag's question, as Explorer asks it.
    Menu {
        id: dropMenu
        property var paths: []
        property string target
        property string kind: "folder"
        property var idList: null
        property int allowed: 7
        MenuItem {
            text: qsTr("copy here")
            enabled: (dropMenu.allowed & 1) !== 0
            onTriggered: win.performDrop(dropMenu.paths, dropMenu.target, dropMenu.kind, 1, dropMenu.idList)
        }
        MenuItem {
            text: qsTr("move here")
            enabled: (dropMenu.allowed & 2) !== 0
            onTriggered: win.performDrop(dropMenu.paths, dropMenu.target, dropMenu.kind, 2, dropMenu.idList)
        }
        MenuItem {
            text: qsTr("create shortcuts here")
            enabled: (dropMenu.allowed & 4) !== 0
            onTriggered: win.performDrop(dropMenu.paths, dropMenu.target, dropMenu.kind, 4, dropMenu.idList)
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("cancel")
        }
    }

    // The planned queue's undo first: deletes, copies and moves go there.
    function undo() {
        if (Operations.canUndo)
            Operations.undo()
        else
            track(FileOperations.undo())
    }

    function selectedPaths() {
        return tab ? tab.selectedPaths() : []
    }

    // For deleting: in the bin, the rows by ID list.
    function selectedItems() {
        return tab ? tab.selectedItems() : []
    }

    function deleteSelection() {
        if (tab && tab.inBin)
            confirmDelete(selectedItems())
        else
            recycle(selectedPaths())
    }

    // -----------------------------------------------------------------
    // Recycle Bin, Quick access, archives
    // -----------------------------------------------------------------

    readonly property real binCount: bin.count

    RecycleBin {
        id: bin
        onEmptied: (ok, error) => {
            if (!ok)
                win.showMessage(qsTr("the recycle bin could not be emptied: %1").arg(error), "error")
            win.refreshBin()
        }
    }

    function refreshBin() {
        bin.refresh()
        for (let i = 0; i < tabs.length; ++i) {
            const t = tabs[i] as FolderTab
            if (t.nav.location.kind === "recyclebin")
                t.folder.refresh()
        }
    }

    function askEmptyBin() {
        bin.refresh()
        emptyDialog.open()
    }

    function showSelectionProperties(paths) {
        selectionProperties.show(paths)
    }

    function refreshPlaces() {
        places.refresh()
    }

    // Through the helper, one folder at a time: a pin verb acts on items
    // that share a parent, and dropped folders need not.
    function pin(paths, on) {
        for (let i = 0; i < paths.length; ++i)
            pinner.invokeVerb([paths[i]], on ? "pintohome" : "unpinfromhome")
    }

    ShellActions {
        id: pinner
        onActionDone: action => win.refreshPlaces()
        onActionFailed: (action, error, noAssociation) => win.showMessage(error, "error")
    }

    function askExtract(path) {
        // From a folder inside an archive, the whole archive is extracted.
        const m = /^(.*?\.zip)(\\|$)/i.exec(String(path))
        const zip = m ? m[1] : String(path)
        const stem = FilesFormat.leaf(zip).replace(/\.zip$/i, "")
        extractDialog.zip = zip
        extractDialog.destination = FilesFormat.join(FilesFormat.parent(zip), stem)
        extractDialog.open()
    }

    function extract(zip, destination, show) {
        const op = track(FileOperations.extract(zip, destination))
        if (op && show)
            op.finished.connect(ok => { if (ok) win.openTab(destination, null, true) })
    }

    function currentAddress() {
        return tab ? tab.currentAddress() : ""
    }

    // -----------------------------------------------------------------
    // Keys
    // -----------------------------------------------------------------

    Shortcut { sequence: "Alt+Left"; onActivated: win.nav.goBack() }
    // Never while a field has focus or type-to-find holds text: there it edits.
    Shortcut {
        sequence: "Backspace"
        enabled: !win.textFocused && !searchField.activeFocus && !(win.tab && win.tab.typed.length > 0)
        onActivated: win.nav.goBack()
    }
    Shortcut { sequence: "Alt+Right"; onActivated: win.nav.goForward() }
    Shortcut { sequence: "Alt+Up"; onActivated: win.nav.goUp() }
    Shortcut { sequences: ["Ctrl+L", "Alt+D", "F4"]; onActivated: address.edit() }
    Shortcut { sequences: ["Ctrl+F", "Ctrl+E", "F3"]; onActivated: searchField.forceActiveFocus() }
    Shortcut { sequence: "Alt+R"; onActivated: { searchField.toggleMode("regex"); searchField.forceActiveFocus() } }
    Shortcut { sequence: "Alt+M"; onActivated: { searchField.toggleMode("meaning"); searchField.forceActiveFocus() } }
    Shortcut { sequence: "F5"; onActivated: win.tab?.refresh() }
    Shortcut { sequence: "F2"; enabled: !win.textFocused; onActivated: win.tab?.startRename() }
    Shortcut { sequence: "Del"; enabled: !win.textFocused; onActivated: win.deleteSelection() }
    Shortcut { sequence: "Shift+Del"; enabled: !win.textFocused; onActivated: win.confirmDelete(win.selectedItems()) }
    // Not from the bin: what it holds are $R files under made-up names.
    Shortcut { sequence: "Ctrl+C"; enabled: !win.textFocused && !win.inBin; onActivated: FileClipboard.copy(win.selectedPaths()) }
    Shortcut { sequence: "Ctrl+X"; enabled: !win.textFocused && !win.inBin; onActivated: FileClipboard.cut(win.selectedPaths()) }
    Shortcut { sequence: "Ctrl+V"; enabled: !win.textFocused; onActivated: win.tab?.paste(win.here) }
    Shortcut { sequence: "Ctrl+Z"; enabled: !win.textFocused; onActivated: win.undo() }
    Shortcut { sequence: "Ctrl+Shift+N"; onActivated: win.tab?.newFolder() }
    Shortcut { sequence: "Ctrl+N"; onActivated: Apps.open("files", { path: win.currentAddress() }) }
    Shortcut { sequence: "Alt+Return"; enabled: !win.textFocused; onActivated: win.tab?.showProperties() }
    Shortcut { sequence: "Alt+P"; onActivated: win.showPreview = !win.showPreview }
    // A new tab opens on Home, as Explorer's does.
    Shortcut { sequence: "Ctrl+T"; onActivated: win.openTab("", null, true) }
    Shortcut { sequences: ["Ctrl+W", "Ctrl+F4"]; onActivated: win.closeTab(win.tab) }
    Shortcut { sequences: ["Ctrl+Tab", "Ctrl+PgDown"]; onActivated: win.cycleTab(1) }
    Shortcut { sequences: ["Ctrl+Shift+Tab", "Ctrl+PgUp"]; onActivated: win.cycleTab(-1) }
    Shortcut { sequence: "Ctrl+9"; onActivated: win.setTab(win.tabs[win.tabs.length - 1]) }
    Instantiator {
        model: 8
        delegate: Shortcut {
            required property int index
            sequence: "Ctrl+" + (index + 1)
            onActivated: {
                if (index < win.tabs.length)
                    win.setTab(win.tabs[index])
            }
        }
    }

    // -----------------------------------------------------------------
    // Layout
    // -----------------------------------------------------------------

    // The design system's MainWindow: one 38px title bar (brand, tabs,
    // window buttons), then the rail, the list column (46px address row, the
    // list on canvas, the 52px strip) and the inspector. Regions are split
    // by 1px lines; only the list sits on canvas.
    flags: Qt.Window | Qt.FramelessWindowHint

    // What the open folder is made of, for the strip: bytes per kind over
    // its files, recomputed when the listing settles.
    readonly property var folderBands: {
        if (!win.tab || win.tab.folder.loading)
            return []
        return win.tab.model.count >= 0 ? Kinds.totals(win.tab.model) : []
    }
    // The whole tree's size, from the index service when it runs.
    property real indexedBytes: -1
    property string indexedFor
    readonly property string sizedFolder: tab ? tab.here : ""
    onSizedFolderChanged: {
        indexedBytes = -1
        if (sizedFolder.length > 0 && Host.indexOnline)
            Host.requestFolderSize(sizedFolder)
    }
    Connections {
        target: Host
        function onFolderSizeReady(path, bytes) {
            if (path === win.sizedFolder) {
                win.indexedFor = path
                win.indexedBytes = bytes
            }
        }
    }

    // A kind picked on the strip: search this folder for the extensions of
    // that kind it actually holds, so "images" here means its png and jpg.
    function searchKind(kind) {
        if (!win.tab || win.tab.searching)
            return
        const exts = Kinds.extensionsIn(win.tab.model, kind)
        if (exts.length === 0)
            return
        const query = "ext:" + exts.join(",")
        searchField.mode = "name"
        searchField.text = query
        win.tab.runSearch(query, "name")
    }

    readonly property real folderBytes: {
        let t = 0
        for (const b of folderBands) t += b
        return t
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        TitleBar {
            id: titleBar
            window: win
            Layout.fillWidth: true

            TabBar {
                id: tabBar
                anchors.fill: parent
                tabs: win.tabs
                current: win.tab
                onSelected: t => win.setTab(t)
                onCloseRequested: t => win.closeTab(t)
                onNewTabRequested: win.openTab("", null, true)
                onDetachRequested: t => win.detachTab(t)
                onMoveRequested: (t, to) => win.moveTab(t, to)
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            // The rail. Below 900px wide it narrows to names only.
            Rectangle {
                Layout.preferredWidth: Theme.railWidth
                Layout.fillHeight: true
                color: Theme.surface
                PlacesPane {
                    id: places
                    anchors.fill: parent
                    anchors.rightMargin: 1
                    currentParsingName: win.nav.location.parsingName
                    acceptDrops: true
                    allowPinning: true
                    onActivated: location => win.nav.navigateTo(location)
                    onActivatedInNewTab: location => win.openTab("", location, false)
                    onActivatedInNewWindow: location => Apps.open("files", { path: location.parsingName })
                    onPinRequested: (paths, on) => win.pin(paths, on)
                    onPathActivated: path => win.nav.navigate(FilesFormat.parent(path))
                }
                Rectangle {
                    anchors.right: parent.right
                    width: 1
                    height: parent.height
                    color: Theme.line
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                // The address row: history, the crumb path, search, views.
                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.addressHeight
                    Layout.leftMargin: 10
                    Layout.rightMargin: 16
                    spacing: 4

                    ToolButton {
                        id: backButton
                        glyph: Metrics.glyph.back
                        tip: qsTr("back")
                        shortcutText: "alt+left"
                        enabled: win.nav.canGoBack
                        onClicked: win.nav.goBack()
                        onPressAndHold: historyMenu.show(backButton, win.nav.backHistory, true)
                    }
                    ToolButton {
                        id: forwardButton
                        glyph: Metrics.glyph.forward
                        tip: qsTr("forward")
                        shortcutText: "alt+right"
                        enabled: win.nav.canGoForward
                        onClicked: win.nav.goForward()
                        onPressAndHold: historyMenu.show(forwardButton, win.nav.forwardHistory, false)
                    }
                    ToolButton {
                        id: recentButton
                        glyph: Metrics.glyph.chevronDown
                        tip: qsTr("recent locations")
                        implicitWidth: 20
                        enabled: win.nav.canGoBack || win.nav.canGoForward
                        onClicked: historyMenu.showAll(recentButton)
                    }
                    ToolButton {
                        glyph: Metrics.glyph.up
                        tip: qsTr("up")
                        shortcutText: "alt+up"
                        enabled: win.nav.canGoUp
                        onClicked: win.nav.goUp()
                    }

                    AddressBar {
                        id: address
                        navigator: win.nav
                        Layout.fillWidth: true
                        Layout.leftMargin: 6
                        Layout.rightMargin: 6
                    }

                    SearchField {
                        id: searchField
                        objectName: "searchField"
                        Layout.preferredWidth: 340
                        // Searching only reads, so a read-only or virtual
                        // folder such as Home can still be searched.
                        enabled: win.tab !== null
                        // One mode per window, kept across its tabs.
                        modes: ["name", "regex", "meaning"]
                        placeholderText: {
                            const where = win.nav.title.length > 0 ? qsTr("search %1").arg(win.nav.title) : qsTr("search")
                            return mode === "regex" ? qsTr("%1 by regex").arg(where)
                                 : mode === "meaning" ? qsTr("%1 by meaning").arg(where) : where
                        }
                        error: win.tab && win.tab.searching ? win.tab.search.error : ""
                        note: win.tab && win.tab.searching && win.tab.search.partial
                              ? qsTr("partial: the time ran out, showing what was found") : ""
                        onSearch: query => win.tab?.runSearch(query, mode)
                    }

                    ToolButton {
                        id: newButton
                        glyph: Metrics.glyph.add
                        tip: qsTr("new")
                        enabled: win.tab ? win.tab.writable : false
                        onClicked: newMenu.popup(newButton, 0, newButton.height)
                    }
                    ToolButton {
                        glyph: Metrics.glyph.view
                        tip: qsTr("details")
                        checkable: true
                        checked: win.tab ? !win.tab.iconView : !win.iconView
                        onClicked: win.tab?.setView(false)
                    }
                    ToolButton {
                        glyph: Metrics.glyph.folder
                        tip: qsTr("icons")
                        checkable: true
                        checked: win.tab ? win.tab.iconView : win.iconView
                        onClicked: win.tab?.setView(true)
                    }
                    ToolButton {
                        glyph: Metrics.glyph.document
                        tip: qsTr("inspector")
                        shortcutText: "alt+p"
                        checkable: true
                        checked: win.showPreview
                        onClicked: win.showPreview = !win.showPreview
                    }
                }

                // The tabs, one shown at a time.
                Item {
                    id: stack
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                }

                InlineMessage {
                    visible: win.message.length > 0
                    kind: win.messageKind
                    text: win.message
                    Layout.fillWidth: true
                    Layout.margins: visible ? Metrics.unit : 0
                    onClosed: win.message = ""
                }

                OperationStrip {
                    operations: win.operations
                    Layout.fillWidth: true
                }

                // The strip: what the open folder is made of, its legend, and
                // the counts. Readouts in Cascadia Mono.
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.stripHeight
                    color: Theme.surface
                    Rectangle {
                        width: parent.width
                        height: 1
                        color: Theme.line
                    }
                    Core {
                        id: stripCore
                        x: 16
                        y: 10
                        width: parent.width - 32
                        tall: true
                        bands: win.folderBands
                        share: 1
                        interactive: win.tab !== null && !win.tab.searching
                        onBandClicked: kind => win.searchKind(kind)
                    }
                    Row {
                        x: 16
                        anchors.top: stripCore.bottom
                        anchors.topMargin: 6
                        spacing: 16
                        Repeater {
                            model: win.folderBytes > 0 ? Theme.kinds : []
                            Row {
                                required property var modelData
                                required property int index
                                readonly property real part: win.folderBands[index] / win.folderBytes
                                visible: part > 0
                                spacing: 6
                                readonly property bool clickable: win.tab !== null && !win.tab.searching
                                HoverHandler {
                                    id: legendHover
                                    enabled: parent.clickable
                                    cursorShape: Qt.PointingHandCursor
                                }
                                TapHandler {
                                    enabled: parent.clickable
                                    onTapped: win.searchKind(parent.index)
                                }
                                Rectangle {
                                    width: 8
                                    height: 8
                                    radius: 1
                                    color: Theme.kindHue(parent.index)
                                    anchors.verticalCenter: parent.verticalCenter
                                }
                                Text {
                                    text: parent.modelData.label + " " + (parent.part < 0.01 ? "<1" : Math.round(parent.part * 100)) + "%"
                                    color: legendHover.hovered ? Theme.text : Theme.dim
                                    font.underline: legendHover.hovered
                                    font.family: Theme.mono
                                    font.pixelSize: Theme.sizeMicro
                                }
                            }
                        }
                    }
                    Text {
                        anchors.right: parent.right
                        anchors.rightMargin: 16
                        anchors.top: stripCore.bottom
                        anchors.topMargin: 6
                        color: Theme.dim
                        font.family: Theme.mono
                        font.pixelSize: Theme.sizeMicro
                        text: {
                            if (!win.tab)
                                return ""
                            const parts = []
                            const t = win.tab
                            if (t.searching ? t.search.running : t.folder.loading)
                                parts.push(!t.searching ? qsTr("loading") : t.search.indexed ? qsTr("searching the index") : qsTr("searching"))
                            else if (t.searching && t.search.indexed)
                                parts.push(qsTr("from the search index"))
                            if (win.selection.length > 0) {
                                const size = t.model.totalSize(win.selection)
                                parts.push(qsTr("%1 selected").arg(win.selection.length) + (size > 0 ? " " + FilesFormat.size(size) : ""))
                            }
                            parts.push(Format.count(t.model.count, qsTr("item"), qsTr("items"))
                                       + (win.folderBytes > 0 ? " \u00b7 " + FilesFormat.size(win.folderBytes) : ""))
                            if (win.indexedBytes >= 0 && win.indexedFor === t.here)
                                parts.push(qsTr("%1 with subfolders").arg(FilesFormat.size(win.indexedBytes)))
                            if (Host.agentState.length > 0 && /^s:/i.test(t.here))
                                parts.push(Host.agentState)
                            if (t.folder.freeBytes >= 0)
                                parts.push(qsTr("%1 free").arg(FilesFormat.size(t.folder.freeBytes)))
                            return parts.join("   ")
                        }
                    }
                }
            }

            // The inspector. Closes first when the window is narrow.
            Rectangle {
                visible: win.showPreview && win.width >= 1100
                Layout.preferredWidth: Theme.inspectorWidth
                Layout.fillHeight: true
                color: Theme.surface
                Rectangle {
                    width: 1
                    height: parent.height
                    color: Theme.line
                }
                InspectorColumn {
                    objectName: "preview"
                    anchors.fill: parent
                    anchors.leftMargin: 1
                    entry: win.showPreview && win.tab ? win.tab.previewEntry : null
                    folder: win.tab ? win.tab.here : ""
                    active: win.showPreview
                }
            }
        }
    }

    // Frameless, so the edges resize through the system, which keeps snap
    // and the resize cursor the system's own.
    component ResizeEdge: MouseArea {
        property int edges: 0
        hoverEnabled: true
        z: 1000
        cursorShape: edges === (Qt.LeftEdge | Qt.TopEdge) || edges === (Qt.RightEdge | Qt.BottomEdge) ? Qt.SizeFDiagCursor
                   : edges === (Qt.RightEdge | Qt.TopEdge) || edges === (Qt.LeftEdge | Qt.BottomEdge) ? Qt.SizeBDiagCursor
                   : edges & (Qt.LeftEdge | Qt.RightEdge) ? Qt.SizeHorCursor : Qt.SizeVerCursor
        onPressed: win.startSystemResize(edges)
        enabled: win.visibility !== Window.Maximized
    }
    ResizeEdge { edges: Qt.LeftEdge; x: 0; y: 6; width: 4; height: win.height - 12 }
    ResizeEdge { edges: Qt.RightEdge; x: win.width - 4; y: 6; width: 4; height: win.height - 12 }
    ResizeEdge { edges: Qt.TopEdge; x: 6; y: 0; width: win.width - 12; height: 3 }
    ResizeEdge { edges: Qt.BottomEdge; x: 6; y: win.height - 4; width: win.width - 12; height: 4 }
    ResizeEdge { edges: Qt.LeftEdge | Qt.TopEdge; x: 0; y: 0; width: 6; height: 6 }
    ResizeEdge { edges: Qt.RightEdge | Qt.TopEdge; x: win.width - 6; y: 0; width: 6; height: 6 }
    ResizeEdge { edges: Qt.LeftEdge | Qt.BottomEdge; x: 0; y: win.height - 6; width: 6; height: 6 }
    ResizeEdge { edges: Qt.RightEdge | Qt.BottomEdge; x: win.width - 6; y: win.height - 6; width: 6; height: 6 }

    // -----------------------------------------------------------------
    // Popups
    // -----------------------------------------------------------------

    Component { id: itemComponent; MenuItem {} }

    Menu {
        id: newMenu
        MenuItem {
            text: qsTr("folder")
            glyph: Metrics.glyph.folder
            shortcutText: "ctrl+shift+n"
            onTriggered: win.tab?.newFolder()
        }
        MenuItem {
            text: qsTr("text document")
            glyph: Metrics.glyph.document
            onTriggered: win.tab?.newFile()
        }
    }

    // Back and forward history.
    Menu {
        id: historyMenu

        function clear() {
            while (count > 0)
                takeItem(0).destroy()
        }
        function add(entry, back) {
            const item = itemComponent.createObject(historyMenu.contentItem, { text: entry.title }) as MenuItem
            const steps = entry.steps
            const nav = win.nav
            item.triggered.connect(() => { if (back) nav.goBack(steps); else nav.goForward(steps) })
            addItem(item)
        }
        function show(anchor, list, back) {
            clear()
            for (let i = 0; i < list.length; ++i)
                add(list[i], back)
            if (count > 0)
                popup(anchor, 0, anchor.height)
        }
        function showAll(anchor) {
            clear()
            const forward = win.nav.forwardHistory
            for (let i = forward.length - 1; i >= 0; --i)
                add(forward[i], false)
            const current = itemComponent.createObject(historyMenu.contentItem, { text: win.nav.title, checkable: true, checked: true })
            addItem(current)
            const backList = win.nav.backHistory
            for (let i = 0; i < backList.length; ++i)
                add(backList[i], true)
            popup(anchor, 0, anchor.height)
        }
    }

    ConflictDialog {
        id: conflicts
    }

    Dialog {
        id: deleteDialog
        property var paths: []
        title: paths.length === 1 ? qsTr("Permanently delete “%1”?").arg(FilesFormat.leaf(paths[0]))
                                  : qsTr("permanently delete %1 items?").arg(paths.length)
        acceptText: qsTr("delete")
        acceptKind: "danger"
        Label {
            text: qsTr("they won't go to the recycle bin, and this can't be undone.")
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            Layout.fillWidth: true
        }
        onAccepted: Host.deletePermanently(deleteDialog.paths)
    }

    SelectionProperties {
        id: selectionProperties
        onFailed: message => win.showMessage(message, "error")
    }

    // Files' own confirmation: SHEmptyRecycleBin is asked for no UI at all.
    Dialog {
        id: emptyDialog
        title: qsTr("empty the recycle bin?")
        acceptText: qsTr("empty recycle bin")
        acceptKind: "danger"
        acceptEnabled: !bin.busy
        Label {
            text: bin.count > 0
                ? qsTr("%1 (%2) will be deleted for good. This can't be undone.")
                      .arg(Format.count(bin.count, qsTr("item"), qsTr("items"))).arg(Format.size(bin.bytes))
                : qsTr("everything in it will be deleted for good. this can't be undone.")
            wrapMode: Text.Wrap
            elide: Text.ElideNone
            Layout.fillWidth: true
        }
        onAccepted: bin.empty()
    }

    // Where a zip's contents go. The zip folder's own wizard is never shown.
    Dialog {
        id: extractDialog
        property string zip
        property alias destination: extractTo.text
        title: qsTr("extract “%1”").arg(FilesFormat.leaf(zip))
        acceptText: qsTr("extract")
        acceptEnabled: extractTo.text.trim().length > 0
        Label {
            text: qsTr("files will be extracted to this folder:")
            Layout.fillWidth: true
        }
        TextField {
            id: extractTo
            Layout.fillWidth: true
            Layout.preferredWidth: 420
        }
        CheckBox {
            id: showExtracted
            text: qsTr("show extracted files when complete")
            checked: true
        }
        onOpened: {
            extractTo.forceActiveFocus()
            extractTo.selectAll()
        }
        onAccepted: win.extract(zip, extractTo.text.trim(), showExtracted.checked)
    }

    // -----------------------------------------------------------------
    // Planned operations (Sexton.Ops), archives, collections
    // -----------------------------------------------------------------

    Connections {
        target: Operations
        function onReviewRequired(session) {
            planPopup.session = session
            planPopup.open()
        }
    }
    Connections {
        target: Operations.queue
        function onFinished(text, ok, undoable) {
            win.showMessage(undoable ? qsTr("%1 · ctrl+z undoes it").arg(text) : text, ok ? "success" : "error")
            win.tab?.refresh()
        }
    }
    Connections {
        target: Host
        function onMessage(text, kind) { win.showMessage(text, kind) }
        function onArchiveProgress(text, fraction) {
            win.showMessage(qsTr("%1 · %2%").arg(text).arg(Math.round(fraction * 100)), "info")
        }
        function onArchiveFinished(text, ok, output) {
            win.showMessage(text, ok ? "success" : "error")
            win.tab?.refresh()
        }
    }

    B.Popup {
        id: planPopup
        property var session: null
        anchors.centerIn: parent
        modal: true
        padding: 0
        background: null
        closePolicy: B.Popup.CloseOnEscape
        onClosed: if (session && !session.ready) session.cancel()
        contentItem: Loader {
            active: planPopup.session !== null
            sourceComponent: PlanReview {
                session: planPopup.session
                Connections {
                    target: planPopup.session
                    function onAccepted() { planPopup.close() }
                    function onCancelled() { planPopup.close() }
                }
            }
        }
    }

    // Running work, bottom right, only while there is any.
    QueueView {
        queue: Operations.queue
        visible: Operations.queue.count > 0 && win.showQueue
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 16
        z: 50
    }
    property bool showQueue: true

    // A done, failed or cancelled job stays a moment so it can be read, then leaves;
    // the panel goes with the last one. The toast carries the result and undo.
    Connections {
        target: Operations.queue
        function onSettled() { queueSweep.restart() }
    }
    Timer {
        id: queueSweep
        interval: 2500
        // The queue outlives a window: one closed before its sweep leaves rows
        // for the next to clear.
        running: true
        onTriggered: Operations.queue.clearFinished()
    }

    // Collections: one popup, one view at a time, opened from the menu.
    function openCollection(which) {
        collectionPopup.which = which
        collectionPopup.open()
    }
    B.Popup {
        id: collectionPopup
        property string which: "shelf"
        anchors.centerIn: parent
        width: Math.min(win.width - 80, 820)
        height: Math.min(win.height - 80, 560)
        modal: true
        padding: 0
        closePolicy: B.Popup.CloseOnEscape | B.Popup.CloseOnPressOutside
        background: Rectangle { color: Theme.surface; border.color: Theme.line; radius: Theme.radius }
        contentItem: Item {
            ShelfView {
                id: shelfView
                anchors.fill: parent
                visible: collectionPopup.which === "shelf"
                Component.onCompleted: Host.bindShelf(model)
            }
            DuplicatesView {
                anchors.fill: parent
                visible: collectionPopup.which === "duplicates"
                roots: win.tab && win.tab.here.length > 0 ? [win.tab.here] : []
            }
            CompareView {
                anchors.fill: parent
                visible: collectionPopup.which === "compare"
                Component.onCompleted: Host.bindCompare(model)
            }
            ActionsView {
                anchors.fill: parent
                visible: collectionPopup.which === "actions"
                selection: win.selectedPaths()
            }
        }
    }

    // The custom actions the context menu offers: one store, read here.
    ActionsModel { id: customActions }
    function customActionEntries(paths) {
        const out = []
        for (let i = 0; i < customActions.count; ++i) {
            const name = customActions.data(customActions.index(i, 0), Qt.UserRole + 1)
            const row = i
            out.push({ text: name, action: () => {
                const errors = customActions.run(row, paths)
                if (errors.length > 0)
                    win.showMessage(errors[0], "error")
            } })
        }
        return out
    }

    // alt+double-click on an archive: what is inside, without extracting.
    function showArchiveListing(path) {
        archiveList.title = FilesFormat.leaf(path)
        archiveList.entries = Host.listArchive(path)
        if (archiveList.entries.length > 0)
            archiveList.open()
    }
    B.Popup {
        id: archiveList
        property string title
        property var entries: []
        anchors.centerIn: parent
        width: Math.min(win.width - 80, 640)
        height: Math.min(win.height - 80, 520)
        modal: true
        closePolicy: B.Popup.CloseOnEscape | B.Popup.CloseOnPressOutside
        background: Rectangle { color: Theme.surface; border.color: Theme.line; radius: Theme.radius }
        contentItem: ListView {
            id: archiveListView
            clip: true
            model: archiveList.entries
            header: Label { text: archiveList.title; font.pixelSize: Metrics.fontLarge; height: Metrics.toolbarHeight }
            delegate: Item {
                required property var modelData
                width: ListView.view.width
                height: Theme.rowHeight
                Label { x: 8; anchors.verticalCenter: parent.verticalCenter; width: parent.width - 120
                        text: modelData.path; dim: modelData.isDir }
                Label { anchors.right: parent.right; anchors.rightMargin: 8; anchors.verticalCenter: parent.verticalCenter
                        text: modelData.isDir || modelData.size < 0 ? "" : FilesFormat.size(modelData.size)
                        font.family: Theme.mono }
            }
            SmoothWheel { flick: archiveListView }
        }
    }
}
