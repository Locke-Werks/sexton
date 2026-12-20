// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// In-memory index of every local NTFS file name plus the query engine.
// Usable without the service (tests, bench). Thread-safe: queries take shared
// locks, journal updates take short exclusive locks per volume.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sexton::index {

struct Result {
    std::wstring path;     // full path, e.g. C:\Users\me\file.txt
    uint64_t size = 0;     // files: logical size; folders: live aggregate
    int64_t modified = 0;  // FILETIME ticks (UTC)
    uint32_t attributes = 0;
    bool strong = false;   // every word starts a word in the name
};

enum class VolumeState { scanning, ready, rescanned, failed };

struct VolumeStatus {
    wchar_t letter = 0;
    uint32_t serial = 0;
    VolumeState state = VolumeState::failed;
    uint64_t entries = 0;
    uint64_t unknownSd = 0;     // entries whose SecurityId has no descriptor (hidden from clients)
    uint64_t descriptors = 0;
    std::wstring detail;
};

// Opaque per-client access-check context. Holds an impersonation token
// and the (SecurityId -> allowed) cache for that client. Null token means
// "no access checks" (in-process callers, tests, bench).
class AccessContext {
public:
    explicit AccessContext(void* impersonationToken = nullptr);  // takes ownership
    ~AccessContext();
    AccessContext(const AccessContext&) = delete;
    AccessContext& operator=(const AccessContext&) = delete;
    struct Impl;
    Impl* impl() const { return impl_.get(); }
private:
    std::unique_ptr<Impl> impl_;
};

// name: every word is a substring of the name (".x" words match the extension).
// regex: RE2 syntax, case-insensitive, over the name; over the full path when
//        the pattern holds \\ or /. Filters (ext: size: modified: in:) still apply.
// meaning: names whose words are near the query in a static embedding space.
enum class SearchMode : uint8_t { name = 0, regex = 1, meaning = 2 };

struct SearchOptions {
    size_t limit = 100;
    AccessContext* access = nullptr;
    SearchMode mode = SearchMode::name;
    // regex: stop scanning here and report partial. Ranking, access checks and
    // paths for the hits take up to ~15 ms more, so 30 keeps the reply under 50.
    uint32_t budgetMs = 30;
};

struct SearchStats {
    uint64_t scanned = 0;   // entries examined
    uint64_t matched = 0;   // entries that matched before access checks
    bool incremental = false;  // served from the previous query's matches
    uint32_t widenings = 0;    // extra ranking passes because access checks hid candidates
    uint64_t hidden = 0;       // candidates dropped by access checks
    bool partial = false;      // regex ran out of budget; results are what was found
    std::string error;         // lowercase, for the user ("pattern doesn't parse: ...")
    uint32_t nearWords = 0;    // meaning: vocabulary words used
};

struct SemanticStatus {
    bool modelLoaded = false;
    bool ready = false;          // vocabulary built
    uint64_t words = 0;          // distinct name words kept
    uint64_t droppedWords = 0;   // distinct words the model has no pieces for, or noise
    uint64_t postings = 0;       // (word, entry) pairs
    uint64_t bytes = 0;          // vocabulary + postings + model
    double buildMs = 0;
};

class Index {
public:
    Index();
    ~Index();
    Index(const Index&) = delete;
    Index& operator=(const Index&) = delete;

    // Full raw-MFT scan of one volume ("C"). Needs admin/SYSTEM.
    bool scanVolume(wchar_t letter, std::wstring* error = nullptr);
    // Snapshot persistence. Load then call catchUp() to replay the journal.
    bool saveSnapshot(wchar_t letter, const std::wstring& file, std::wstring* error = nullptr);
    bool loadSnapshot(wchar_t letter, const std::wstring& file, std::wstring* error = nullptr);
    // Replays the USN journal from the saved position; rescans if it wrapped.
    bool catchUp(wchar_t letter, std::wstring* error = nullptr);
    // Blocks following the journal of one volume until stop() is called.
    void follow(wchar_t letter);
    void stop();
    // True (and cleared) if any volume changed since the last call.
    bool takeDirty();

    std::vector<Result> search(std::wstring_view query, const SearchOptions& opts = {},
                               SearchStats* stats = nullptr);
    void recordOpen(std::wstring_view path);
    std::optional<uint64_t> folderSize(std::wstring_view path, AccessContext* access = nullptr);
    std::vector<Result> justLanded(size_t n, AccessContext* access = nullptr);
    std::vector<VolumeStatus> status() const;

    // Meaning search. loadModel reads a file made by model/convert_model2vec.py;
    // buildVocabulary (seconds at 12M names) indexes the words of every name
    // and swaps the result in. Searches keep working on the old one meanwhile.
    bool loadModel(const std::wstring& file, std::wstring* error = nullptr);
    bool buildVocabulary();
    SemanticStatus semanticStatus() const;
    uint64_t entryCount() const;

    // Synthetic volumes for tests. SDDL strings become the SD for secId.
    void addSyntheticVolume(wchar_t letter);
    void addSyntheticSd(wchar_t letter, uint32_t secId, const std::wstring& sddl);
    // record 5 is the root and exists already. Times are FILETIME ticks.
    void addSyntheticEntry(wchar_t letter, uint32_t record, uint32_t parentRecord,
                           std::wstring_view name, uint64_t size, int64_t modified,
                           uint32_t attributes, uint32_t secId);
    void finishSynthetic(wchar_t letter);  // computes folder sizes and sink flags
    void removeSyntheticEntry(wchar_t letter, uint32_t record);
    void noteCreated(wchar_t letter, uint32_t record);  // feeds justLanded in tests

    struct Impl;
private:
    std::unique_ptr<Impl> impl_;
};

// Raises (or sets) the USN journal maximum size on a volume. Admin only.
bool setJournalSize(wchar_t letter, uint64_t megabytes, std::wstring* error = nullptr);

// Fixed NTFS volume letters on this machine.
std::vector<wchar_t> localNtfsVolumes();

}  // namespace sexton::index
