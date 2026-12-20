// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// Counts, sizes and durations worded the same in every app. qsTr's %n
// plurals print "(s)" literally until a translation is loaded, and the shell
// ships none, so plurals are chosen here.
QtObject {
    function count(n, one, many) {
        return Number(n).toLocaleString(Qt.locale(), "f", 0) + " " + (n === 1 ? one : many)
    }

    function duration(ms) {
        const s = Math.round(ms / 1000)
        if (s < 60)
            return count(s, qsTr("second"), qsTr("seconds"))
        const m = Math.round(s / 60)
        if (m < 60)
            return count(m, qsTr("minute"), qsTr("minutes"))
        const h = Math.round(m / 60)
        if (h < 24)
            return count(h, qsTr("hour"), qsTr("hours"))
        return count(Math.round(h / 24), qsTr("day"), qsTr("days"))
    }

    // Bytes as Explorer shows them: 1,024-based, one decimal from KB up.
    function size(bytes) {
        if (bytes === undefined || bytes === null || bytes < 0)
            return ""
        const units = ["bytes", "KB", "MB", "GB", "TB"]
        let v = bytes
        let u = 0
        while (v >= 1024 && u < units.length - 1) {
            v /= 1024
            ++u
        }
        return u === 0 ? count(bytes, "byte", "bytes") : v.toLocaleString(Qt.locale(), "f", 1) + " " + units[u]
    }
}
