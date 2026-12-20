// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Live updates for a folder on disk, through ReadDirectoryChangesW.
//
// Why not SHChangeNotifyRegister: the shell's change notifications are
// relayed by the shell's own notification server, which lives in Explorer.
// With Sexton as the Winlogon shell there is no Explorer to relay them, and
// even with it they arrive coalesced into "this folder changed" whenever the
// shell is busy. ReadDirectoryChangesW is the file system's own report, per
// name, whoever the shell is, and it works on network shares too.
//
// Virtual folders (This PC, the Recycle Bin, libraries) have no directory to
// watch and are not live; the view refreshes them on demand.

#include <QString>

#include <functional>
#include <memory>
#include <vector>

namespace sexton::files {

class DirWatcher {
public:
    struct Change {
        enum Kind {
            Added,
            Removed,
            Modified,
            RenamedFrom,
            RenamedTo,
            Overflow,  // too much happened at once: re-list the folder
            Gone,      // the folder itself was deleted, renamed or went offline
        };
        Kind kind;
        QString name;
    };
    // Called on the watcher's own thread with each burst of changes.
    using Sink = std::function<void(std::vector<Change>&&)>;

    DirWatcher(const QString& path, Sink sink);
    // Never blocks: opening a directory on a dead share can hang for the SMB
    // timeout, so the thread is told to stop and left to finish on its own.
    ~DirWatcher();
    DirWatcher(const DirWatcher&) = delete;
    DirWatcher& operator=(const DirWatcher&) = delete;

private:
    struct State;
    std::shared_ptr<State> state_;
};

}  // namespace sexton::files
