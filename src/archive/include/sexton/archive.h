// SPDX-License-Identifier: GPL-3.0-or-later
// Sexton archive support: a C++ wrapper over sexton-7z.dll (the NanaZip 7-Zip
// core), loaded at runtime. Every call here is synchronous and safe to run on
// a worker thread; Job runs one on a std::jthread with progress and cancel.
//
// Safety contract shared by every operation that can remove an archive or an
// original: nothing is removed unless the whole operation succeeded, and
// removal is always the Recycle Bin or a ".sexton-trash" folder, never a
// permanent delete.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace sexton::archive {

namespace fs = std::filesystem;

// ---- engine -----------------------------------------------------------------

// Where sexton-7z.dll lives. Defaults to the directory of the running exe.
void setEngineDllPath(const fs::path &dll);
// Loads the engine if needed. False with a lowercase reason when it cannot.
bool engineAvailable(std::wstring *trouble = nullptr);

// ---- naming rules -----------------------------------------------------------

// Rule 1: true when the LAST extension is on the fixed archive list
// (".docx", ".jar", ".apk" and ".tar.zst.age" are all false). Never sniffs content.
bool isArchiveName(const fs::path &file);
// "foo.tar.zst" -> "foo", "foo.7z.001" -> "foo", "foo.part1.rar" -> "foo".
std::wstring archiveStem(const fs::path &archive);
// Every file that belongs to the same multi-volume set, first volume first.
// A single-file archive returns just itself.
std::vector<fs::path> volumeSet(const fs::path &archive);
// Rule 2: dir/name, or "name (2)", "name (3)"... the first that does not exist.
fs::path uniqueTarget(const fs::path &dir, const std::wstring &name);

// ---- listing (alt+double-click) --------------------------------------------

struct Entry {
    std::wstring path;          // as stored, backslash separated
    std::uint64_t size = 0;
    bool sizeKnown = false;
    std::uint64_t packedSize = 0;
    bool isDir = false;
    bool encrypted = false;
    bool hasCrc = false;
    std::uint32_t crc = 0;
    std::int64_t mtime = 0;     // FILETIME ticks, 0 if unknown
};

struct Listing {
    bool ok = false;
    std::wstring trouble;       // lowercase, empty when ok
    std::wstring format;        // engine format name, e.g. "7z"
    std::vector<Entry> entries;
};

Listing listEntries(const fs::path &archive, const std::wstring &password = {});

// ---- progress / results ----------------------------------------------------

struct Progress {
    std::uint64_t done = 0;
    std::uint64_t total = 0;
    std::wstring current;       // entry or file being worked on
};
using ProgressFn = std::function<void(const Progress &)>;

struct Result {
    bool ok = false;
    bool cancelled = false;
    std::wstring trouble;               // lowercase named trouble, e.g. "wrong password"
    fs::path output;                    // folder or archive produced
    std::vector<fs::path> removed;      // what went to the recycle bin / trash
};

// ---- extraction ------------------------------------------------------------

enum class ExtractMode {
    ToNamedFolder,  // name\ beside the archive (rules 2 and 3)
    Here,           // into the archive's folder, top-level clashes get " (2)"
    ToFolder,       // into ExtractOptions::destination (the "extract..." dialog)
};

struct ExtractOptions {
    ExtractMode mode = ExtractMode::ToNamedFolder;
    fs::path destination;               // only for ToFolder
    bool removeArchive = false;         // rule 5: whole volume set, after success
    std::wstring password;
};

Result extract(const fs::path &archive, const ExtractOptions &opts,
               const ProgressFn &progress = {}, std::stop_token stop = {});
// Reads every entry and checks every checksum without writing anything.
Result test(const fs::path &archive, const std::wstring &password = {},
            const ProgressFn &progress = {}, std::stop_token stop = {});
// The double-click action: extract to name\ and recycle the archive.
Result openOnDoubleClick(const fs::path &archive, const ProgressFn &progress = {},
                         std::stop_token stop = {});
// Several archives, each to its own folder, in parallel.
std::vector<Result> extractMany(const std::vector<fs::path> &archives,
                                const ExtractOptions &opts, std::stop_token stop = {});

// ---- compression -----------------------------------------------------------

enum class Format { SevenZip, Zip, TarZst };

struct CompressOptions {
    Format format = Format::SevenZip;
    bool removeOriginals = false;       // tested first, only fully-read originals
    int level = 5;                      // 0..9
    std::wstring password;              // empty = none
    std::uint64_t volumeSize = 0;       // 0 = single file; otherwise name.ext.001...
};

// Archive placed beside the first source: "<name>.7z" etc, uniquely named.
fs::path defaultArchivePath(const std::vector<fs::path> &sources, Format format);
Result compress(const std::vector<fs::path> &sources, const fs::path &destArchive,
                const CompressOptions &opts, const ProgressFn &progress = {},
                std::stop_token stop = {});

// ---- menu ------------------------------------------------------------------

enum class Action {
    ExtractToFolderAndDelete,
    ExtractToFolder,
    ExtractHere,
    ExtractDialog,
    Test,
    Compress7z,
    CompressZip,
    CompressTarZst,
    Compress7zAndDelete,
    CompressZipAndDelete,
    CompressTarZstAndDelete,
    CompressDialog,
};

struct MenuItem {
    std::wstring label;   // lowercase, display ready ("extract to report\")
    Action action;
};

// Top-level items for a selection: archive actions when every selected item
// is an archive by name (rule 1), compress actions otherwise.
std::vector<MenuItem> menuItemsFor(const std::vector<fs::path> &selection);

// ---- worker ----------------------------------------------------------------

// Runs one operation on its own thread. Progress is called from that thread.
class Job {
public:
    using Work = std::function<Result(const ProgressFn &, std::stop_token)>;
    Job(Work work, ProgressFn progress = {});
    ~Job();                       // requests stop and joins
    void cancel();
    bool finished() const;
    Result wait();                // blocks until done
private:
    struct State;
    std::shared_ptr<State> state_;
    std::jthread thread_;
};

// ---- test hooks ------------------------------------------------------------

// When set, removal calls this instead of touching the Recycle Bin. Return
// false to simulate a failed recycle. Pass {} to restore real behaviour.
using RecycleHook = std::function<bool(const std::vector<fs::path> &)>;
void setRecycleHook(RecycleHook hook);
// Real removal: Recycle Bin, or ".sexton-trash" at the volume or share root
// where there is no recycle bin. Never permanent.
bool recycle(const std::vector<fs::path> &paths, std::wstring *trouble = nullptr);

// HKCU ...\Explorer\BitBucket values, global and the volume's Volume\{GUID}
// key; empty when absent, per-volume wins. Duplicated from sexton_core
// (recycleDecision) because this library does not link it.
struct BitBucketSettings {
    std::optional<unsigned long> globalNuke, globalMaxMb, volumeNuke, volumeMaxMb;
};
// True when the shell would really recycle. NukeOnDelete=1 or MaxCapacity=0
// means it deletes outright, so removal goes to .sexton-trash instead.
bool bitBucketKeeps(const BitBucketSettings &s);
BitBucketSettings readBitBucket(const fs::path &p);
// The live answer for the volume `p` is on.
bool hasRecycleBin(const fs::path &p);

} // namespace sexton::archive
