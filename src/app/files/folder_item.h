// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// One row of a folder listing, and the pool-thread code that produces them.
//
// Two ways to list a folder:
//  - A plain directory on disk goes through FindFirstFileEx with the large
//    fetch flag: tens of thousands of entries a second, no COM per item.
//  - Everything else (This PC, the Recycle Bin, libraries, Network, zip
//    files, Home) goes through the folder's IShellFolder, item by item.

#include "location.h"

#include "app/worker.h"

#include <QString>

#include <windows.h>

#include <functional>
#include <vector>

namespace sexton::files {

struct FolderItem {
    enum Flag : quint32 {
        Folder = 0x1,
        FileSystem = 0x2,
        NeverShowExtension = 0x4,  // .lnk and friends: registered NeverShowExt
        OwnIcon = 0x8,             // icon differs per file (.exe, .ico, customised folders)
        Thumbnail = 0x10,          // the type has a thumbnail provider
        Link = 0x20,
        DisplayIsFinal = 0x40,     // displayName came from the shell; show it as is
        Removed = 0x80,            // gone from the folder; its slot is kept until the next load
    };

    QString name;         // parent-relative parsing name: the file name on disk
    QString displayName;  // what the user sees, before extension hiding
    QString parsingPath;  // absolute parsing name; empty for disk items (folder + name)
    QString typeText;     // shared between items of one type
    qint64 size = -1;     // bytes; -1 where size does not apply
    qint64 modified = 0;  // ms since the epoch, UTC; 0 unknown
    qint64 created = 0;
    quint32 attributes = 0;  // FILE_ATTRIBUTE_*
    quint32 flags = 0;
    QByteArray idList;    // absolute ID list, for virtual items only
    // Items in the Recycle Bin: the full path it was deleted from, and when.
    QString originalPath;
    qint64 deleted = 0;   // ms since the epoch, UTC

    [[nodiscard]] bool is(Flag f) const { return (flags & f) != 0; }
    [[nodiscard]] bool isFolder() const { return is(Folder); }
    [[nodiscard]] bool hidden() const { return (attributes & FILE_ATTRIBUTE_HIDDEN) != 0; }
    [[nodiscard]] bool system() const { return (attributes & FILE_ATTRIBUTE_SYSTEM) != 0; }
    // The extension including its dot, lowercase, or empty.
    [[nodiscard]] QString extension() const;
    [[nodiscard]] QString fullPath(const QString& folder) const;
};

struct TypeInfo {
    QString typeText;
    bool neverShowExtension = false;
    bool ownIcon = false;
    bool thumbnail = false;
};

// Per extension (".txt", lowercase) or "folder", cached for the process.
// Pool thread: the first lookup of a type reads the registry and shell32.
[[nodiscard]] TypeInfo TypeInfoFor(const QString& type);

// Fills an item from find data found in `folder`. Pool thread.
[[nodiscard]] FolderItem ItemFromFindData(const WIN32_FIND_DATAW& fd, const QString& folder);

// Looks one name up in `folder` on disk; false if it no longer exists.
[[nodiscard]] bool StatItem(const QString& folder, const QString& name, FolderItem& out);

// Whether `location` is listed from disk, with the path to list.
[[nodiscard]] bool ListsFromDisk(const Location& location, QString* path = nullptr);

// Lists `location`, handing rows to `sink` in batches that grow as the
// listing goes on: the first batch is small so a view has rows at once, the
// later ones large so a folder of 100k entries is not 100k signals. A batch
// also goes out whenever `flush_ms` pass with rows waiting, so a slow network
// folder trickles in rather than arriving at the end.
//
// Returns 0 or the HRESULT that stopped the listing. Stops early, returning
// E_ABORT, once `cancel` is set.
using BatchSink = std::function<void(std::vector<FolderItem>&& batch)>;
HRESULT EnumerateFolder(const Location& location, const sexton::CancelToken& cancel, const BatchSink& sink,
                        int first_batch = 100, int max_batch = 4096, int flush_ms = 100);

// What the Recycle Bin recorded about one of its items, from the $I file
// that sits beside each $R file: the full path it was deleted from, when
// (UTC), and its size (a folder's is its contents'). `recycled` is the $R
// path. False when there is no readable $I file.
struct RecycleInfo {
    QString originalPath;
    qint64 deleted = 0;  // ms since the epoch, UTC
    qint64 size = -1;
};
[[nodiscard]] bool ReadRecycleInfo(const QString& recycled, RecycleInfo& out);
// The $I twin of a $R path, or empty when `recycled` is not one.
[[nodiscard]] QString RecycleInfoPath(const QString& recycled);

// Explorer's order for names: digits compare as numbers (file2 before
// file10), case ignored.
[[nodiscard]] int CompareNames(const QString& a, const QString& b);

}  // namespace sexton::files
