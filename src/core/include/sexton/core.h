// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// sexton_core: file operations planned before they run.
//
//   Plan plan = buildPlan(OpKind::Recycle, paths, {});
//   if (plan.needsReview()) { show it; let the user change Finding::choice }
//   ExecResult r = execute(plan);
//   undo(r.undo);                      // every recycle / trash / copy / move
//
// Everything touching the disk goes through FileSystem, whose default
// implementation is the real one. Tests subclass it to stand in a recycle
// bin or to declare a volume binless.

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace sexton::core {

// A process with a handle open on a file, from Restart Manager.
struct LockHolder {
    quint32 pid = 0;
    quint64 startTime = 0;     // FILETIME as 100 ns ticks; guards against pid reuse
    QString name;              // "uv.exe"
    QString appName;           // Restart Manager's display name
    bool needsElevation = false;  // elevated, another user's, or not openable by us
};

enum class LinkKind { None, Junction, Symlink };

struct ItemInfo {
    bool exists = false;
    bool isDir = false;
    quint32 attributes = 0;
    quint32 reparseTag = 0;
    LinkKind link = LinkKind::None;
    QString linkTarget;  // absolute, cleaned; empty if unreadable
    qint64 size = 0;

    // Dehydrated cloud file: reading it would download it.
    [[nodiscard]] bool cloudOnly() const;
    [[nodiscard]] bool readOnly() const;
};

enum class RecycleSupport { Yes, NoBin, TooBig };

// HKCU ...\Explorer\BitBucket values: the global key and the volume's
// Volume\{GUID} key. Empty means the value is absent. Per-volume wins.
struct BitBucketSettings {
    std::optional<quint32> globalNuke, globalMaxMb, volumeNuke, volumeMaxMb;
};
// The decision alone, so it can be tested without touching the registry.
// NukeOnDelete=1 or MaxCapacity=0 means the shell deletes outright, so the
// volume counts as having no bin and removal goes to .sexton-trash.
RecycleSupport recycleDecision(const BitBucketSettings& s, qint64 bytes);
// The live BitBucket values for the volume `path` is on.
BitBucketSettings readBitBucket(const QString& path);

// The disk, as the planner and executor see it. Every method has the real
// implementation; override to inject.
class FileSystem {
public:
    virtual ~FileSystem() = default;

    virtual ItemInfo stat(const QString& path);
    // Full paths of a folder's entries. Never called on links.
    virtual QStringList list(const QString& dir);
    virtual std::vector<LockHolder> lockHolders(const QStringList& files);
    // "OneDrive"; empty when not under a sync root.
    virtual QString cloudProvider(const QString& path);
    virtual RecycleSupport recycleSupport(const QString& path, qint64 bytes);
    // Where .sexton-trash goes: the volume root, or \\server\share\.
    virtual QString trashRoot(const QString& path);
    // To the Recycle Bin. `stored` is the item's path inside the bin.
    virtual bool recycle(const QString& path, QString* stored, QString* error);
    virtual bool unrecycle(const QString& stored, const QString& original, QString* error);
    // Removes a link as a link and a folder without entering its links.
    virtual bool removePermanently(const QString& path, QString* error);

    static FileSystem& real();
};

enum class OpKind { Recycle, DeletePermanently, Copy, Move };

enum class FindingKind {
    NameCollision,  // destination already has that name
    Locked,         // a process holds it open
    LinkOutside,    // junction or symlink whose target is outside the selection
    CloudOnly,      // placeholder; touching its data downloads it
    CannotRecycle,  // no recycle bin on the volume, or too big for it
    Permanent,      // the operation itself destroys data
};

enum class Choice {
    Skip,
    Wait,              // until the holder lets go
    EndProcess,        // end the holder (elevated helper if needed), then act
    KeepBoth,
    Replace,           // the replaced item goes to the recycle bin
    Download,
    LinkOnly,          // act on the link itself, never its target
    SextonTrash,       // .sexton-trash at the volume or share root
    DeletePermanently,
    Proceed,
};

struct Finding {
    FindingKind kind = FindingKind::Locked;
    QString path;        // the item; for NameCollision the source
    QString detail;      // holder name, link target, provider, or reason
    std::vector<LockHolder> holders;
    std::vector<Choice> choices;
    Choice choice = Choice::Skip;  // preset to the safe answer

    // Red in the views: something is blocked or lost.
    [[nodiscard]] bool loss() const;
};

struct Plan {
    OpKind op = OpKind::Recycle;
    QStringList sources;
    QString destination;
    qint64 bytes = 0;
    int files = 0;     // files (and links) under the sources
    bool verify = true;   // BLAKE3 after copying
    bool sha256 = false;  // also SHA-256
    std::vector<Finding> findings;

    // A plan with no findings runs without asking.
    [[nodiscard]] bool needsReview() const { return !findings.empty(); }
    // False if accepting destroys something with no way back.
    [[nodiscard]] bool reversible() const;
    // "delete 3 items", "move 1,204 files to S:\files"
    [[nodiscard]] QString heading() const;
    // The accept button: the result, not "ok".
    [[nodiscard]] QString acceptLabel() const;
    [[nodiscard]] QString cancelLabel() const;
    [[nodiscard]] int permanentCount() const;
};

Plan buildPlan(OpKind op, const QStringList& sources, const QString& destination,
               FileSystem& fs = FileSystem::real());

struct UndoEntry {
    enum Kind { RecycleBin, SextonTrash, RemoveCreated, MoveBack };
    Kind kind = RecycleBin;
    QString original;  // where it was / should go back to
    QString stored;    // where it is now
};

struct UndoRecord {
    QString text;  // "undo delete"
    std::vector<UndoEntry> entries;
    [[nodiscard]] bool empty() const { return entries.empty(); }
};

enum class StepStatus { Done, Skipped, Failed };

struct StepResult {
    QString path;
    StepStatus status = StepStatus::Done;
    // done: recycled, trashed, deleted, link-removed, copied, moved
    // skipped: locked, cloud, chosen, kept (a folder left for what it holds)
    QString how;
    QString detail;
};

struct Progress {
    qint64 doneBytes = 0;
    qint64 totalBytes = 0;
    int doneFiles = 0;
    int totalFiles = 0;
    QString current;
};

// Shared with the thread running an execute(). All optional.
struct Control {
    std::atomic_bool cancel{false};
    std::atomic_bool paused{false};
    std::function<void(const Progress&)> progress;
    // "" while running, else what it waits on ("uv.exe")
    std::function<void(const QString&)> waiting;
};

struct ExecResult {
    std::vector<StepResult> steps;
    UndoRecord undo;
    bool cancelled = false;
    [[nodiscard]] bool ok() const;
};

ExecResult execute(const Plan& plan, FileSystem& fs = FileSystem::real(), Control* control = nullptr);
bool undo(const UndoRecord& record, FileSystem& fs = FileSystem::real(), QStringList* errors = nullptr);

// Locks.
enum class EndResult { Ended, NotRunning, Declined, Failed };
std::vector<LockHolder> findLockHolders(const QStringList& files);
// Ends the holder. Opens it directly when we may; otherwise runs
// sexton-elevate.exe (UAC) for that one action. The main process never
// elevates.
EndResult endProcess(const LockHolder& holder, QString* error = nullptr);
// sexton-elevate.exe beside the running executable.
QString elevateHelperPath();
// Polls until nothing holds `file`. False on cancel or timeout.
bool waitForRelease(const QString& file, const std::function<bool()>& cancelled, int pollMs = 500,
                    int timeoutMs = -1, FileSystem& fs = FileSystem::real());

// .sexton-trash: the recycle bin for volumes without one.
//   <root>\.sexton-trash\<id>\<name>      the item
//   <root>\.sexton-trash\<id>.json        {"original": ..., "deleted": ..., "folder": ...}
namespace trash {
struct Entry {
    QString stored;
    QString original;
    QDateTime deleted;
    bool folder = false;
};
bool put(const QString& path, const QString& root, QString* stored, QString* error);
bool restore(const QString& stored, QString* error);
std::vector<Entry> list(const QString& root);
}  // namespace trash

// Hashes.
enum class HashKind { Blake3, Sha256 };
// Unbuffered reads, so a verification reads the disk and not the cache.
QByteArray hashFile(const QString& path, HashKind kind, bool unbuffered = false);
QByteArray hashBytes(const QByteArray& data, HashKind kind);

QString cleanPath(const QString& path);
bool isUnder(const QString& path, const QString& root);

}  // namespace sexton::core
