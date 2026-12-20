// SPDX-License-Identifier: GPL-3.0-or-later
.pragma library

// Files' own wording: the size column, dates, paths and menu text. Sizes and
// counts in sentences come from the kit's Format singleton, as in every app.
// Named FilesFormat so it never shadows that singleton in an app importing
// both modules.

// Explorer's size column: whole kilobytes, rounded up, so a one-byte file
// reads "1 KB" rather than "0 KB".
function kilobytes(n) {
    if (n === undefined || n === null || n < 0)
        return ""
    const kb = Math.ceil(n / 1024)
    return Number(kb).toLocaleString(Qt.locale(), "f", 0) + " KB"
}

// The design system's size readout: three significant digits and an exact
// unit, "6.2 KB", "38.4 MB", "1.86 GB". Matches FileListItem::FormatSize.
function size(n) {
    if (n === undefined || n === null || n < 0)
        return ""
    if (n < 1024)
        return n + " B"
    const units = ["KB", "MB", "GB", "TB", "PB"]
    let v = n / 1024
    let u = 0
    while (v >= 1000 && u < units.length - 1) {
        v /= 1024
        ++u
    }
    const decimals = v >= 100 ? 0 : (v >= 10 || u === 0) ? 1 : 2
    return v.toFixed(decimals) + " " + units[u]
}

// ISO dates, except today: "today 20:14".
function isoDate(d) {
    if (!d)
        return ""
    const when = new Date(d)
    if (isNaN(when.getTime()))
        return ""
    const now = new Date()
    if (when.toDateString() === now.toDateString())
        return "today " + Qt.formatDateTime(when, "HH:mm")
    return Qt.formatDateTime(when, "yyyy-MM-dd")
}

// A date and time where both matter (conflicts, the preview): ISO, or
// "today 20:14".
function date(d) {
    if (!d)
        return ""
    const when = new Date(d)
    if (isNaN(when.getTime()))
        return ""
    if (when.toDateString() === new Date().toDateString())
        return "today " + Qt.formatDateTime(when, "HH:mm")
    return Qt.formatDateTime(when, "yyyy-MM-dd HH:mm")
}

// Shell menu text keeps Windows' & mnemonic marker; && is a literal &.
function menuText(text) {
    return String(text).replace(/&&/g, "\u0001").replace(/&/g, "").replace(/\u0001/g, "&")
}

function join(folder, name) {
    if (!folder)
        return name
    return folder.endsWith("\\") ? folder + name : folder + "\\" + name
}

function leaf(path) {
    const p = String(path).replace(/\\+$/, "")
    const at = p.lastIndexOf("\\")
    return at < 0 ? p : p.substring(at + 1)
}

// The extension of a path's last part, lowercase with its dot, or "".
function extension(path) {
    const name = leaf(path)
    const dot = name.lastIndexOf(".")
    return dot > 0 ? name.substring(dot).toLowerCase() : ""
}

// A path on a drive or a share, as opposed to a shell namespace name.
function onDisk(path) {
    return /^[A-Za-z]:\\/.test(String(path)) || /^\\\\[^\\?.]/.test(String(path))
}

function parent(path) {
    const p = String(path).replace(/\\+$/, "")
    const at = p.lastIndexOf("\\")
    if (at < 0)
        return ""
    return at === 2 && p.charAt(1) === ":" ? p.substring(0, 3) : p.substring(0, at)
}

// Whether text typed as a name is really a path of its own.
function isPath(text) {
    return /[\\/]/.test(text) || /^[A-Za-z]:/.test(text) || /^(shell:|::\{|%)/i.test(text)
}

// Names typed into a picker: one name, or several in quotes the way the
// Windows dialogs list a multiple selection ("a.txt" "b.txt").
function names(text) {
    const t = String(text).trim()
    if (t.length === 0)
        return []
    if (t.charAt(0) !== "\"")
        return [t]
    const out = []
    const re = /"([^"]+)"/g
    let m
    while ((m = re.exec(t)) !== null)
        out.push(m[1])
    return out
}

function quoted(list) {
    if (list.length === 1)
        return list[0]
    return list.map(n => "\"" + n + "\"").join(" ")
}

function groupTitle(group) {
    switch (group) {
    case "quick": return qsTr("quick access")
    case "cloud": return qsTr("cloud")
    case "thispc": return qsTr("this pc")
    case "libraries": return qsTr("libraries")
    case "network": return qsTr("network")
    case "recyclebin": return ""
    }
    return group
}

// A type filter's label: its name, with the patterns after it unless the
// name already shows them ("Text documents (*.txt)") or they match anything.
function filterLabel(name, patterns) {
    const list = patterns || []
    if (list.length === 0 || list[0] === "*" || list[0] === "*.*")
        return name
    const lower = String(name).toLowerCase()
    if (list.every(p => lower.indexOf(String(p).toLowerCase()) >= 0))
        return name
    return name + " (" + list.join(";") + ")"
}

// The suffix a save should get from a type filter such as ["*.txt", "*.log"]:
// "txt", or "" for "*" and patterns that are not a plain extension.
function suffixOf(patterns) {
    if (!patterns || patterns.length === 0)
        return ""
    const m = /^\*\.([A-Za-z0-9_\-]+)$/.exec(patterns[0])
    return m ? m[1] : ""
}
