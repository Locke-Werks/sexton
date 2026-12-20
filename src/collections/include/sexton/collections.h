// SPDX-License-Identifier: GPL-3.0-or-later
// Sexton collections: the shelf, the duplicate finder, compare and sync, and
// custom actions. Plain C++ over Qt Core; the QML models live in
// collections_models.h. Nothing here moves, copies or deletes user files:
// sync produces a SyncPlan that the plan/queue lane executes.
#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace sexton::collections {

// %LOCALAPPDATA%\Sexton\<file>; the directory is created on demand.
QString dataFilePath(const QString &fileName);

// ---------------------------------------------------------------- shelf

struct ShelfEntry {
    QString path;          // absolute, native separators
    QDateTime added;
    bool isDir = false;
    bool missing = false;  // set by Shelf::refresh(); never removed automatically
};

class Shelf {
public:
    explicit Shelf(QString storePath = dataFilePath(QStringLiteral("shelf.json")));

    bool load();                        // false if the file exists but is unreadable
    bool save() const;                  // atomic (QSaveFile)
    int add(const QStringList &paths);  // returns how many were new; duplicates ignored
    bool remove(const QString &path);
    void removeMissing();
    void clear();
    void refresh();                     // re-stats every entry, updates `missing`
    const std::vector<ShelfEntry> &entries() const { return m_entries; }
    QStringList presentPaths() const;   // what a drop/move/copy out should carry
    QString storePath() const { return m_store; }

private:
    QString m_store;
    std::vector<ShelfEntry> m_entries;
};

// ---------------------------------------------------------------- hashing

using Digest = std::array<std::uint8_t, 16>;  // XXH3-128

// Injectable so tests can count calls. partial() hashes the first and last
// 64 KiB (the whole file when it is no larger than 128 KiB); full() hashes
// everything. Either returns nullopt when the file cannot be read.
class Hasher {
public:
    virtual ~Hasher() = default;
    virtual std::optional<Digest> partial(const QString &path, std::uint64_t size) = 0;
    virtual std::optional<Digest> full(const QString &path) = 0;
};

class Xxh3Hasher final : public Hasher {
public:
    std::optional<Digest> partial(const QString &path, std::uint64_t size) override;
    std::optional<Digest> full(const QString &path) override;
};

inline constexpr std::uint64_t kPartialChunk = 64 * 1024;

// ---------------------------------------------------------------- duplicates

struct FileRecord {
    QString path;
    std::uint64_t size = 0;
};

struct FileIdentity {
    std::uint64_t volume = 0;
    std::array<std::uint8_t, 16> id{};  // FILE_ID_128
    bool operator==(const FileIdentity &) const = default;
};

struct DuplicateGroup {
    std::uint64_t size = 0;
    QStringList paths;  // distinct files (one path per hard-link set), sorted
    std::uint64_t reclaimable() const { return size * std::uint64_t(paths.size() - 1); }
};

struct DuplicateStats {
    std::uint64_t filesSeen = 0;
    std::uint64_t sizeCandidates = 0;  // files sharing a size with another
    std::uint64_t partialHashes = 0;
    std::uint64_t fullHashes = 0;
    std::uint64_t hardLinksCollapsed = 0;
    std::uint64_t unreadable = 0;
};

struct DuplicateResult {
    std::vector<DuplicateGroup> groups;  // largest reclaimable first
    std::uint64_t reclaimableBytes = 0;
    DuplicateStats stats;
};

struct DuplicateOptions {
    std::uint64_t minSize = 1;  // zero-byte files are all "equal" and not worth listing
    std::function<std::optional<FileIdentity>(const QString &)> identify;  // default: NTFS file id
    const std::atomic_bool *cancel = nullptr;
};

// Recursive listing of regular files; reparse points are not followed.
std::vector<FileRecord> listFiles(const QStringList &roots, const std::atomic_bool *cancel = nullptr);
std::optional<FileIdentity> fileIdentity(const QString &path);

// Size first, then hard links collapsed, then partial hash, then full hash
// only for partial-hash survivors larger than two chunks.
DuplicateResult findDuplicates(const std::vector<FileRecord> &files, Hasher &hasher,
                               const DuplicateOptions &options = {});

// ---------------------------------------------------------------- compare / sync

enum class CompareStatus { LeftOnly, RightOnly, LeftNewer, RightNewer, Differ, Same };

struct ListingItem {
    bool isDir = false;
    std::uint64_t size = 0;
    QDateTime modified;  // UTC
};
using Listing = std::vector<std::pair<QString, ListingItem>>;  // relative path ('/' separated)

struct CompareEntry {
    QString relPath;
    CompareStatus status = CompareStatus::Same;
    bool isDir = false;
    std::optional<ListingItem> left, right;
};

struct CompareOptions {
    qint64 timeToleranceMs = 2000;  // FAT stores 2 s granularity
    bool hashContents = false;      // same size and time still compared by hash
    const std::atomic_bool *cancel = nullptr;
};

Listing listTree(const QString &root, const std::atomic_bool *cancel = nullptr);

// Pure: works on listings so tests need no disk. `hashEqual` is consulted
// only when hashContents is set and size and time match.
std::vector<CompareEntry> compareListings(
    const Listing &left, const Listing &right, const CompareOptions &options = {},
    const std::function<bool(const QString &relPath)> &hashEqual = {});

std::vector<CompareEntry> compareFolders(const QString &left, const QString &right,
                                         Hasher &hasher, const CompareOptions &options = {});

enum class SyncMode {
    Mirror,  // right becomes an exact copy of left, including deletes
    Update,  // copy new and newer files left -> right; never delete or overwrite newer
    TwoWay,  // both sides get the other's new and newer files; true conflicts reported
};

// Handed to the plan/queue lane as is. Paths are absolute and native.
struct SyncOperation {
    enum class Kind { MakeDir, Copy, Delete };
    Kind kind = Kind::Copy;
    QString source;          // empty for MakeDir and Delete
    QString target;
    QString relPath;
    bool isDir = false;      // Delete of a whole directory tree
    bool overwrite = false;  // Copy onto an existing file
    std::uint64_t bytes = 0;
};

struct SyncConflict {
    QString relPath;
    CompareEntry entry;
};

struct SyncPlan {
    std::vector<SyncOperation> operations;  // MakeDir (shallow first), Copy, Delete (deep first)
    std::vector<SyncConflict> conflicts;    // TwoWay only: neither side newer but contents differ
    std::uint64_t bytesToCopy = 0;
};

SyncPlan planSync(const std::vector<CompareEntry> &entries, const QString &leftRoot,
                  const QString &rightRoot, SyncMode mode);

// ---------------------------------------------------------------- custom actions

struct CustomAction {
    QString name;
    QString program;    // exe path or a name resolved through PATH by CreateProcess
    QString arguments;  // template: {paths} {path} {dir} {name}
    bool perItem = true;
    QString workingDir; // empty: {dir} of the first item
};

// CommandLineToArgvW rules: quote when needed, double backslashes before a
// quote and at the end of a quoted argument.
QString quoteArgument(const QString &arg);

// Expanded tokens are inserted already quoted; a token the user wrapped in
// quotes themselves ("{path}") has those quotes dropped so it is not double
// quoted. {paths} is every selected path, {path} {dir} {name} the current
// item (the first one when run once).
QString expandArguments(const QString &tmpl, const QStringList &paths, int current);

struct Invocation {
    QString commandLine;  // full lpCommandLine, program first
    QString workingDir;
};
std::vector<Invocation> buildInvocations(const CustomAction &action, const QStringList &paths);

// Launches each invocation with CreateProcessW. When Sexton is elevated, the
// child gets the shell's (explorer's) unelevated token instead. Returns how
// many started; errors are appended to `errors`.
int launch(const CustomAction &action, const QStringList &paths, QStringList *errors = nullptr);

class ActionStore {
public:
    explicit ActionStore(QString storePath = dataFilePath(QStringLiteral("actions.json")));
    bool load();
    bool save() const;
    std::vector<CustomAction> actions;
    QString storePath() const { return m_store; }

private:
    QString m_store;
};

QJsonObject toJson(const CustomAction &a);
CustomAction actionFromJson(const QJsonObject &o);

} // namespace sexton::collections
